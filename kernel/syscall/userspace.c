/* SutureOS: per-process address spaces with a VMA table (W1, v0.73).
 *
 * See userspace.h for the contract and the layout. The page-table chain is
 *
 *   PML4[0]  -> private PDPT   (slot 0 = kernel identity map copy, copied on
 *                               creation; slot 1 = private PD for 1..2 GiB)
 *   PDPT[1]  -> private PD     (512 x 2 MiB slots; a PT is allocated from the
 *                               PMM the first time a page in that slot is used)
 *   PD[i]    -> private PT     (4 KiB pages, rights from the segment/VMA)
 *
 * Everything below the "VMA-level helpers" section publishes the same symbols
 * kernel/syscall/process.c, mem.c and ring3.c used before, and the fields
 * `pt`/`page_pa[]` keep the old meaning for the first 16 image pages so the
 * fork self-test in process.c (which owns proc_t and is not in W1's file set)
 * keeps working unchanged.
 */
#include "userspace.h"

#include <stitch/console.h>
#include <stitch/string.h>
#include "mmu.h"

#define USER_PML4_INDEX 0
#define USER_PDPT_INDEX 1
#define PTE_ADDR_MASK   0x000FFFFFFFFFF000ull

#define EINVAL_  22
#define ENOMEM_  12

extern uintptr_t moe_pmm_alloc(uint32_t n);
extern void moe_pmm_free(uintptr_t base, uint32_t n);
extern uint64_t moe_pmm_free_count(void);
extern int proc_current_pid(void);

static uint64_t kernel_pml4_pa(void)
{
    return read_cr3() & ~0xFFFULL;
}

/* Reload CR3 only when the address space being edited is the live one: a
 * non-current process cannot have translations cached in this TLB. */
static void us_flush(userspace_t *us)
{
    if (us != NULL && (us->pml4 & ~0xFFFULL) == kernel_pml4_pa()) mmu_flush_tlb();
}

/* ---------------- frame reference map (keyed by physical frame) ----------------
 *
 * Fork shares the private frames, so "who frees this page" cannot be answered
 * from the owning userspace_t alone. The map holds one entry per *shared* frame;
 * a frame that is not in the table has exactly one owner. A fork that would need
 * more entries than the table holds fails with -ENOMEM instead of losing track
 * of a frame (which would be a double free later). */
#define FRAME_REF_MAX 2048
typedef struct {
    uint64_t pa;
    uint32_t refs;
} frame_ref_t;

static frame_ref_t g_frames[FRAME_REF_MAX];

static frame_ref_t *frame_find(uint64_t pa)
{
    pa &= PTE_ADDR_MASK;
    if (pa == 0) return NULL;
    for (int i = 0; i < FRAME_REF_MAX; i++)
        if (g_frames[i].refs != 0 && g_frames[i].pa == pa) return &g_frames[i];
    return NULL;
}

static int frame_add(uint64_t pa)
{
    pa &= PTE_ADDR_MASK;
    if (pa == 0) return -1;
    if (frame_find(pa) != NULL) return 0;
    for (int i = 0; i < FRAME_REF_MAX; i++) {
        if (g_frames[i].refs == 0) {
            g_frames[i].pa = pa;
            g_frames[i].refs = 1;
            return 0;
        }
    }
    return -1;
}

/* One more owner of `pa`. A frame that is not in the table yet has exactly one
 * owner already (it was allocated for a single address space), so the first
 * reference turns it into a 2-owner entry - not a 1-owner one. Returns 0 or -1
 * when the table is full (the caller then fails the fork instead of losing
 * track of a frame). */
static int frame_ref(uint64_t pa)
{
    frame_ref_t *f;
    pa &= PTE_ADDR_MASK;
    if (pa == 0) return -1;
    f = frame_find(pa);
    if (f == NULL) {
        if (frame_add(pa) != 0) return -1;
        f = frame_find(pa);
        if (f == NULL) return -1;
        f->refs = 2;                        /* the existing owner + this one */
        return 0;
    }
    f->refs++;
    return 0;
}

/* One fewer owner. The returned count is the number of owners that remain, so
 * 0 means "nobody maps it any more, free the frame". An untracked frame counts
 * as a single owner. */
static uint32_t frame_unref(uint64_t pa)
{
    frame_ref_t *f;
    pa &= PTE_ADDR_MASK;
    if (pa == 0) return 0;
    f = frame_find(pa);
    if (f == NULL) return 0;
    if (f->refs > 1) return --f->refs;
    f->refs = 0;
    f->pa = 0;
    return 0;
}

uint32_t userspace_frame_refs(uint64_t pa)
{
    frame_ref_t *f = frame_find(pa);
    return (f != NULL) ? f->refs : 0;
}

/* ---------------- page-table helpers ---------------- */

static uint64_t *us_pt_for(userspace_t *us, uint64_t va, int create)
{
    uint64_t *pd;
    uint64_t *pde;

    if (us == NULL || us->pd == 0) return NULL;
    pd = (uint64_t *)(uintptr_t)us->pd;
    pde = &pd[(va >> 21) & 0x1FF];
    if ((*pde & PTE_P) == 0) {
        uint64_t pt;
        if (!create) return NULL;
        pt = (uint64_t)moe_pmm_alloc(1);
        if (pt == 0) return NULL;
        memset((void *)(uintptr_t)pt, 0, USER_PAGE);
        *pde = (pt & ~0xFFFULL) | PTE_P | PTE_W | PTE_U;
    }
    return (uint64_t *)(uintptr_t)(*pde & PTE_ADDR_MASK);
}

static uint64_t *us_pte(userspace_t *us, uint64_t va, int create)
{
    uint64_t *pt = us_pt_for(us, va, create);
    if (pt == NULL) return NULL;
    return &pt[(va >> 12) & 0x1FF];
}

/* Rights of a VMA as page-table flags. Every user page is present + U and NX
 * unless the segment is executable; only VMA_W pages get PTE_W. */
static uint64_t vma_pte_flags(const user_vma_t *v)
{
    uint64_t f = PTE_P | PTE_U;
    if ((v->flags & VMA_W) != 0) f |= PTE_W;
    if ((v->flags & VMA_X) == 0) f |= PTE_NX;
    return f;
}

/* The first 16 image pages have a compatibility view (process.c reads them). */
static void us_note_image_page(userspace_t *us, uint64_t va, uint64_t pa)
{
    if (va < USER_CODE_BASE || va >= USER_CODE_BASE + USERSPACE_PAGES * USER_PAGE)
        return;
    us->page_pa[(va - USER_CODE_BASE) / USER_PAGE] = pa;
}

/* ---------------- VMA table ---------------- */

static int vma_slot(userspace_t *us)
{
    for (int i = 0; i < USER_VMA_MAX; i++)
        if (us->vma[i].type == VMA_FREE) return i;
    return -1;
}

user_vma_t *userspace_vma_find(userspace_t *us, uint64_t va)
{
    if (us == NULL) return NULL;
    for (int i = 0; i < USER_VMA_MAX; i++) {
        user_vma_t *v = &us->vma[i];
        if (v->type == VMA_FREE || v->len == 0) continue;
        if (va >= v->start && va < v->start + v->len) return v;
    }
    return NULL;
}

static int vma_overlaps(userspace_t *us, uint64_t start, uint64_t len)
{
    const uint64_t end = start + len;
    for (int i = 0; i < USER_VMA_MAX; i++) {
        const user_vma_t *v = &us->vma[i];
        if (v->type == VMA_FREE || v->len == 0) continue;
        if (start < v->start + v->len && v->start < end) return 1;
    }
    return 0;
}

int userspace_vma_add(userspace_t *us, uint32_t type, uint32_t flags,
                      uint64_t start, uint64_t len)
{
    int slot;

    if (us == NULL || len == 0) return -1;
    if ((start & 0xFFF) != 0 || (len & 0xFFF) != 0) return -1;
    if (vma_overlaps(us, start, len)) return -1;
    slot = vma_slot(us);
    if (slot < 0) return -1;
    us->vma[slot].type = type;
    us->vma[slot].flags = flags;
    us->vma[slot].start = start;
    us->vma[slot].len = len;
    return 0;
}

/* Split the segment containing `va` so that `va` is a boundary. `va` at a
 * segment start (or outside every segment) is already a boundary. */
int userspace_vma_split(userspace_t *us, uint64_t va)
{
    user_vma_t *v;
    int slot;

    if (us == NULL) return -1;
    v = userspace_vma_find(us, va);
    if (v == NULL) return 0;
    if (v->start == va) return 0;
    slot = vma_slot(us);
    if (slot < 0) return -1;
    us->vma[slot] = *v;
    us->vma[slot].start = va;
    us->vma[slot].len = (v->start + v->len) - va;
    v->len = va - v->start;
    return 0;
}

int userspace_vma_remove(userspace_t *us, uint64_t start, uint64_t len)
{
    const uint64_t end = start + len;

    if (us == NULL || len == 0) return -1;
    /* both ends become boundaries first, so every clip below is whole-VMA */
    if (userspace_vma_split(us, start) != 0) return -1;
    if (userspace_vma_split(us, end) != 0) return -1;
    for (int i = 0; i < USER_VMA_MAX; i++) {
        user_vma_t *v = &us->vma[i];
        if (v->type == VMA_FREE || v->len == 0) continue;
        if (v->start >= start && v->start + v->len <= end) {
            v->type = VMA_FREE;
            v->flags = 0;
            v->start = 0;
            v->len = 0;
        }
    }
    return 0;
}

/* ---------------- table setup / teardown ---------------- */

/* Copy the kernel's PML4 into a fresh user PML4 and build the private window
 * chain. us->pml4/pdpt/pd must already be allocated and zeroed. */
static void us_share_kernel_half(userspace_t *us)
{
    uint64_t *kern = (uint64_t *)(uintptr_t)kernel_pml4_pa();
    uint64_t *kpdpt = (uint64_t *)(uintptr_t)(kern[0] & PTE_ADDR_MASK);
    uint64_t *pml4 = (uint64_t *)(uintptr_t)us->pml4;
    uint64_t *pdpt = (uint64_t *)(uintptr_t)us->pdpt;

    memcpy(pml4, kern, USER_PAGE);
    pml4[USER_PML4_INDEX] = (us->pdpt & ~0xFFFULL) | PTE_P | PTE_W | PTE_U;
    memcpy(pdpt, kpdpt, USER_PAGE);
    pdpt[USER_PDPT_INDEX] = (us->pd & ~0xFFFULL) | PTE_P | PTE_W | PTE_U;
}

static int us_alloc_tables(userspace_t *us)
{
    memset(us, 0, sizeof(*us));
    us->pml4 = (uint64_t)moe_pmm_alloc(1);
    us->pdpt = (uint64_t)moe_pmm_alloc(1);
    us->pd = (uint64_t)moe_pmm_alloc(1);
    if (us->pml4 == 0 || us->pdpt == 0 || us->pd == 0) {
        if (us->pdpt != 0) moe_pmm_free(us->pdpt, 1);
        if (us->pd != 0) moe_pmm_free(us->pd, 1);
        if (us->pml4 != 0) moe_pmm_free(us->pml4, 1);
        memset(us, 0, sizeof(*us));
        return -1;
    }
    memset((void *)(uintptr_t)us->pml4, 0, USER_PAGE);
    memset((void *)(uintptr_t)us->pdpt, 0, USER_PAGE);
    memset((void *)(uintptr_t)us->pd, 0, USER_PAGE);
    us_share_kernel_half(us);
    return 0;
}

static void us_free_tables(userspace_t *us)
{
    if (us->pd != 0) {
        uint64_t *pd = (uint64_t *)(uintptr_t)us->pd;
        for (int i = 0; i < 512; i++) {
            const uint64_t e = pd[i];
            if ((e & PTE_P) != 0 && (e & PTE_PS) == 0)
                moe_pmm_free(e & PTE_ADDR_MASK, 1);
            pd[i] = 0;
        }
    }
    if (us->pdpt != 0) moe_pmm_free(us->pdpt, 1);
    if (us->pd != 0) moe_pmm_free(us->pd, 1);
    if (us->pml4 != 0) moe_pmm_free(us->pml4, 1);
    us->pml4 = us->pdpt = us->pd = us->pt = 0;
}

/* Free every page of every segment (memfd frames belong to the object, not to
 * the address space) and every PT, keeping the outer tables. */
static void us_unmap_all(userspace_t *us)
{
    for (int i = 0; i < USER_VMA_MAX; i++) {
        user_vma_t *v = &us->vma[i];
        if (v->type == VMA_FREE || v->len == 0) continue;
        for (uint64_t p = v->start; p < v->start + v->len; p += USER_PAGE) {
            uint64_t *pte = us_pte(us, p, 0);
            uint64_t e;
            if (pte == NULL) continue;
            e = *pte;
            if ((e & PTE_P) == 0) continue;
            if (v->type != VMA_MEMFD) {
                const uint64_t pa = e & PTE_ADDR_MASK;
                if (frame_unref(pa) == 0) moe_pmm_free(pa, 1);
            }
            *pte = 0;
        }
        v->type = VMA_FREE;
        v->flags = 0;
        v->start = 0;
        v->len = 0;
    }
    if (us->pd != 0) {
        uint64_t *pd = (uint64_t *)(uintptr_t)us->pd;
        for (int i = 0; i < 512; i++) {
            const uint64_t e = pd[i];
            if ((e & PTE_P) != 0 && (e & PTE_PS) == 0) moe_pmm_free(e & PTE_ADDR_MASK, 1);
            pd[i] = 0;
        }
    }
    memset(us->page_pa, 0, sizeof(us->page_pa));
    us->pt = 0;
}

/* Opening segments of every address space: a 64 KiB RWX image window (flat
 * blob loader; the ELF path re-maps the same window per segment) and the 8 MiB
 * stack, which is lazy and has a guard page below USER_STACK_LIMIT. */
static int us_add_default_vmas(userspace_t *us)
{
    if (userspace_vma_add(us, VMA_IMAGE, VMA_R | VMA_W | VMA_X,
                          USER_CODE_BASE, USER_IMAGE_MAX) != 0) return -1;
    if (userspace_vma_add(us, VMA_MMAP, VMA_R | VMA_W,
                          USER_STACK_LIMIT + USER_PAGE_GUARD,
                          USER_STACK_TOP - USER_STACK_LIMIT - USER_PAGE_GUARD) != 0)
        return -1;
    return 0;
}

int userspace_create(userspace_t *us)
{
    uint64_t *pt;

    if (us == NULL) return -1;
    if (us_alloc_tables(us) != 0) return -1;
    us->brk = USER_HEAP_START;
    us->mmap_next = USER_MMAP_START;
    us->entry = USER_CODE_BASE;
    if (us_add_default_vmas(us) != 0) {
        us_free_tables(us);
        memset(us, 0, sizeof(*us));
        return -1;
    }
    /* the image PT must exist: process.c's fork self-test dereferences us->pt */
    pt = us_pt_for(us, USER_CODE_BASE, 1);
    if (pt == NULL) {
        us_free_tables(us);
        memset(us, 0, sizeof(*us));
        return -1;
    }
    us->pt = (uint64_t)(uintptr_t)pt;
    us->in_use = 1;
    return 0;
}

/* ---------------- fork ---------------- */

int userspace_fork_create(userspace_t *child, const userspace_t *parent)
{
    userspace_t *par = (userspace_t *)parent;   /* page tables are read-only here */

    if (child == NULL || parent == NULL || !parent->in_use) return -1;
    if (us_alloc_tables(child) != 0) return -1;
    memcpy(child->vma, parent->vma, sizeof(parent->vma));
    child->brk = parent->brk;
    child->mmap_next = parent->mmap_next;
    child->in_use = 1;                 /* rollback below goes through destroy */

    /* Every segment: copy the PT of each touched 2 MiB slot, then COW every
     * present private page in it. memfd (MAP_SHARED) pages stay shared and
     * writable - they belong to the memfd object, not to either process. */
    for (int i = 0; i < USER_VMA_MAX; i++) {
        const user_vma_t *v = &parent->vma[i];
        uint64_t p;

        if (v->type == VMA_FREE || v->len == 0) continue;
        for (p = v->start & ~(0x1FFFFFull); p < v->start + v->len; p += 0x200000ull) {
            uint64_t *ppt = us_pt_for(par, p, 0);
            uint64_t *cpt;

            if (ppt == NULL) continue;
            cpt = us_pt_for(child, p, 1);
            if (cpt == NULL) {
                userspace_destroy(child);
                return -1;
            }
            memcpy(cpt, ppt, USER_PAGE);
            for (int k = 0; k < 512; k++) {
                const uint64_t e = ppt[k];
                uint64_t pa;
                uint64_t f;

                if ((e & PTE_P) == 0) continue;
                pa = e & PTE_ADDR_MASK;
                if (v->type == VMA_MEMFD) continue;      /* shared, no COW */
                f = e & ~PTE_ADDR_MASK;
                if (frame_ref(pa) != 0) {                /* table full: undo */
                    for (int j = 0; j < k; j++) {
                        const uint64_t ce = cpt[j];
                        if ((ce & PTE_P) != 0) {
                            (void)frame_unref(ce & PTE_ADDR_MASK);
                            cpt[j] = 0;
                        }
                    }
                    userspace_destroy(child);
                    return -1;
                }
                f = (f & ~PTE_W) | PTE_COW | PTE_P | PTE_U;
                ppt[k] = pa | f;
                cpt[k] = pa | f;
            }
        }
    }
    memcpy(child->page_pa, parent->page_pa, sizeof(parent->page_pa));
    {
        uint64_t *cpt = us_pt_for(child, USER_CODE_BASE, 0);
        child->pt = (cpt != NULL) ? (uint64_t)(uintptr_t)cpt : 0;
    }
    us_flush(par);          /* the parent may be the live address space */
    return 0;
}

/* ---------------- image load ---------------- */

int userspace_load(userspace_t *us, const uint8_t *blob, uint64_t len)
{
    uint64_t done = 0;
    uint64_t npages;

    if (us == NULL || !us->in_use || blob == NULL || len == 0) return -1;
    if (len > USER_IMAGE_MAX) return -1;

    us_unmap_all(us);
    us->brk = USER_HEAP_START;
    us->mmap_next = USER_MMAP_START;
    us->entry = USER_CODE_BASE;
    if (us_add_default_vmas(us) != 0) return -1;
    {
        uint64_t *pt = us_pt_for(us, USER_CODE_BASE, 1);
        if (pt == NULL) return -1;
        us->pt = (uint64_t)(uintptr_t)pt;
    }
    npages = (len + USER_PAGE - 1) / USER_PAGE;
    for (uint64_t i = 0; i < npages; i++) {
        uint64_t pa = (uint64_t)moe_pmm_alloc(1);
        uint64_t *pte;
        uint64_t n = len - done;
        if (pa == 0) return -1;
        memset((void *)(uintptr_t)pa, 0, USER_PAGE);
        if (n > USER_PAGE) n = USER_PAGE;
        memcpy((void *)(uintptr_t)pa, blob + done, (size_t)n);
        done += n;
        pte = us_pte(us, USER_CODE_BASE + i * USER_PAGE, 1);
        if (pte == NULL) { moe_pmm_free(pa, 1); return -1; }
        *pte = (pa & ~0xFFFULL) | PTE_P | PTE_U | PTE_W;   /* flat blob: RWX */
        us_note_image_page(us, USER_CODE_BASE + i * USER_PAGE, pa);
    }
    /* The stack is lazily grown by write faults, but the program's very first
     * instruction *reads* [rsp] (crt0's argc detection) and intr.c only routes
     * write faults to userspace_cow_fault, so the top 16 KiB is prefaulted. */
    if (userspace_prefault(us, USER_STACK_TOP - 4 * USER_PAGE, 4 * USER_PAGE) != 0)
        return -1;
    us_flush(us);
    return 0;
}

uint64_t userspace_entry(const userspace_t *us)
{
    if (us == NULL || us->entry == 0) return USER_CODE_BASE;
    return us->entry;
}

uint64_t userspace_stack_top(const userspace_t *us)
{
    (void)us;
    return USER_STACK_TOP - 16u;
}

void userspace_destroy(userspace_t *us)
{
    if (us == NULL || !us->in_use) return;
    us_unmap_all(us);
    us_free_tables(us);
    memset(us, 0, sizeof(*us));
}

/* ---------------- lazy allocation / copy-on-write (the #PF hook) ---------- */

static void vma_log_fault(uint64_t va, const char *kind)
{
    console_printf("[vma] fault va=0x%llx kind=%s pid=%d\n",
                   va, kind, (int64_t)proc_current_pid());
}

static int us_map_lazy_page(userspace_t *us, user_vma_t *v, uint64_t va)
{
    uint64_t pa = (uint64_t)moe_pmm_alloc(1);
    uint64_t *pte;

    if (pa == 0) return -1;
    memset((void *)(uintptr_t)pa, 0, USER_PAGE);
    pte = us_pte(us, va, 1);
    if (pte == NULL) { moe_pmm_free(pa, 1); return -1; }
    *pte = (pa & ~0xFFFULL) | vma_pte_flags(v);
    us_note_image_page(us, va, pa);
    return 0;
}

int userspace_cow_fault(userspace_t *us, uint64_t fault_va)
{
    user_vma_t *v;
    uint64_t *pte;
    uint64_t ptev;

    if (us == NULL || !us->in_use) return -1;
    v = userspace_vma_find(us, fault_va);
    pte = us_pte(us, fault_va, 0);
    ptev = (pte != NULL) ? *pte : 0;

    if (v == NULL) {
        const char *kind = "unmapped";
        if (fault_va >= USER_STACK_LIMIT &&
            fault_va < USER_STACK_LIMIT + USER_PAGE_GUARD)
            kind = "stack-guard";
        else if (fault_va >= USER_MMAP_MAX &&
                 fault_va < USER_MMAP_MAX + USER_PAGE_GUARD)
            kind = "mmap-guard";
        else if (fault_va >= USER_STACK_TOP)
            kind = "stack-overflow";
        vma_log_fault(fault_va, kind);
        return -1;
    }

    if ((ptev & PTE_P) == 0) {
        /* lazy allocation: the contract 搂3 rule */
        if (v->type == VMA_MEMFD) {
            vma_log_fault(fault_va, "memfd-unmapped");
            return -1;
        }
        if (us_map_lazy_page(us, v, fault_va) != 0) {
            vma_log_fault(fault_va, "out-of-memory");
            return -1;
        }
        us_flush(us);
        return 0;
    }

    /* present: only a private COW page is resolvable from here */
    if (v->type == VMA_MEMFD) {
        vma_log_fault(fault_va, "memfd-read-only");
        return -1;
    }
    if ((ptev & PTE_COW) == 0) {
        vma_log_fault(fault_va, (v->type == VMA_IMAGE) ? "code-write" : "perm");
        return -1;
    }

    {
        const uint64_t pa = ptev & PTE_ADDR_MASK;
        const uint64_t flags = ptev & ~PTE_ADDR_MASK;
        const uint32_t refs = userspace_frame_refs(pa);

        if (refs > 1) {
            const uint64_t fresh = (uint64_t)moe_pmm_alloc(1);
            uint64_t *np;
            if (fresh == 0) {
                vma_log_fault(fault_va, "out-of-memory");
                return -1;
            }
            memcpy((void *)(uintptr_t)fresh, (const void *)(uintptr_t)pa, USER_PAGE);
            if (frame_add(fresh) != 0) {
                moe_pmm_free(fresh, 1);
                vma_log_fault(fault_va, "out-of-memory");
                return -1;
            }
            (void)frame_unref(pa);
            np = us_pte(us, fault_va, 1);
            if (np == NULL) { moe_pmm_free(fresh, 1); return -1; }
            *np = (fresh & ~0xFFFULL) | ((flags & ~PTE_COW) | PTE_P | PTE_U | PTE_W);
            us_note_image_page(us, fault_va, fresh & ~0xFFFULL);
        } else {
            /* last reference: the content is already private, just unlock it */
            uint64_t *np = us_pte(us, fault_va, 1);
            if (np == NULL) return -1;
            *np = (pa & ~0xFFFULL) | ((flags & ~PTE_COW) | PTE_P | PTE_U | PTE_W);
        }
    }
    us_flush(us);
    return 0;
}

/* ---------------- VMA-level helpers for mem.c ---------------- */

uint64_t userspace_alloc_mmap(userspace_t *us, uint64_t len)
{
    uint64_t v;

    if (us == NULL || len == 0) return 0;
    v = (us->mmap_next + 0xFFF) & ~0xFFFULL;
    if (v < USER_MMAP_START) v = USER_MMAP_START;
    for (int guard = 0; guard < USER_VMA_MAX * 2 + 8; guard++) {
        uint64_t next = v;
        int moved = 0;

        if (v + len > USER_MMAP_MAX) return 0;      /* keep the top guard clear */
        for (int i = 0; i < USER_VMA_MAX; i++) {
            const user_vma_t *o = &us->vma[i];
            if (o->type == VMA_FREE || o->len == 0) continue;
            if (v < o->start + o->len && o->start < v + len) {
                if (o->start + o->len > next) next = (o->start + o->len + 0xFFF) & ~0xFFFULL;
                moved = 1;
            }
        }
        if (!moved) {
            us->mmap_next = v + len;
            return v;
        }
        v = next;
    }
    return 0;
}

int userspace_ensure_tables(userspace_t *us, uint64_t va, uint64_t len)
{
    uint64_t end;

    if (us == NULL || len == 0) return -1;
    end = va + len;
    for (uint64_t p = va & ~(0x1FFFFFull); p < end; p += 0x200000ull) {
        if (us_pt_for(us, p, 1) == NULL) return -1;
    }
    return 0;
}

int userspace_prefault(userspace_t *us, uint64_t va, uint64_t len)
{
    uint64_t end;

    if (us == NULL || len == 0) return -1;
    va &= ~0xFFFULL;
    end = (va + len + 0xFFF) & ~0xFFFULL;
    for (uint64_t p = va; p < end; p += USER_PAGE) {
        user_vma_t *v = userspace_vma_find(us, p);
        uint64_t *pte;
        if (v == NULL) return -1;
        pte = us_pte(us, p, 1);
        if (pte == NULL) return -1;
        if ((*pte & PTE_P) != 0) continue;
        if (us_map_lazy_page(us, v, p) != 0) return -1;
    }
    us_flush(us);
    return 0;
}

uint64_t userspace_phys(userspace_t *us, uint64_t va)
{
    uint64_t *pte;
    if (us == NULL) return 0;
    pte = us_pte(us, va, 0);
    if (pte == NULL || (*pte & PTE_P) == 0) return 0;
    return (*pte & PTE_ADDR_MASK) | (va & 0xFFF);
}

int userspace_unmap(userspace_t *us, uint64_t va, uint64_t len)
{
    uint64_t end;

    if (us == NULL || len == 0 || (va & 0xFFF) != 0) return -EINVAL_;
    end = va + len;
    for (uint64_t p = va; p < end; p += USER_PAGE) {
        user_vma_t *v = userspace_vma_find(us, p);
        uint64_t *pte = us_pte(us, p, 0);
        uint64_t e;
        if (pte == NULL) continue;
        e = *pte;
        if ((e & PTE_P) == 0) continue;
        if (v != NULL && v->type != VMA_MEMFD) {
            const uint64_t pa = e & PTE_ADDR_MASK;
            if (frame_unref(pa) == 0) moe_pmm_free(pa, 1);
        }
        *pte = 0;
        us_note_image_page(us, p, 0);
    }
    (void)userspace_vma_remove(us, va, len);
    us_flush(us);
    return 0;
}

int userspace_protect(userspace_t *us, uint64_t va, uint64_t len, uint32_t rwx)
{
    uint64_t end;

    if (us == NULL || len == 0 || (va & 0xFFF) != 0) return -EINVAL_;
    if ((rwx & VMA_W) != 0 && (rwx & VMA_X) != 0) return -EINVAL_;   /* W^X */
    end = va + len;
    for (uint64_t p = va; p < end; p += USER_PAGE)
        if (userspace_vma_find(us, p) == NULL) return -ENOMEM_;
    if (userspace_vma_split(us, va) != 0) return -ENOMEM_;
    if (userspace_vma_split(us, end) != 0) return -ENOMEM_;
    for (int i = 0; i < USER_VMA_MAX; i++) {
        user_vma_t *v = &us->vma[i];
        if (v->type == VMA_FREE || v->len == 0) continue;
        if (v->start >= va && v->start < end) v->flags = rwx;
    }
    for (uint64_t p = va; p < end; p += USER_PAGE) {
        uint64_t *pte = us_pte(us, p, 0);
        uint64_t e;
        if (pte == NULL) continue;
        e = *pte;
        if ((e & PTE_P) == 0) continue;
        {
            const uint64_t pa = e & PTE_ADDR_MASK;
            const uint64_t cow = e & PTE_COW;
            uint64_t f = PTE_P | PTE_U;
            if ((rwx & VMA_W) != 0 && cow == 0) f |= PTE_W;
            if ((rwx & VMA_X) == 0) f |= PTE_NX;
            *pte = pa | f | cow;
        }
    }
    us_flush(us);
    return 0;
}

uint64_t userspace_brk(userspace_t *us, uint64_t addr)
{
    user_vma_t *heap = NULL;

    if (us == NULL || !us->in_use) return 0;
    for (int i = 0; i < USER_VMA_MAX; i++) {
        user_vma_t *v = &us->vma[i];
        if (v->type == VMA_HEAP && v->len != 0) { heap = v; break; }
    }
    if (addr == 0) return us->brk;
    if (addr < USER_HEAP_START || addr > USER_HEAP_MAX) return us->brk;
    {
        const uint64_t nb = (addr + 0xFFF) & ~0xFFFULL;
        if (nb > USER_HEAP_MAX) return us->brk;
        if (nb == us->brk) return nb;
        if (nb > us->brk) {
            if (heap != NULL) {
                /* The heap segment may no longer start at USER_HEAP_START: a
                 * MAP_FIXED over its first page (musl's mallocng guard) split
                 * it. Extend from the segment's real end and never overlap. */
                const uint64_t he = heap->start + heap->len;
                if (nb > he) {
                    if (vma_overlaps(us, he, nb - he)) return us->brk;
                    heap->len = nb - heap->start;
                }
            } else if (userspace_vma_add(us, VMA_HEAP, VMA_R | VMA_W,
                                         us->brk, nb - us->brk) != 0) {
                return us->brk;
            }
            us->brk = nb;
        } else {
            if (heap != NULL) {
                const uint64_t from = (nb > heap->start) ? nb : heap->start;
                for (uint64_t p = from; p < us->brk; p += USER_PAGE) {
                    uint64_t *pte = us_pte(us, p, 0);
                    uint64_t e;
                    if (pte == NULL) continue;
                    e = *pte;
                    if ((e & PTE_P) == 0) continue;
                    {
                        const uint64_t pa = e & PTE_ADDR_MASK;
                        if (frame_unref(pa) == 0) moe_pmm_free(pa, 1);
                    }
                    *pte = 0;
                }
                if (nb <= heap->start) {
                    heap->type = VMA_FREE;
                    heap->flags = 0;
                    heap->start = 0;
                    heap->len = 0;
                } else {
                    heap->len = nb - heap->start;
                }
            }
            us->brk = nb;
            us_flush(us);
        }
    }
    return us->brk;
}

/* ---------------- disk ELF image (W5) ------------------------------------ */

void userspace_set_entry(userspace_t *us, uint64_t entry)
{
    if (us != NULL) us->entry = entry;
}

void userspace_reset(userspace_t *us)
{
    if (us == NULL || !us->in_use) return;
    us_unmap_all(us);
    us->brk = USER_HEAP_START;
    us->mmap_next = USER_MMAP_START;
    us->entry = USER_CODE_BASE;
    us->pt = 0;
    /* Only the stack segment is part of a freshly reset space: the image
     * segments are described by the ELF and added by userspace_elf_map(). */
    (void)userspace_vma_add(us, VMA_MMAP, VMA_R | VMA_W,
                            USER_STACK_LIMIT + USER_PAGE_GUARD,
                            USER_STACK_TOP - USER_STACK_LIMIT - USER_PAGE_GUARD);
    us_flush(us);
}

/* Add [start,end) to the image VMA table with `rights`; adjacent runs with the
 * same rights merge into one segment. */
static int us_elf_add_vma(userspace_t *us, uint64_t start, uint64_t end,
                          uint32_t rights)
{
    user_vma_t *cover = userspace_vma_find(us, start);

    if (cover != NULL && cover->start + cover->len == start &&
        cover->flags == rights) {
        cover->len += end - start;                  /* extend the previous run */
        return 0;
    }
    if (cover != NULL && cover->start <= start && cover->start + cover->len >= end) {
        cover->flags |= rights;                     /* page shared with a segment */
        return 0;
    }
    if (userspace_vma_add(us, VMA_IMAGE, rights, start, end - start) != 0) return -1;
    /* merge with the segment that begins exactly at `end` when rights match */
    {
        user_vma_t *after = userspace_vma_find(us, end);
        user_vma_t *me = userspace_vma_find(us, start);
        if (after != NULL && me != NULL && after->start == end &&
            after->flags == me->flags) {
            me->len += after->len;
            after->type = VMA_FREE;
            after->flags = 0;
            after->start = 0;
            after->len = 0;
        }
    }
    return 0;
}

int userspace_elf_map(userspace_t *us, uint64_t vaddr, uint64_t filesz,
                      uint64_t memsz, uint32_t default_rwx,
                      const uint8_t *page_rwx, const uint8_t *filedata)
{
    uint64_t start, end, data_hi;
    uint64_t run_start = 0;
    uint32_t run_rights = 0;
    int have_run = 0;

    if (us == NULL || !us->in_use || memsz == 0 || filedata == NULL) return -1;
    if (filesz > memsz) return -1;
    if (vaddr < USER_CODE_BASE || vaddr + memsz > USER_DATA_MAX) return -1;
    if (vaddr + memsz < vaddr) return -1;

    start = vaddr & ~0xFFFULL;
    end = (vaddr + memsz + 0xFFF) & ~0xFFFULL;
    data_hi = vaddr + filesz;

    for (uint64_t p = start; p < end; p += USER_PAGE) {
        uint64_t *pte = us_pte(us, p, 1);
        uint64_t pa;
        uint32_t rights;

        if (pte == NULL) return -1;
        rights = (page_rwx != NULL) ? (uint32_t)page_rwx[(p - start) / USER_PAGE]
                                    : default_rwx;
        rights |= VMA_R;
        if ((rights & VMA_W) != 0 && (rights & VMA_X) != 0) rights &= ~VMA_W;
        if ((*pte & PTE_P) == 0) {
            pa = (uint64_t)moe_pmm_alloc(1);
            if (pa == 0) return -1;
            memset((void *)(uintptr_t)pa, 0, USER_PAGE);
            *pte = (pa & ~0xFFFULL) | PTE_P | PTE_U;
            us_note_image_page(us, p, pa & ~0xFFFULL);
        }
        /* file bytes of this page; [filesz,memsz) is the zeroed BSS tail */
        if (data_hi > p && vaddr < p + USER_PAGE) {
            const uint64_t lo = (vaddr > p) ? vaddr : p;
            const uint64_t hi = (data_hi < p + USER_PAGE) ? data_hi : p + USER_PAGE;
            uint8_t *dst = (uint8_t *)(uintptr_t)((*pte & PTE_ADDR_MASK) + (lo - p));
            memcpy(dst, filedata + (lo - vaddr), (size_t)(hi - lo));
        }
        {
            uint64_t f = PTE_P | PTE_U;
            if ((rights & VMA_W) != 0) f |= PTE_W;
            if ((rights & VMA_X) == 0) f |= PTE_NX;
            *pte = (*pte & PTE_ADDR_MASK) | f;
        }
        if (have_run && rights == run_rights) {
            continue;                               /* same run, same rights */
        }
        if (have_run && us_elf_add_vma(us, run_start, p, run_rights) != 0) return -1;
        run_start = p;
        run_rights = rights;
        have_run = 1;
    }
    if (have_run && us_elf_add_vma(us, run_start, end, run_rights) != 0) return -1;
    if (us->pt == 0) {
        uint64_t *pt = us_pt_for(us, USER_CODE_BASE, 1);
        us->pt = (pt != NULL) ? (uint64_t)(uintptr_t)pt : 0;
    }
    us_flush(us);
    return 0;
}

/* ---------------- acceptance ---------------- */

static uint32_t g_checks;
static uint32_t g_failed;

static void st_report(const char *what, int ok)
{
    g_checks++;
    if (!ok) g_failed++;
    console_printf("userspace selftest: %s ... %s\n", what, ok ? "PASS" : "FAIL");
}

int userspace_selftest(void)
{
    userspace_t a, b, child;
    uint64_t pa0;
    uint64_t *pte;

    g_checks = 0;
    g_failed = 0;
    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    memset(&child, 0, sizeof(child));

    st_report("address space A created", userspace_create(&a) == 0);
    st_report("address space B created", userspace_create(&b) == 0);
    st_report("both use USER_CODE_BASE with private tables",
              a.pml4 != b.pml4 && a.pt != b.pt && a.pd != b.pd);

    /* a VMA never allocates: the first write fault (the hook) does */
    st_report("image segment starts without a physical page",
              userspace_vma_find(&a, USER_CODE_BASE) != NULL &&
              userspace_phys(&a, USER_CODE_BASE) == 0);
    st_report("the first touch lazily allocates a zeroed page",
              userspace_cow_fault(&a, USER_CODE_BASE) == 0);
    pa0 = userspace_phys(&a, USER_CODE_BASE);
    st_report("the allocated page is zeroed and recorded for the fork test",
              pa0 != 0 &&
              ((uint8_t *)(uintptr_t)(pa0 & ~0xFFFULL))[0] == 0 &&
              a.page_pa[0] == (pa0 & ~0xFFFULL));

    /* guards are outside every VMA */
    st_report("the stack guard page has no VMA",
              userspace_vma_find(&a, USER_STACK_LIMIT) == NULL);
    st_report("the stack segment starts above the guard page",
              userspace_vma_find(&a, USER_STACK_LIMIT + USER_PAGE_GUARD) != NULL);
    st_report("the mmap top guard page has no VMA",
              userspace_vma_find(&a, USER_MMAP_MAX) == NULL);

    /* the kernel identity map is shared, only the window is private */
    {
        uint64_t *kern = (uint64_t *)(uintptr_t)kernel_pml4_pa();
        uint64_t *kpdpt = (uint64_t *)(uintptr_t)(kern[0] & PTE_ADDR_MASK);
        uint64_t *updpt = (uint64_t *)(uintptr_t)a.pdpt;
        st_report("kernel identity map is visible from the user space",
                  (updpt[0] & PTE_ADDR_MASK) == (kpdpt[0] & PTE_ADDR_MASK));
        st_report("the private window PDPT slot differs from the kernel's",
                  (updpt[USER_PDPT_INDEX] & PTE_ADDR_MASK) !=
                  (kpdpt[USER_PDPT_INDEX] & PTE_ADDR_MASK));
    }

    /* distinct physical pages for the same VA in two spaces */
    ((uint8_t *)(uintptr_t)a.page_pa[0])[0] = 0xA5;
    if (userspace_cow_fault(&b, USER_CODE_BASE) == 0)
        ((uint8_t *)(uintptr_t)b.page_pa[0])[0] = 0x5A;
    st_report("windows are physically distinct",
              ((uint8_t *)(uintptr_t)a.page_pa[0])[0] == 0xA5 &&
              ((uint8_t *)(uintptr_t)b.page_pa[0])[0] == 0x5A);

    /* fork: COW sharing, then a private copy on the fault */
    st_report("COW fork succeeds", userspace_fork_create(&child, &a) == 0);
    pte = us_pte(&a, USER_CODE_BASE, 0);
    st_report("fork makes both mappings read-only and COW",
              pte != NULL && (*pte & (PTE_P | PTE_W | PTE_COW)) == (PTE_P | PTE_COW));
    st_report("the shared frame has two references",
              userspace_frame_refs(a.page_pa[0]) == 2);
    st_report("the child COW fault makes a private copy",
              userspace_cow_fault(&child, USER_CODE_BASE) == 0 &&
              child.page_pa[0] != a.page_pa[0]);
    st_report("the parent frame dropped back to one reference",
              userspace_frame_refs(a.page_pa[0]) == 1);
    st_report("the parent COW fault reuses its own frame",
              userspace_cow_fault(&a, USER_CODE_BASE) == 0 &&
              a.page_pa[0] == pa0);

    /* unmapping hands the frame back to the PMM (and only the range) */
    {
        const uint64_t free_before = moe_pmm_free_count();
        (void)userspace_unmap(&a, USER_CODE_BASE, USER_PAGE);
        st_report("munmap returns the frame to the PMM",
                  moe_pmm_free_count() == free_before + 1);
        st_report("munmap clears the PTE but keeps the rest of the segment",
                  userspace_phys(&a, USER_CODE_BASE) == 0 &&
                  userspace_vma_find(&a, USER_CODE_BASE + USER_PAGE) != NULL);
    }

    userspace_destroy(&a);
    userspace_destroy(&b);
    userspace_destroy(&child);
    st_report("address spaces released", !a.in_use && !b.in_use && !child.in_use);

    console_printf("userspace selftest: RESULT %s (%u/%u)\n",
                   (g_failed == 0) ? "PASS" : "FAIL",
                   g_checks - g_failed, g_checks);
    return (g_failed == 0) ? 0 : 1;
}
