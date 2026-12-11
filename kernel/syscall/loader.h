#ifndef STITCH_LOADER_H
#define STITCH_LOADER_H

#include <stitch/types.h>

/* ELF64 PT_LOAD segment (W5 / disk-ELF loader). `offset` is the file offset of
 * the segment's bytes; the VMA loader copies from there, zero-fills the
 * [filesz, memsz) tail (BSS) and maps the segment with its own rights. */
#define ELF_SEG_MAX 8

typedef struct {
    uint64_t vaddr;
    uint64_t filesz;
    uint64_t memsz;
    uint64_t offset;
    uint32_t flags;                 /* PF_R | PF_W | PF_X (ELF p_flags) */
} elf_seg_t;

#define ELF_PF_X 0x1u
#define ELF_PF_W 0x2u
#define ELF_PF_R 0x4u

/* Parse a static ELF64 executable into its PT_LOAD segments.
 * Accepts ET_EXEC / EM_X86_64 only (no PT_INTERP: the disk-ELF fixtures are
 * statically linked), validates that every segment lies inside the user image
 * window [USER_CODE_BASE, USER_DATA_MAX) and that its bytes are inside `len`.
 * Returns 0 with *out_nseg segments filled in, or -errno. */
int elf_read_image(const void *buf, size_t len, uint64_t *out_entry,
                   elf_seg_t *segs, int *out_nseg, uint64_t *out_end);

/* Legacy identity probe: parses the same headers and copies the segments to
 * their link addresses (the kernel's identity mapping). It is not the ring-3
 * loader any more - that is userspace_elf_map() in userspace.c. */
/* Per-page rights for one segment: a GNU ld segment built from user.ld is a
 * single RWX PT_LOAD (ld itself warns), so the W^X split has to come from the
 * section table - pages holding SHF_EXECINSTR sections become R|X, every other
 * allocated page becomes R|W (never both). `out` receives one VMA_R/W/X byte per
 * 4 KiB page of [vaddr&~0xFFF, vaddr+memsz). Returns the page count or -1. */
int elf_segment_rights(const void *buf, size_t len, const elf_seg_t *seg,
                       uint8_t *out, uint64_t out_cap);

int elf_load_user(const void *buf, size_t len,
                  uint64_t *out_entry, uint64_t *out_base, uint64_t *out_end);

int syscall_execve(uint64_t path_ptr, uint64_t argv_ptr, uint64_t envp_ptr,
                   uint64_t a4, uint64_t a5, uint64_t a6);

/* User page allocator: a page from the PMM, zeroed. loader_free_page() takes a
 * frame returned by loader_alloc_page(); loader_pool_free_pages() reports the
 * PMM's free pages for diagnostics. */
void *loader_alloc_page(void);
void loader_free_page(void *page);
uint32_t loader_pool_free_pages(void);
void st_loader_pool_test(void);

#endif
