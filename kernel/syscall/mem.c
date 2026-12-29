/* SutureOS: user memory syscalls - brk / mmap / mprotect / munmap (W1, v0.73).
 *
 * Inside a ring-3 process every one of these goes through the per-process VMA
 * table (kernel/syscall/userspace.c): a segment is created without any physical
 * page and the first touch #PF allocates and maps a zeroed frame from the PMM,
 * with the rights of the segment. munmap and process exit hand the frames back.
 *
 * Kernel context (no process: boot self-tests, memfd_selftest and the `shmtest`
 * shell command) keeps the previous behaviour - a page pool allocation mapped
 * into the live kernel page tables - so those tests are untouched by the VMA
 * world. The two worlds never share addresses: kernel-context mappings land in
 * the old descending window near 2 GiB of the *kernel* PML4, not in a process.
 */
#include <stitch/types.h>
#include <stitch/console.h>
#include "task.h"
#include "el0_validate.h"
#include "dev_io.h"   /* /dev/fb0 mmap (W3) */
#include "mmu.h"
#include "loader.h"
#include "userspace.h"
#include "process.h"      /* proc_current_us(): NULL in kernel context */
#include "../ipc/memfd.h"

/* Kernel-context (legacy) heap window: only the boot self-test and kernel-side
 * users of mmap ever see it. */
#define USER_HEAP_START_LEGACY 0x40000000ull
#define USER_HEAP_MAX_LEGACY   0x80000000ull

/* Prot / flags per Linux x86_64 (the numbers user/lib and musl pass through). */
#define MAP_ANONYMOUS 0x20
#define MAP_PRIVATE   0x02
#define MAP_SHARED_   0x01
#define MAP_FIXED     0x10
#define PROT_READ     0x1
#define PROT_WRITE    0x2
#define PROT_EXEC     0x4

#define ENOMEM_ 12
#define EINVAL_ 22

/* Software PTE bit used by memfd mappings (memfd.c): the frame belongs to the
 * memfd object and must not be recycled by munmap. Bit 9 is also PTE_COW, but a
 * memfd page is never a COW page (the VMA type decides, see userspace.c). */
#define PTE_MEMFD (1ull << 9)

/* The current ring-3 process's address space, or NULL in kernel context. */
static userspace_t *current_space(void)
{
    return proc_current_us();
}

/* ---------------- kernel-context (legacy) mmap ---------------- */

static uint64_t g_legacy_cursor = 0;

static uint64_t legacy_map_alloc(uint64_t nlen)
{
    if (g_legacy_cursor == 0) g_legacy_cursor = USER_HEAP_MAX_LEGACY;
    if (nlen == 0 || nlen > g_legacy_cursor - USER_HEAP_START_LEGACY) return 0;
    g_legacy_cursor = (g_legacy_cursor - nlen) & ~0xFFFULL;
    if (g_legacy_cursor < USER_HEAP_START_LEGACY) {
        g_legacy_cursor = USER_HEAP_MAX_LEGACY;
        return 0;
    }
    return g_legacy_cursor;
}

/* ---------------- brk ---------------- */

uint64_t sys_brk(uint64_t addr, uint64_t a2, uint64_t a3,
                 uint64_t a4, uint64_t a5, uint64_t a6)
{
    userspace_t *us = current_space();
    (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
    if (us != NULL) return userspace_brk(us, addr);
    /* No process: brk has no meaning. Answer honestly instead of pretending. */
    return 0;
}

/* ---------------- mmap ---------------- */

/* memfd_create(2): allocate a shared-memory object (framed by kernel/ipc/memfd.c).
 * The object is usable both in kernel context (memfd_selftest / `shmtest`) and as
 * a MAP_SHARED backing inside a process (the Wayland shm pool path). */
uint64_t sys_memfd_create(uint64_t name, uint64_t flags,
                          uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    (void)flags; (void)a3; (void)a4; (void)a5; (void)a6;
    if (name == 0) return (uint64_t)-EINVAL_;
    {
        const int fd = memfd_create_obj();
        return (fd < 0) ? (uint64_t)-ENOMEM_ : (uint64_t)(int64_t)fd;
    }
}

/* Is [va, va+len) a legal place for an mmap?  A caller may name an address
 * itself (musl maps its TLS at the heap base returned by brk(0)), so the data
 * regions are accepted as well as the dedicated mmap window.  The stack, its
 * guard and anything outside the user half are refused. */
static int mmap_addr_ok(uint64_t va, uint64_t len)
{
    if (va == 0 || len == 0) return 0;
    if (va + len < va) return 0;                       /* wrap */
    if ((va & 0xFFFULL) != 0) return 0;
    if (va >= USER_STACK_LIMIT) return 0;              /* stack + guard */
    if (va + len > USER_STACK_LIMIT) return 0;
    return 1;
}
/* MAP_FIXED: the caller names the exact address and Linux semantics say
 * the old mappings there are replaced. Unmap the pages (freeing their
 * frames) and drop the old VMA records, so the VMA add below sees free
 * space. musl's mallocng does exactly this: brk() grows the heap, then it
 * maps a PROT_NONE guard page over the first heap page with
 * MAP_FIXED|MAP_ANONYMOUS. */
static int mmap_fixed_prepare(userspace_t *us, uint64_t va, uint64_t len)
{
    if ((va & 0xFFFULL) != 0) return -EINVAL_;
    if (!mmap_addr_ok(va, len)) return -ENOMEM_;
    return userspace_unmap(us, va, len);
}

uint64_t sys_mmap(uint64_t addr, uint64_t len, uint64_t prot,
                  uint64_t flags, uint64_t fd, uint64_t offset)
{
    userspace_t *us = current_space();

    len = (len + 0xFFF) & ~0xFFFULL;

    if (us != NULL) {
        const uint32_t rwx = VMA_R |
                             (((prot & PROT_WRITE) != 0) ? VMA_W : 0) |
                             (((prot & PROT_EXEC) != 0) ? VMA_X : 0);

        if ((prot & PROT_WRITE) != 0 && (prot & PROT_EXEC) != 0)
            return (uint64_t)-EINVAL_;                 /* W^X */
        if (len == 0) return (uint64_t)-EINVAL_;

        if ((flags & MAP_ANONYMOUS) != 0) {
            /* the old contract: anonymous mappings are private */
            uint64_t va;
            if ((flags & MAP_PRIVATE) == 0) return (uint64_t)-EINVAL_;
            if ((flags & MAP_FIXED) != 0) {
                /* Linux: MAP_FIXED needs an explicit page-aligned address
                 * and replaces whatever was mapped there. */
                int rc;
                if (addr == 0) return (uint64_t)-EINVAL_;
                va = addr;
                rc = mmap_fixed_prepare(us, va, len);
                if (rc != 0) return (uint64_t)(int64_t)rc;
            } else {
                va = (addr != 0) ? (addr & ~0xFFFULL) : userspace_alloc_mmap(us, len);
                if (!mmap_addr_ok(va, len)) return (uint64_t)-ENOMEM_;
            }
            if (userspace_vma_add(us, VMA_MMAP, rwx, va, len) != 0)
                return (uint64_t)-ENOMEM_;
            /* Lazy: no page is allocated here - the first touch #PF does it. */
            return va;
        }

        /* A device fd (/dev/fb0) maps its own physical range through the device
         * front door; 0 means "not handled" and falls through to the checks. */
        if (dev_io_is_fd((int)fd)) {
            const int64_t dr = dev_io_mmap((int)fd, addr, len, prot, flags, offset);
            if (dr != 0) return (uint64_t)dr;
        }

        /* MAP_SHARED over a memfd: the frames belong to the object, the VMA only
         * records the mapping so munmap can clear the PTEs. */
        if ((flags & MAP_SHARED_) == 0) return (uint64_t)-EINVAL_;
        if ((offset & 0xFFFULL) != 0) return (uint64_t)-EINVAL_;
        if (!memfd_is_fd((int)fd)) return (uint64_t)-EINVAL_;
        if (len > (uint64_t)memfd_size((int)fd)) return (uint64_t)-EINVAL_;
        {
            uint64_t va;
            if ((flags & MAP_FIXED) != 0) {
                int rc;
                if (addr == 0) return (uint64_t)-EINVAL_;
                va = addr;
                rc = mmap_fixed_prepare(us, va, len);
                if (rc != 0) return (uint64_t)(int64_t)rc;
            } else {
                va = (addr != 0) ? (addr & ~0xFFFULL)
                                 : userspace_alloc_mmap(us, len);
                if (!mmap_addr_ok(va, len)) return (uint64_t)-ENOMEM_;
            }
            if (userspace_vma_add(us, VMA_MEMFD, rwx, va, len) != 0)
                return (uint64_t)-ENOMEM_;
            /* The tables must come from the process's PMM-backed chain before
             * memfd_map() walks them with the (kernel) mmu_walk helper. */
            if (userspace_ensure_tables(us, va, len) != 0) {
                (void)userspace_vma_remove(us, va, len);
                return (uint64_t)-ENOMEM_;
            }
            if (memfd_map(va, (int)fd, len, (prot & PROT_WRITE) != 0) != 0) {
                (void)userspace_vma_remove(us, va, len);
                return (uint64_t)-EINVAL_;
            }
            return va;
        }
    }

    /* ---- no process: legacy kernel-context mapping (boot self-tests) ---- */
    if (!(flags & MAP_ANONYMOUS)) {
        /* A device fd maps its own physical range (framebuffer), not a memfd.
         * dev_io_mmap follows the >0 handled / 0 not-handled / <0 error rule. */
        if (dev_io_is_fd((int)fd)) {
            const int64_t dr = dev_io_mmap((int)fd, addr, len, prot, flags, offset);
            if (dr != 0) return (uint64_t)dr;
        }
        if ((flags & MAP_SHARED_) == 0) return (uint64_t)-1;
        if (memfd_is_fd((int)fd) && (offset & 0xFFFULL) == 0 && len > 0) {
            const uint64_t vaddr = (addr != 0) ? (addr & ~0xFFFULL)
                                              : legacy_map_alloc(len);
            if (vaddr == 0 || vaddr < USER_HEAP_START_LEGACY ||
                vaddr + len > USER_HEAP_MAX_LEGACY)
                return (uint64_t)-ENOMEM_;
            if (memfd_map(vaddr, (int)fd, len, (prot & PROT_WRITE) != 0) != 0)
                return (uint64_t)-1;
            return vaddr;
        }
        return (uint64_t)-EINVAL_;
    }
    (void)offset;
    if ((flags & MAP_PRIVATE) == 0) return (uint64_t)-EINVAL_;
    if (len == 0) return (uint64_t)-EINVAL_;
    {
        const uint64_t vaddr = (addr != 0) ? (addr & ~0xFFFULL) : legacy_map_alloc(len);
        if (vaddr == 0 || vaddr < USER_HEAP_START_LEGACY ||
            vaddr + len > USER_HEAP_MAX_LEGACY)
            return (uint64_t)-ENOMEM_;
        for (uint64_t v = vaddr; v < vaddr + len; v += 0x1000ull) {
            uint64_t *pte = mmu_walk((uint64_t *)read_cr3(), 0, v, 1);
            if (pte == NULL) {
                for (uint64_t u = vaddr; u < v; u += 0x1000ull) {
                    uint64_t *p = mmu_walk((uint64_t *)read_cr3(), 0, u, 0);
                    if (p != NULL && (*p & PTE_P) != 0) loader_free_page((void *)(uintptr_t)(*p & ~0xFFFull));
                    if (p != NULL) *p = 0;
                }
                return (uint64_t)-ENOMEM_;
            }
            {
                void *page = loader_alloc_page();
                if (page == NULL) {
                    for (uint64_t u = vaddr; u < v; u += 0x1000ull) {
                        uint64_t *p = mmu_walk((uint64_t *)read_cr3(), 0, u, 0);
                        if (p != NULL && (*p & PTE_P) != 0) loader_free_page((void *)(uintptr_t)(*p & ~0xFFFull));
                        if (p != NULL) *p = 0;
                    }
                    return (uint64_t)-ENOMEM_;
                }
                {
                    uint64_t pte_val = (uint64_t)(uintptr_t)page | PTE_P | PTE_U;
                    if ((prot & PROT_WRITE) != 0) pte_val |= PTE_W;
                    *pte = pte_val;
                }
            }
        }
        mmu_flush_tlb();
        return vaddr;
    }
}

/* ---------------- mprotect ---------------- */

uint64_t sys_mprotect(uint64_t addr, uint64_t len, uint64_t prot,
                      uint64_t a4, uint64_t a5, uint64_t a6)
{
    userspace_t *us = current_space();
    (void)a4; (void)a5; (void)a6;
    if ((addr & 0xFFFULL) != 0 || len == 0) return (uint64_t)-EINVAL_;
    len = (len + 0xFFF) & ~0xFFFULL;
    if (us != NULL) {
        const uint32_t rwx = VMA_R |
                             (((prot & PROT_WRITE) != 0) ? VMA_W : 0) |
                             (((prot & PROT_EXEC) != 0) ? VMA_X : 0);
        const int rc = userspace_protect(us, addr, len, rwx);
        return (rc == 0) ? 0 : (uint64_t)rc;
    }
    /* kernel context: the boot self-test's mmap -> mprotect -> munmap round */
    if (addr < USER_HEAP_START_LEGACY || addr + len > USER_HEAP_MAX_LEGACY)
        return (uint64_t)-ENOMEM_;
    for (uint64_t v = addr; v < addr + len; v += 0x1000ull) {
        uint64_t *pte = mmu_walk((uint64_t *)read_cr3(), 0, v, 0);
        if (pte == NULL || (*pte & PTE_P) == 0) return (uint64_t)-ENOMEM_;
        if ((prot & PROT_WRITE) != 0) *pte |= PTE_W; else *pte &= ~PTE_W;
        if ((prot & PROT_EXEC) != 0) *pte &= ~PTE_NX; else *pte |= PTE_NX;
    }
    mmu_flush_tlb();
    return 0;
}

/* ---------------- munmap ---------------- */

uint64_t sys_munmap(uint64_t addr, uint64_t len,
                    uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    userspace_t *us = current_space();
    (void)a3; (void)a4; (void)a5; (void)a6;
    if ((addr & 0xFFFULL) != 0 || len == 0) return (uint64_t)-EINVAL_;
    len = (len + 0xFFF) & ~0xFFFULL;
    if (us != NULL) {
        const int rc = userspace_unmap(us, addr, len);
        return (rc == 0) ? 0 : (uint64_t)rc;
    }
    /* kernel context */
    if (addr < USER_HEAP_START_LEGACY || addr + len > USER_HEAP_MAX_LEGACY)
        return (uint64_t)-EINVAL_;
    for (uint64_t v = addr; v < addr + len; v += 0x1000ull) {
        uint64_t *pte = mmu_walk((uint64_t *)read_cr3(), 0, v, 0);
        if (pte != NULL && (*pte & PTE_P) != 0) {
            if ((*pte & PTE_MEMFD) == 0)
                loader_free_page((void *)(uintptr_t)(*pte & ~0xFFFull));
            *pte = 0;
        }
    }
    mmu_flush_tlb();
    return 0;
}
