/* SutureOS: EL0 指针/字符串合法性检查 (hudos el0_ptr_ok/el0_str_ok 移植)
 * 仅当 g_el0_active=1 时检查，防止用户传内核指针
 */
#include <stitch/types.h>
#include <stitch/console.h>
#include "el0_validate.h"
#include "mmu.h"          /* mmu_walk(): fall back to the live page tables */

#define EL0_MAX_RANGES 8

typedef struct {
    uint64_t start;
    uint64_t len;
} el0_range_t;

static el0_range_t el0_ranges[EL0_MAX_RANGES];
static int el0_range_cnt = 0;
static int g_el0_active = 0;

void el0_validate_init(void) { el0_range_cnt = 0; g_el0_active = 0; }

void el0_set_active(int active) { g_el0_active = active; }

/* 授权用户可访问范围：镜像、栈、参数页 */
int el0_grant_range(uint64_t start, uint64_t len)
{
    (void)start; (void)len;
    if (el0_range_cnt >= EL0_MAX_RANGES) return -1;
    el0_ranges[el0_range_cnt].start = start;
    el0_ranges[el0_range_cnt].len = len;
    el0_range_cnt++;
}

/* v0.58.0: a buffer does not have to live inside the granted image window to be
 * a legitimate user pointer. brk()/mmap() memory (the anonymous heap and every
 * MAP_SHARED memfd mapping) is mapped user-accessible *after* the launch-time
 * grant, and a Wayland client writes its pixels from exactly such a mapping -
 * without this walk, write(fd, mapped_pixels, n) failed with -EPERM ("bad ptr")
 * even though the pages were perfectly valid user pages.
 *
 * Accepted only when every page of [va, va+len) is PRESENT and USER: kernel
 * mappings have U/S=0, so a kernel pointer is still rejected. create=0 keeps
 * this read-only (mmu_walk must never allocate a page table from here). */
static int el0_user_pages_ok(uint64_t va, uint64_t len)
{
    uint64_t *pml4 = (uint64_t *)(uintptr_t)read_cr3();
    uint64_t p = va & ~0xFFFull;
    const uint64_t end = (va + len + 0xFFFull) & ~0xFFFull;

    for (; p < end; p += 0x1000ULL) {
        uint64_t *pte = mmu_walk(pml4, 0, p, 0);
        if (pte == NULL) return 0;
        if ((*pte & PTE_P) == 0) return 0;
        if ((*pte & PTE_U) == 0) return 0;
    }
    return 1;
}

/* 检查指针是否在授权范围内 */
int el0_ptr_ok(uint64_t va, uint64_t len)
{
    if (!g_el0_active || !len) return 1;
    if (!va) return 0;
    for (int i = 0; i < el0_range_cnt; i++)
        if (va >= el0_ranges[i].start &&
            va + len <= el0_ranges[i].start + el0_ranges[i].len)
            return 1;
    if (el0_user_pages_ok(va, len)) return 1;
    console_printf("[el0] bad ptr va=%p len=%llu\n", (void*)va, len);
    return 0;
}

/* 检查字符串是否以 \0 结尾且在授权范围内 */
int el0_str_ok(const char *str)
{
    if (!g_el0_active) return 1;
    if (!str) return 0;
    for (int i = 0; i < el0_range_cnt; i++) {
        uint64_t start = el0_ranges[i].start;
        uint64_t end = start + el0_ranges[i].len;
        uint64_t p = (uint64_t)(uintptr_t)str;
        if (p < start || p >= end) continue;
        while (p < end) {
            if (*(volatile char *)p == 0) return 1;
            p++;
        }
        return 0;  /* 没找到 \0 */
    }
    /* v0.74 (M3): a disk ELF is mapped far beyond the legacy 64 KiB grant
     * window (the ring-3 desktop shell's .rodata alone is past 0x40010000), and
     * brk/mmap buffers live outside it too.  el0_ptr_ok() already falls back
     * to the live page tables for exactly that reason; without the same
     * fallback here every syscall taking a path (open, stat, execve...) failed
     * with -1 for the ELF shell ("[gui-shell] ring3: no /dev/fb0 (fd=-1)").
     * Walk the string page by page, accepting only present+user pages, and
     * cap the scan so an unterminated string costs at most one page check per
     * 4 KiB. */
    {
        uint64_t p = (uint64_t)(uintptr_t)str;
        for (uint32_t i = 0; i < 4096u; i++) {
            if ((i & 0xFFFull) == 0 && !el0_user_pages_ok(p + i, 1)) return 0;
            if (*(volatile char *)(p + i) == '\0') return 1;
        }
        return 0;
    }
}
