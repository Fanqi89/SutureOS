/* SutureOS: per-process user address space with a VMA table (W1, v0.73).
 *
 * Layout (docs/kernel-userland-split.md §3) - a private PML4[0] / PDPT[1] window
 * per process (1 GiB..2 GiB), i.e. exactly the slot the old fixed 64 KiB window
 * already used:
 *
 *   0x40000000 USER_CODE_BASE   image / ELF segments (ELF: R-X, blob: RWX)
 *   0x44000000 USER_DATA_MAX    image capacity ceiling (64 MiB)
 *   0x44000000 USER_HEAP_START  brk heap (RW, NX, lazy)
 *   0x50000000 USER_HEAP_MAX  = USER_MMAP_START
 *   0x70000000 USER_MMAP_MAX  = end of mmap region (top guard page above)
 *   0x7FF00000 USER_STACK_TOP   stack, grows down (RW, NX, lazy, max 8 MiB)
 *   0x7F000000 USER_STACK_LIMIT one guard page sits below this
 *
 * Rules:
 *  - one VMA table per process (<= 32 entries: type/flags/start/len); mmap /
 *    munmap / mprotect / brk / execve all go through it;
 *  - a VMA never allocates frames: the first touch #PF allocates a zeroed page
 *    from the PMM according to the VMA's rights (userspace_cow_fault is the
 *    hook kernel/interrupts/intr.c calls for every user #PF);
 *  - the stack guard page and the page above USER_MMAP_MAX are deliberately
 *    outside every VMA, so crossing them is fatal (#PF -> kill) and is logged
 *    as `[vma] fault ...` before the killer runs;
 *  - physical frames come from moe_pmm_alloc(); munmap and process exit hand
 *    them back and clear the VMA. fork shares private frames copy-on-write
 *    with a reference count (rolled back atomically when the table is full);
 *  - W^X: stack/heap/mmap PTEs carry PTE_NX, mprotect refuses W+X, and pages
 *    become writable only through VMA rights. The flat built-in blobs are a
 *    single RWX image because a flat blob carries no segment boundaries; the
 *    ELF loader path (loader.c elf_load_user) maps per-segment rights.
 */
#ifndef SUTUREOS_USERSPACE_H
#define SUTUREOS_USERSPACE_H

#include <stitch/types.h>

/* ---------------- layout (contract §3) ---------------- */
#define USER_CODE_BASE       0x40000000ull
/* v0.74 (M3): the ring-3 Rust desktop shell needs ~40 MiB of image (.bss for
 * the three frame buffers, window layers, wallpaper and acrylic scratch) and
 * the old 16 MiB ceiling could not hold it.  The image window was widened to
 * 64 MiB and the brk heap moved up with it; the heap still ends at the same
 * 0x50000000 where the mmap window starts.  Only addresses change: every
 * allocation remains lazy, so an idle system costs no extra frames. */
#define USER_DATA_MAX        0x44000000ull
#define USER_HEAP_START      0x44000000ull
#define USER_HEAP_MAX        0x50000000ull
#define USER_MMAP_START      0x50000000ull
#define USER_MMAP_MAX        0x70000000ull
#define USER_STACK_TOP       0x7FF00000ull
#define USER_STACK_LIMIT     0x7F000000ull
#define USER_PAGE            4096ull
#define USER_PAGE_GUARD      USER_PAGE
#define USER_IMAGE_MAX       (16ull * USER_PAGE)      /* flat blob cap: 64 KiB */

/* Compatibility names still used by kernel/syscall/process.c (not in W1's file
 * set): USERSPACE_VA is the image base and USERSPACE_BYTES the size of the
 * page-table/user grant window (now the 64 KiB image capacity). */
#define USERSPACE_VA         USER_CODE_BASE
#define USERSPACE_CODE_PAGES 8
#define USERSPACE_PAGES      16
#define USERSPACE_BYTES      USER_IMAGE_MAX

/* ---------------- VMA types / rights ---------------- */
#define VMA_FREE    0u
#define VMA_IMAGE   1u
#define VMA_HEAP    2u
#define VMA_MMAP    3u
#define VMA_MEMFD   4u

#define VMA_R       0x01u
#define VMA_W       0x02u
#define VMA_X       0x04u

#define USER_VMA_MAX 32

typedef struct {
    uint32_t type;              /* VMA_* */
    uint32_t flags;             /* VMA_R | VMA_W | VMA_X */
    uint64_t start;             /* first address of the segment */
    uint64_t len;               /* length in bytes (page aligned) */
} user_vma_t;

/* A user address space: the private page-table chain, the VMA table and the
 * compatibility view of the first image pages (process.c's fork self-test reads
 * `pt` and `page_pa[0]`, so those two stay meaningful). */
typedef struct {
    uint64_t pml4;              /* physical address of the PML4 */
    uint64_t pdpt;              /* physical address of the private PDPT */
    uint64_t pd;                /* physical address of the private PD */
    uint64_t pt;                /* PT covering USER_CODE_BASE (image window) */
    uint64_t page_pa[USERSPACE_PAGES];  /* frame behind the first 16 image pages */
    user_vma_t vma[USER_VMA_MAX];
    uint64_t brk;               /* current program break (heap top) */
    uint64_t mmap_next;         /* next mmap VA candidate */
    uint64_t entry;             /* user rip for the next iretq (default CODE_BASE) */
    int      in_use;
} userspace_t;

/* Build a fresh address space: private tables, an image VMA of USER_IMAGE_MAX
 * bytes (empty) and the lazily grown stack VMA. Returns 0 / -1 (no memory). */
int userspace_create(userspace_t *us);

/* fork(): COW clone. Copies the VMA table and every present private page as
 * read-only + PTE_COW, bumping the frame reference count; MAP_SHARED (memfd)
 * pages stay shared and writable. Returns 0 / -1. */
int userspace_fork_create(userspace_t *child, const userspace_t *parent);

/* Reset the image + stack + heap + mmap state, then copy a flat blob into the
 * image VMA (pages are prefaulted here - it is the legacy run <name> path).
 * Returns 0 / -1. */
int userspace_load(userspace_t *us, const uint8_t *blob, uint64_t len);

uint64_t userspace_entry(const userspace_t *us);
uint64_t userspace_stack_top(const userspace_t *us);

/* Release every page the process owns (anonymous frames via the reference
 * count, memfd frames untouched), the page tables, and clear the VMA table. */
void userspace_destroy(userspace_t *us);

/* The #PF hook. Resolves a copy-on-write fault, lazily allocates a page for a
 * VMA (user or kernel touch), and kills (returns -1 after logging
 * `[vma] fault ...`) for a guard page, an unmapped address, a write to a
 * read-only page (code) or an execute of an NX page. intr.c turns -1 into the
 * ring-3 kill. */
int userspace_cow_fault(userspace_t *us, uint64_t fault_va);

/* Reference count of a shared frame (0 when the frame has a single owner). */
uint32_t userspace_frame_refs(uint64_t pa);

/* ---------------- VMA-level helpers used by kernel/syscall/mem.c ---------- */

/* The VMA containing `va`, or NULL. */
user_vma_t *userspace_vma_find(userspace_t *us, uint64_t va);

/* Add a segment; rejects overlaps and a full table. len is page rounded by the
 * caller. Returns 0 / -1. */
int userspace_vma_add(userspace_t *us, uint32_t type, uint32_t flags,
                      uint64_t start, uint64_t len);

/* Split the VMA containing `va` into [start,va) and [va,end). Used before a
 * partial mprotect/munmap changes one half. Returns 0 / -1 (no slot). */
int userspace_vma_split(userspace_t *us, uint64_t va);

/* Drop the part of the VMA table that covers [start, start+len). */
int userspace_vma_remove(userspace_t *us, uint64_t start, uint64_t len);

/* First fit for `len` bytes in the mmap region (ascending from mmap_next, never
 * touching the top guard page). Returns the VA or 0. */
uint64_t userspace_alloc_mmap(userspace_t *us, uint64_t len);

/* Make sure the intermediate page tables (the PT for each 2 MiB slot) exist for
 * [va, va+len). Pages stay absent (lazy). Returns 0 / -1. */
int userspace_ensure_tables(userspace_t *us, uint64_t va, uint64_t len);

/* Allocate (zeroed) and map every absent page of [va, va+len) using the rights
 * of its VMA. Returns 0 / -1. */
int userspace_prefault(userspace_t *us, uint64_t va, uint64_t len);

/* Physical (identity-mapped) address of the frame behind the present page `va`,
 * or 0. Used by exec/argv code that must write into user memory from ring 0. */
uint64_t userspace_phys(userspace_t *us, uint64_t va);

/* Unmap [va, va+len): frees anonymous frames (memfd frames stay with the
 * object), clears PTEs and the covered VMAs. Returns 0 / -EINVAL. */
int userspace_unmap(userspace_t *us, uint64_t va, uint64_t len);

/* Apply rwx rights to [va, va+len) (existing pages and future lazy pages).
 * Refuses W+X. Returns 0 / -EINVAL / -ENOMEM. */
int userspace_protect(userspace_t *us, uint64_t va, uint64_t len, uint32_t rwx);

/* brk(2): query with addr == 0, grow (lazy) or shrink (frees pages). Returns the
 * current break (also on failure, POSIX brk semantics). */
uint64_t userspace_brk(userspace_t *us, uint64_t addr);

/* ---------------- disk ELF image (W5) ------------------------------------ */

/* Drop the image/heap/mmap segments and their frames (keeps the page tables and
 * the lazily grown stack); the caller then maps the ELF segments and calls
 * userspace_set_entry(). */
void userspace_reset(userspace_t *us);

/* Map one ELF PT_LOAD segment into the image window: pages come from the PMM,
 * `filedata` is copied over [vaddr, vaddr+filesz) and the [filesz, memsz) tail
 * stays zero (BSS). Rights come either from `default_rwx` (VMA_R|VMA_W|VMA_X) or
 * from `page_rwx`, one byte per 4 KiB page starting at vaddr&~0xFFF (that is how
 * elf_segment_rights() splits a GNU-ld RWX segment into R-X text and RW data);
 * W+X is refused by preferring X. Pages with identical rights become one VMA.
 * Returns 0 / -1. */
int userspace_elf_map(userspace_t *us, uint64_t vaddr, uint64_t filesz,
                      uint64_t memsz, uint32_t default_rwx,
                      const uint8_t *page_rwx, const uint8_t *filedata);

/* The entry point the next iretq must use (ELF e_entry). */
void userspace_set_entry(userspace_t *us, uint64_t entry);

/* Self test: two spaces both at USER_CODE_BASE with distinct pages, the kernel
 * map shared, guards absent, a lazy stack page allocated on demand and a COW
 * fork resolved with one reference. Prints "userspace selftest: ..." lines. */
int userspace_selftest(void);

#endif /* SUTUREOS_USERSPACE_H */
