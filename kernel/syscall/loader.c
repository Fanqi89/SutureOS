/* SutureOS: user page allocator + the (legacy) ELF load probe.
 *
 * v0.73 (W1): loader_alloc_page() used to hand out pages from a 1 MiB static
 * pool (`user_page_pool[256][512]`); it now allocates from the PMM, so the pages
 * it returns are ordinary physical frames that the VMA address spaces can also
 * use and that are returned by loader_free_page(). The function names stay
 * because kernel/ipc/memfd.c and the kernel-context mmap path in mem.c use them.
 *
 * The ELF side here is the *probe* form (it loads into the identity-mapped
 * window and returns the geometry); the real per-process ELF load path is the
 * VMA-based userspace_load() in kernel/syscall/userspace.c. keepp this file's
 * ELF code path honest: it does not map page-table entries by itself.
 */
#include <stitch/types.h>
#include <stitch/string.h>
#include <stitch/console.h>
#include <stitch/selftest.h>
#include "loader.h"
#include "el0_validate.h"
#include "syscall.h"
#include "mmu.h"
#include "userspace.h"   /* VMA_* rights, image window */
#include <stitch/user_context.h>
#include "task.h"
#include "vfs.h"
#include "el0_switch.h"

#define ELF_MAGIC 0x464C457F
#define ET_EXEC 2
#define EM_X86_64 62
#define PT_LOAD 1

struct elf64_ehdr {
    uint8_t  e_ident[16];
    uint16_t e_type, e_machine;
    uint32_t e_version;
    uint64_t e_entry;
    uint64_t e_phoff;
    uint64_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize, e_phentsize, e_phnum;
    uint16_t e_shentsize, e_shnum, e_shstrndx;
} __attribute__((packed));

struct elf64_phdr {
    uint32_t p_type, p_flags;
    uint64_t p_offset, p_vaddr, p_paddr;
    uint64_t p_filesz, p_memsz, p_align;
} __attribute__((packed));

struct elf64_shdr {
    uint32_t sh_name, sh_type;
    uint64_t sh_flags, sh_addr, sh_offset, sh_size;
    uint32_t sh_link, sh_info;
    uint64_t sh_addralign, sh_entsize;
} __attribute__((packed));

#define SHF_WRITE     0x1u
#define SHF_ALLOC     0x2u
#define SHF_EXECINSTR 0x4u

int elf_read_image(const void *buf, size_t len, uint64_t *out_entry,
                   elf_seg_t *segs, int *out_nseg, uint64_t *out_end)
{
    const struct elf64_ehdr *eh = (const struct elf64_ehdr *)buf;
    int n = 0;
    uint64_t end = 0;

    if (buf == NULL || len < sizeof(struct elf64_ehdr)) return -1;
    if (*(const uint32_t *)eh->e_ident != ELF_MAGIC) return -1;
    if (eh->e_type != ET_EXEC || eh->e_machine != EM_X86_64) return -1;
    if (eh->e_phnum == 0 || eh->e_phnum > 64) return -1;
    if (eh->e_phentsize < sizeof(struct elf64_phdr)) return -1;
    if (eh->e_phoff > len ||
        (uint64_t)eh->e_phnum * eh->e_phentsize > len - eh->e_phoff)
        return -1;

    for (int i = 0; i < eh->e_phnum; i++) {
        const struct elf64_phdr *ph = (const struct elf64_phdr *)
            ((const uint8_t *)buf + eh->e_phoff + (uint64_t)i * eh->e_phentsize);
        uint64_t seg_end;

        if (ph->p_type != PT_LOAD || ph->p_memsz == 0) continue;
        if (ph->p_offset > len || ph->p_filesz > len - ph->p_offset) return -1;
        if (ph->p_filesz > ph->p_memsz) return -1;
        if (ph->p_vaddr < USER_CODE_BASE) return -1;      /* below the image window */
        seg_end = ph->p_vaddr + ph->p_memsz;
        if (seg_end < ph->p_vaddr || seg_end > USER_DATA_MAX) return -1;
        if (n >= ELF_SEG_MAX) return -1;
        segs[n].vaddr = ph->p_vaddr;
        segs[n].filesz = ph->p_filesz;
        segs[n].memsz = ph->p_memsz;
        segs[n].offset = ph->p_offset;
        segs[n].flags = ph->p_flags;
        n++;
        if (seg_end > end) end = seg_end;
    }
    if (n == 0) return -1;
    if (eh->e_entry < USER_CODE_BASE || eh->e_entry >= end) return -1;
    *out_entry = eh->e_entry;
    *out_nseg = n;
    *out_end = (end + 0xFFF) & ~0xFFFULL;
    return 0;
}

int elf_segment_rights(const void *buf, size_t len, const elf_seg_t *seg,
                       uint8_t *out, uint64_t out_cap)
{
    const struct elf64_ehdr *eh = (const struct elf64_ehdr *)buf;
    const uint64_t start = seg->vaddr & ~0xFFFULL;
    const uint64_t end = (seg->vaddr + seg->memsz + 0xFFF) & ~0xFFFULL;
    const uint64_t np = (end - start) / 4096u;
    uint32_t base;

    if (buf == NULL || seg == NULL || out == NULL || np == 0 || np > out_cap)
        return -1;
    /* Default from the program header, with W^X resolved by preferring X. */
    base = VMA_R;
    if ((seg->flags & ELF_PF_W) != 0 && (seg->flags & ELF_PF_X) == 0) base |= VMA_W;
    if ((seg->flags & ELF_PF_X) != 0) base |= VMA_X;
    for (uint64_t p = 0; p < np; p++) out[p] = 0;

    /* Refine from the section table: exec sections are R-X, everything else that
     * is allocated is RW. A page touched by both keeps X (the stricter side). */
    if (eh->e_shoff != 0 && eh->e_shnum != 0 &&
        eh->e_shentsize >= sizeof(struct elf64_shdr) &&
        eh->e_shoff <= len &&
        (uint64_t)eh->e_shnum * eh->e_shentsize <= len - eh->e_shoff) {
        for (int i = 0; i < eh->e_shnum; i++) {
            const struct elf64_shdr *sh = (const struct elf64_shdr *)
                ((const uint8_t *)buf + eh->e_shoff + (uint64_t)i * eh->e_shentsize);
            uint64_t first, last, p;

            if ((sh->sh_flags & SHF_ALLOC) == 0 || sh->sh_size == 0) continue;
            if (sh->sh_addr < start || sh->sh_addr >= end) continue;
            first = (sh->sh_addr - start) / 4096u;
            last = (sh->sh_addr + sh->sh_size - 1 - start) / 4096u;
            if (last >= np) last = np - 1;
            for (p = first; p <= last; p++) {
                if ((sh->sh_flags & SHF_EXECINSTR) != 0) out[p] |= VMA_R | VMA_X;
                else out[p] |= VMA_R | VMA_W;
            }
        }
    }
    /* v0.74: OR the section attributes instead of letting the last section
     * overwrite a shared page.  In a single RWE PT_LOAD the page that holds the
     * tail of .text and the head of .rodata must stay executable (RWE loses W),
     * while pages that carry the tail of .rodata and the head of .data/.got
     * must be writable.  Pages no section claims fall back to the program
     * header defaults. */
    for (uint64_t p = 0; p < np; p++) {
        if (out[p] == 0) out[p] = (uint8_t)base;
        if ((out[p] & VMA_W) != 0 && (out[p] & VMA_X) != 0)
            out[p] &= (uint8_t)~VMA_W;
    }
    return (int)np;
}

/* Legacy identity probe: parse the same headers and copy the segments to their
 * link addresses (the kernel identity mapping). It is not the ring-3 loader any
 * more - that is user_run_disk_elf() + userspace_elf_map(). */
int elf_load_user(const void *buf, size_t len,
                  uint64_t *out_entry, uint64_t *out_base, uint64_t *out_end)
{
    elf_seg_t segs[ELF_SEG_MAX];
    uint64_t entry, end, base = ~0ULL;
    int n = 0;

    if (elf_read_image(buf, len, &entry, segs, &n, &end) != 0) return -1;
    for (int i = 0; i < n; i++) {
        uint8_t *dst = (uint8_t *)(uintptr_t)segs[i].vaddr;
        memset(dst, 0, (size_t)segs[i].memsz);
        memcpy(dst, (const uint8_t *)buf + segs[i].offset, (size_t)segs[i].filesz);
        if (segs[i].vaddr < base) base = segs[i].vaddr;
        console_printf("[loader] PT_LOAD vaddr=%p filesz=%llu memsz=%llu flags=%x\n",
                       (void *)segs[i].vaddr, segs[i].filesz, segs[i].memsz,
                       (uint64_t)segs[i].flags);
    }
    *out_entry = entry;
    *out_base = base;
    *out_end = end;
    return 0;
}

/* ---------------- PMM-backed user page allocator ---------------- */

extern uintptr_t moe_pmm_alloc(uint32_t n);
extern void moe_pmm_free(uintptr_t base, uint32_t n);
extern uint64_t moe_pmm_free_count(void);

void *loader_alloc_page(void)
{
    const uintptr_t pa = moe_pmm_alloc(1);
    if (pa == 0) return NULL;
    memset((void *)pa, 0, 4096);
    return (void *)pa;
}

void loader_free_page(void *page)
{
    const uintptr_t addr = (uintptr_t)page;
    if (addr == 0 || (addr & 0xFFFu) != 0) return;      /* not a page start */
    moe_pmm_free(addr, 1);
}

/* Free physical pages left in the PMM (the loader no longer owns a pool of its
 * own; kept for callers that ask "how much is available"). */
uint32_t loader_pool_free_pages(void)
{
    const uint64_t n = moe_pmm_free_count();
    return (n > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)n;
}

/* Self test: the allocator hands out distinct, page-aligned, zeroed PMM frames
 * and gives them back on free (the PMM free count returns to its baseline). */
void st_loader_pool_test(void)
{
    void *pages[8];
    bool ok = true;
    const uint64_t before = moe_pmm_free_count();

    for (int i = 0; i < 8; i++) {
        pages[i] = loader_alloc_page();
        ok = ok && (pages[i] != NULL);
        ok = ok && (((uintptr_t)pages[i] & 0xFFFu) == 0);
        if (pages[i] != NULL) {
            const uint8_t *b = (const uint8_t *)pages[i];
            ok = ok && (b[0] == 0 && b[2047] == 0 && b[4095] == 0);
        }
    }
    for (int i = 0; i < 8; i++)
        for (int j = i + 1; j < 8; j++)
            if (pages[i] != NULL && pages[j] != NULL) ok = ok && (pages[i] != pages[j]);
    for (int i = 0; i < 8; i++)
        if (pages[i] != NULL) loader_free_page(pages[i]);
    ok = ok && (moe_pmm_free_count() == before);
    st_run("loader_pool", ok);
}

extern void *vfs_read_file(const char *path, size_t *len);

int syscall_execve(uint64_t path_ptr, uint64_t argv_ptr, uint64_t envp_ptr,
                   uint64_t a4, uint64_t a5, uint64_t a6)
{
    (void)a4; (void)a5; (void)a6;
    const char *path = (const char *)(uintptr_t)path_ptr;
    (void)argv_ptr; (void)envp_ptr;
    EL0_STR(path);

    size_t len;
    void *buf = vfs_read_file(path, &len);
    if (!buf) return (uint64_t)-2;

    uint64_t entry, base, end;
    if (elf_load_user(buf, len, &entry, &base, &end) < 0) return (uint64_t)-1;

    uint64_t user_pml4;
    if (mmu_clone_for_el0(read_cr3(), &user_pml4, base, end - base) < 0)
        return (uint64_t)-1;

    el0_validate_init();
    el0_grant_range(base, end - base);

    static uint64_t user_stack_pool[16][1024] __attribute__((aligned(4096)));
    static int stack_pool_used = 0;
    if (stack_pool_used >= 16) return (uint64_t)-1;
    uint64_t ustack = (uint64_t)&user_stack_pool[stack_pool_used][1024];
    stack_pool_used++;

    user_context_t uctx;
    user_context_init(&uctx, entry, ustack, 0);

    extern void task_set_user_pml4(int tid, uint64_t pml4);
    extern sched_cpu_t sched_cpu;
    task_set_user_pml4(sched_cpu.current, user_pml4);

    el0_set_active(1);
    el0_enter_user(&uctx);      /* single address space: U/S bits isolate */
    return 0;
}
