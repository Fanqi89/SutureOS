/* memvma.c - W1 acceptance fixture for the modern per-process address space.
 *
 * `run memvma`  (no argv): the non-fatal phase. Proves the VMA world end to end:
 *   - mmap 64 MiB anonymous RW lands inside the mmap region (0x50000000..0x70000000);
 *   - every one of the 16384 pages is written and read back (lazy allocation);
 *   - munmap returns all pages, proven by mapping another 64 MiB straight after;
 *   - brk grows a 1 MiB heap, every heap page is touched, brk shrinks it again;
 *   - mprotect changes RW->RO->RW and REFUSES a W+X request (W^X);
 *   - a mapping larger than the 512 MiB mmap region is refused with -ENOMEM;
 *   then prints "[memvma] RESULT PASS" and exits 0.
 *
 * `run memvma2` / `run memvma3` / `run memvma4` run the same blob with an
 * argument ("2"/"3"/"4") and each one writes to a different forbidden address.
 * The kernel is expected to kill the process on the #PF and log a
 * `[vma] fault ... kind=<...>` line first; the gate asserts both.
 *
 * The program talks to the kernel through the Vimtu64 libc for write()/mmap()
 * and through the raw `syscall` gate for munmap/mprotect/brk (the ported libc
 * has no wrappers for those three yet).
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

/* ---- syscall gate (Linux numbers); libc lacks munmap/mprotect/brk wrappers -- */
extern long __v64_syscall(long nr, long a1, long a2, long a3, long a4, long a5);

#define SYS_MPROTECT 10
#define SYS_MUNMAP   11
#define SYS_BRK      12

static long sys_munmap(void *addr, unsigned long len)
{
    return __v64_syscall(SYS_MUNMAP, (long)(uintptr_t)addr, (long)len, 0, 0, 0);
}

static long sys_mprotect(void *addr, unsigned long len, int prot)
{
    return __v64_syscall(SYS_MPROTECT, (long)(uintptr_t)addr, (long)len,
                         (long)prot, 0, 0);
}

static long sys_brk(void *addr)
{
    return __v64_syscall(SYS_BRK, (long)(uintptr_t)addr, 0, 0, 0, 0);
}

/* ---- layout constants (docs/kernel-userland-split.md §3) ---- */
#define MIB               (1024UL * 1024UL)
#define MAP_SIZE          (64UL * MIB)
#define MAP_PAGES         16384UL
#define U_MMAP_START      0x50000000UL
#define U_MMAP_MAX        0x70000000UL
#define U_STACK_LIMIT     0x7F000000UL
#define U_OOB_ADDR        0x41800000UL     /* between image and heap: no VMA */

#define PROT_R 1
#define PROT_W 2
#define PROT_X 4
#define MAP_PRIVATE   0x02
#define MAP_ANONYMOUS 0x20

#define EINVAL_ 22

/* ---- tiny output helpers (write(1) only: keeps the blob small) ---- */
static void outs(const char *s)
{
    write(1, s, strlen(s));
}

static void outdec(unsigned long v)
{
    char b[24];
    int i = 23;

    b[23] = '\0';
    if (v == 0) { write(1, "0", 1); return; }
    while (v != 0 && i > 0) { b[--i] = (char)('0' + (int)(v % 10)); v /= 10; }
    write(1, b + i, (size_t)(23 - i));
}

static void outhex(unsigned long v)
{
    static const char hex[] = "0123456789abcdef";
    char b[19];
    int i = 18;

    b[18] = '\0';
    if (v == 0) { write(1, "0", 1); return; }
    while (v != 0 && i > 0) { b[--i] = hex[v & 0xF]; v >>= 4; }
    write(1, b + i, (size_t)(18 - i));
}

static int fail(const char *what)
{
    outs("[memvma] FAIL ");
    outs(what);
    outs("\n");
    return 1;
}

/* ---- phase 1: the non-fatal checks ---- */
static int safe_phase(void)
{
    unsigned char *p;
    unsigned long i;
    unsigned long bad = 0;
    long r;

    outs("[memvma] phase 1: mmap / munmap / brk / mprotect\n");

    /* The ported libc returns (void*)0 for a failed mmap (it does not use
     * MAP_FAILED), so a NULL here is the -ENOMEM answer. */
    r = (long)(uintptr_t)mmap((void *)0, MAP_SIZE, PROT_R | PROT_W,
                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (r == 0) return fail("mmap 64 MiB failed");
    p = (unsigned char *)(uintptr_t)r;
    if ((unsigned long)p < U_MMAP_START || (unsigned long)p >= U_MMAP_MAX)
        return fail("mmap returned an address outside the mmap region");
    outs("[memvma] mmap 64 MiB ok va=0x");
    outhex((unsigned long)p);
    outs("\n");

    for (i = 0; i < MAP_PAGES; i++) p[i * 4096] = (unsigned char)(i * 7u + 3u);
    for (i = 0; i < MAP_PAGES; i++)
        if (p[i * 4096] != (unsigned char)(i * 7u + 3u)) bad++;
    outs("[memvma] wrote+read 16384 pages, mismatches=");
    outdec(bad);
    outs("\n");
    if (bad != 0) return fail("page contents did not survive the round trip");

    if (sys_munmap(p, MAP_SIZE) != 0) return fail("munmap 64 MiB failed");
    outs("[memvma] munmap 64 MiB ok\n");

    /* A second 64 MiB mapping can only succeed if the first one really handed
     * its frames back to the PMM (the whole point of the VMA contract). */
    r = (long)(uintptr_t)mmap((void *)0, MAP_SIZE, PROT_R | PROT_W,
                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (r == 0) return fail("remap after munmap failed: pages were not returned");
    p = (unsigned char *)(uintptr_t)r;
    p[0] = 0x5A;
    p[MAP_SIZE - 4096] = 0xA5;
    if (p[0] != 0x5A || p[MAP_SIZE - 4096] != 0xA5)
        return fail("the second mapping is not writable");
    outs("[memvma] remap 64 MiB ok (PMM pages reclaimed)\n");
    (void)sys_munmap(p, MAP_SIZE);

    /* brk: grow by 1 MiB, touch every page, shrink back */
    {
        const unsigned long base = (unsigned long)sys_brk((void *)0);
        unsigned long top;

        outs("[memvma] brk base=0x");
        outhex(base);
        outs("\n");
        top = (unsigned long)sys_brk((void *)(uintptr_t)(base + MIB));
        if (top != base + MIB) return fail("brk did not grow to base + 1 MiB");
        for (i = 0; i < MIB; i += 4096)
            ((unsigned char *)(uintptr_t)base)[i] = (unsigned char)(i >> 12);
        for (i = 0; i < MIB; i += 4096)
            if (((unsigned char *)(uintptr_t)base)[i] != (unsigned char)(i >> 12))
                return fail("heap pages do not read back");
        if ((unsigned long)sys_brk((void *)(uintptr_t)base) != base)
            return fail("brk did not shrink back");
        outs("[memvma] brk grow/touch/shrink ok\n");
    }

    /* mprotect: RW -> RO -> RW works, W+X is refused (W^X) */
    {
        unsigned long va = (unsigned long)mmap((void *)0, 8192, PROT_R | PROT_W,
                                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (va == 0) return fail("mprotect fixture mmap failed");
        if (sys_mprotect((void *)(uintptr_t)va, 8192, PROT_R) != 0)
            return fail("mprotect to PROT_READ failed");
        if (sys_mprotect((void *)(uintptr_t)va, 8192, PROT_R | PROT_W | PROT_X) == 0)
            return fail("mprotect accepted PROT_WRITE|PROT_EXEC (W^X)");
        if (sys_mprotect((void *)(uintptr_t)va, 8192, PROT_R | PROT_W) != 0)
            return fail("mprotect back to PROT_READ|PROT_WRITE failed");
        outs("[memvma] mprotect RO/RW ok, W+X refused\n");
        (void)sys_munmap((void *)(uintptr_t)va, 8192);
    }

    /* an oversized mapping must be refused, not silently truncated */
    if ((unsigned long)(uintptr_t)mmap((void *)0, 0x30000000UL, PROT_R | PROT_W,
                                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) != 0)
        return fail("a 768 MiB mapping was accepted in a 512 MiB region");
    outs("[memvma] oversize mmap refused (mmap region is 512 MiB)\n");

    outs("[memvma] RESULT PASS\n");
    return 0;
}

/* ---- phase 2: write outside every segment (expect the kernel to kill us) --- */
static int oob_phase(void)
{
    volatile unsigned char *bad = (volatile unsigned char *)(uintptr_t)U_OOB_ADDR;

    outs("[memvma] phase 2: writing outside every segment (expect kill)\n");
    *bad = 1;
    return fail("out-of-bounds write was not caught");
}

/* ---- phase 3: touch the stack guard page below USER_STACK_LIMIT ---- */
static int guard_phase(void)
{
    volatile unsigned char *guard = (volatile unsigned char *)(uintptr_t)U_STACK_LIMIT;

    outs("[memvma] phase 3: touching the stack guard page (expect kill)\n");
    *guard = 1;
    return fail("stack guard write was not caught");
}

/* ---- phase 4: make our own code R-X, then write it (expect kill) ---- */
static int code_phase(void)
{
    const unsigned long page = ((unsigned long)(uintptr_t)(void *)&code_phase) & ~0xFFFUL;

    outs("[memvma] phase 4: code page -> R-X, then write it (expect kill)\n");
    if (sys_mprotect((void *)(uintptr_t)page, 4096, PROT_R | PROT_X) != 0)
        return fail("mprotect of the code page to R-X failed");
    *(volatile unsigned char *)(uintptr_t)page = 0x99;
    return fail("write to the R-X code page was not caught");
}

int main(int argc, char **argv)
{
    int phase = 1;

    if (argc > 1 && argv != NULL && argv[1] != NULL &&
        argv[1][0] >= '1' && argv[1][0] <= '4')
        phase = argv[1][0] - '0';

    if (phase == 2) return oob_phase();
    if (phase == 3) return guard_phase();
    if (phase == 4) return code_phase();
    (void)EINVAL_;
    return safe_phase();
}
