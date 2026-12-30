/* SutureOS: ring-3 bring-up. See ring3.h for the design notes. */
#include "ring3.h"

#include <stitch/console.h>
#include <stitch/string.h>
#include <stitch/user_context.h>
#include "el0_validate.h"
#include "syscall.h"      /* SYS_CLOCK_GETTIME for the tick probe */
#include "userspace.h"    /* per-process address space */
#include "loader.h"       /* elf_read_image(): disk ELF (W5) */
#include "process.h"      /* fork/wait4 processes of the current session */
#include "el0_switch.h"   /* el0_kernel_state_t + entry/exit primitives */
#include <stitch/user_context.h>
#include "mmu.h"

/* The embedded user program: scripts/build.py assembles user/init.S into
 * build/init.bin and objcopy's it into an object whose bytes are these symbols
 * (same mechanism as the AP trampoline). */
extern const uint8_t _binary_init_bin_start[];
extern const uint8_t _binary_init_bin_end[];
extern const uint8_t _binary_init_bin_size[];

#define USER_CS 0x2B
#define USER_SS 0x23
#define RFLAGS_USER 0x202u /* IF=1 at CPL=3: hardware interrupts are delivered to ring 3 */

/* Per-CPU block the syscall entry expects at %gs:
 *   gs:0 = user rsp (saved on entry)
 *   gs:8 = kernel rsp for this task (loaded on entry) */
struct ring3_gs {
    uint64_t user_rsp;
    uint64_t kernel_rsp;
};
static struct ring3_gs g_ring3_gs;

/* Kernel stack used for syscalls made by the ring-3 program. It must NOT be the
 * launcher's stack: the syscall entry pushes a 176-byte frame there, which used
 * to overwrite the return address saved by el0_enter_user_saved(), so exit(60)
 * "returned" into garbage (observed: kernel #UD at rip=0x3). */
#define RING3_KSTACK_BYTES (16u * 1024u)
static uint8_t g_ring3_kstack[RING3_KSTACK_BYTES] __attribute__((aligned(16)));

static uint64_t g_user_base;          /* PMM-allocated user region (identity) */
static uint64_t g_saved_kernel_rsp;    /* where el0_resume_kernel() returns to */
static volatile int g_ring3_active;
static volatile int g_ring3_exit_code = -1;
static volatile int g_ring3_ran;
static int g_ring3_ready;                 /* SSE/GS/kstack set up */
static el0_kernel_state_t g_kstate;       /* where el0_resume_kernel() returns to */

/* ---- privileged helpers ---- */

static void sse_enable(void)
{
    uint64_t cr0;
    uint64_t cr4;

    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    cr0 &= ~(1ULL << 2);                /* clear EM: no FPU emulation */
    cr0 &= ~(1ULL << 3);                /* clear TS: no lazy FPU switch */
    __asm__ volatile("mov %0, %%cr0" : : "r"(cr0));

    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    cr4 |= (1ULL << 9);                 /* OSFXSR: SSE state is saved/restored */
    cr4 |= (1ULL << 10);                /* OSXMMEXCPT: unmasked SIMD exceptions */
    __asm__ volatile("mov %0, %%cr4" : : "r"(cr4));

    /* IA32_EFER.NXE: without it the PTE bit 63 that mmu_map_user_pages() uses to
     * make the user stack non-executable is a *reserved* bit, so every stack access
     * took a reserved-bit #PF (and the machine looked dead). */
    {
        uint32_t lo, hi;
        __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0xC0000080));
        lo |= (1u << 11);               /* NXE */
        __asm__ volatile("wrmsr" :: "c"(0xC0000080), "a"(lo), "d"(hi));
    }
}

static void wrmsr(uint32_t msr, uint64_t value)
{
    __asm__ volatile("wrmsr" : : "c"(msr), "a"((uint32_t)value),
                     "d"((uint32_t)(value >> 32)));
}

static uint64_t rdmsr(uint32_t msr)
{
    uint32_t lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}

int ring3_active(void) { return g_ring3_active; }

/* The process layer (kernel/syscall/process.c) owns the switchable part of this
 * state: every process syscall must start on its own kernel stack, so %gs:8 is
 * re-pointed on every context switch. */
uint64_t ring3_gs_block(void) { return (uint64_t)(uintptr_t)&g_ring3_gs; }
void ring3_set_kernel_rsp(uint64_t rsp) { g_ring3_gs.kernel_rsp = rsp; }

static int g_trace_budget = 0;   /* set to 8 to trace the first ring-3 syscalls */

/* Localises a hang: shows the syscall number and the first two arguments. */
void ring3_trace_syscall(uint64_t nr, uint64_t a1, uint64_t a2)
{
    if (g_trace_budget <= 0) return;
    g_trace_budget--;
    console_printf("[ring3] syscall nr=%llu a1=0x%llx a2=0x%llx\n", nr, a1, a2);
}
int ring3_last_exit(void) { return g_ring3_exit_code; }
int ring3_ran_ever(void) { return g_ring3_ran; }

/* Leave the ring-3 session: restore the launcher's GS MSRs and address space and
 * longjmp out of el0_enter_user_saved() with `code`. */
void ring3_resume_kernel_root(uint64_t code)
{
    g_ring3_exit_code = (int)code;
    g_ring3_active = 0;
    /* Restore the GS MSRs: a syscall-initiated exit skips the matching swapgs. */
    wrmsr(0xC0000101, g_kstate.gs_base);
    wrmsr(0xC0000102, g_kstate.gs_kernel_base);
    el0_validate_init();
    {
        extern void el0_resume_kernel(el0_kernel_state_t *state, uint64_t value);
        el0_resume_kernel(&g_kstate, code);            /* does not return */
    }
    for (;;) {
        __asm__ volatile("cli; hlt");
    }
}

/* Called from sys_exit()/exit_group()/SIG_DFL while a user program is running.
 *
 * The root process of a session is the one the kernel entered, so its exit goes
 * back to the kernel launcher. A *child* has no kernel caller to return to: it
 * becomes a zombie, wakes its parent and schedules away (process.c), so the
 * syscall frame it is standing on is simply abandoned. */
void ring3_exit_user(uint64_t code)
{
    extern int  proc_current_pid(void);
    extern int  proc_current_is_root(void);
    extern void proc_exit_current(int, int) __attribute__((noreturn));

    if (proc_current_pid() >= 0 && !proc_current_is_root())
        proc_exit_current((int)code, 0);      /* does not return */

    ring3_resume_kernel_root(code);           /* does not return */
}

int ring3_run_init(void)
{
    user_context_t ctx;
    const uint64_t blob_len = (uint64_t)(uintptr_t)_binary_init_bin_size;
    uint64_t base;

    if (g_ring3_ran) {
        g_ring3_exit_code = -1;
        return g_ring3_exit_code;
    }
    g_ring3_ran = 1;

    if (blob_len == 0 || blob_len > RING3_USER_BYTES) {
        console_printf("[ring3] user blob unusable (len=%llu)\n", blob_len);
        return -1;
    }

    /* Own the physical pages so PMM cannot hand them to the kernel later. */
    {
        extern uintptr_t moe_pmm_alloc(uint32_t n);
        base = (uint64_t)moe_pmm_alloc(RING3_USER_PAGES);
    }
    if (base == 0) {
        console_puts("[ring3] no memory for the user image\n");
        return -1;
    }
    g_user_base = base;

    /* Image pages: user readable/writable/executable. Stack page: no-execute. */
    if (mmu_map_user_identity(base, RING3_USER_BYTES - 4096, 1, 1) != 0 ||
        mmu_map_user_identity(base + RING3_USER_BYTES - 4096, 4096, 1, 0) != 0) {
        console_puts("[ring3] could not mark the user pages user-accessible\n");
        return -1;
    }
    memcpy((void *)(uintptr_t)base, _binary_init_bin_start, (size_t)blob_len);

    sse_enable();

    /* The syscall entry swaps GS with IA32_KERNEL_GS_BASE, so the per-CPU block
     * must be there before we drop to CPL=3. */
    wrmsr(0xC0000102, (uint64_t)(uintptr_t)&g_ring3_gs);   /* IA32_KERNEL_GS_BASE */
    g_ring3_gs.user_rsp = 0;
    g_ring3_gs.kernel_rsp = 0;   /* filled by syscall_entry from kstack top */

    /* The stack for a syscall must be a kernel stack: reuse this thread's by
     * taking the current rsp at entry time. el0_enter_user_saved records it. */
    memset(&ctx, 0, sizeof(ctx));
    ctx.rip = base;
    ctx.rsp = base + RING3_USER_BYTES - 64;      /* 16-byte aligned-ish */
    ctx.rflags = RFLAGS_USER;
    ctx.cs = USER_CS;
    ctx.ss = USER_SS;

    /* Reject syscall pointer arguments outside the granted user range. */
    el0_validate_init();
    (void)el0_grant_range(base, RING3_USER_BYTES);
    el0_set_active(1);

    /* Kernel stack top for the syscall entry: a dedicated 16 KiB stack, not the
     * launcher's frame (see g_ring3_kstack). */
    g_ring3_gs.kernel_rsp = (uint64_t)(uintptr_t)&g_ring3_kstack[RING3_KSTACK_BYTES] - 64;

    console_printf("[ring3] entering CPL=3: entry=%p stack=%p blob=%llu bytes\n",
                   (void *)(uintptr_t)ctx.rip, (void *)(uintptr_t)ctx.rsp, blob_len);

    g_ring3_active = 1;
    g_ring3_exit_code = -1;
    g_kstate.gs_base = rdmsr(0xC0000101);
    g_kstate.gs_kernel_base = rdmsr(0xC0000102);
    {
        extern void el0_enter_user_saved(uint64_t pml4, uint64_t entry,
                                         uint64_t stack_top, el0_kernel_state_t *state);
        el0_enter_user_saved(0 /* keep the kernel map */, ctx.rip, ctx.rsp, &g_kstate);
    }
    g_ring3_active = 0;

    /* Only meaningful when the user program ever got to CPL=3 and came back. */
    console_printf("[ring3] the user program returned (exit=%d)\n",
                   (int64_t)g_ring3_exit_code);
    __asm__ volatile("sti");            /* interrupts were off while at CPL=3 */
    (void)rdmsr(0xC0000102);
    return g_ring3_exit_code;
}

/* ---------------- general blob / disk-ELF runner -------------------------- */

static uint64_t user_build_argv(userspace_t *us, char *line);
static void copy_argline(char *dst, size_t cap, const char *src);

extern uint64_t moe_pmm_free_count(void);
extern void *vfs_read_file(const char *path, size_t *len);
extern void *lemis_heap_alloc(size_t n);
extern void lemis_heap_free(void *p);

/* Disk-ELF (W5): a statically linked image starts with a 256 KiB stack, the
 * same shape as a normal Linux process. */
#define RING3_ELF_STACK_BYTES (256ull * 1024ull)
/* Placeholder image for proc_root_create(): the process table entry needs an
 * address space, and user_run_disk_elf() immediately replaces its contents with
 * the ELF segments (nop; jmp $). */
#define BIGELF_DUMMY_BLOB "\x90\xeb\xfe"

/* Prefault the stack top, build the argv frame and drop to CPL=3 in `us`.
 * Returns the program's exit code. The session must already be open. */
static int user_enter_root(const char *name, userspace_t *us, const char *argline,
                           uint64_t stack_prefault)
{
    uint64_t rsp;

    if (stack_prefault < 4u * USER_PAGE) stack_prefault = 4u * USER_PAGE;
    if (userspace_prefault(us, USER_STACK_TOP - stack_prefault, stack_prefault) != 0) {
        console_printf("[user] '%s': could not back the initial stack\n",
                       (name != NULL) ? name : "?");
        return -1;
    }
    rsp = userspace_stack_top(us);
    if (argline != NULL && argline[0] != '\0') {
        char line[256];
        copy_argline(line, sizeof(line), argline);
        rsp = user_build_argv(us, line);
        if (rsp == 0) {
            console_printf("[user] '%s': argument line too long\n",
                           (name != NULL) ? name : "?");
            return -1;
        }
    }

    g_ring3_gs.kernel_rsp = proc_current_kstack_top() - 64;
    el0_validate_init();
    (void)el0_grant_range(USERSPACE_VA, USERSPACE_BYTES);
    el0_set_active(1);
    {
        extern void int80_init(void);
        int80_init();
    }
    console_printf("[user] running '%s': va=0x%llx stack=0x%llx pml4=0x%llx\n",
                   (name != NULL) ? name : "?", userspace_entry(us), rsp, us->pml4);

    g_ring3_active = 1;
    g_ring3_exit_code = -1;
    g_kstate.gs_base = rdmsr(0xC0000101);
    g_kstate.gs_kernel_base = rdmsr(0xC0000102);
    {
        extern void el0_enter_user_saved(uint64_t pml4, uint64_t entry,
                                         uint64_t stack_top, el0_kernel_state_t *state);
        el0_enter_user_saved(us->pml4, userspace_entry(us), rsp, &g_kstate);
    }
    g_ring3_active = 0;
    __asm__ volatile("sti");
    return g_ring3_exit_code;
}

/* Run one built-in flat blob as the root of a fresh process session. The
 * program may fork() children and wait4() for them; they are all destroyed when
 * the root exits. `argline` (optional) becomes the [argc][argv..] frame, which
 * is how the memvma phases are selected (run memvma2 -> "memvma 2"). */
static int user_run_blob_argv(const char *name, const uint8_t *blob, uint64_t len,
                              const char *argline)
{
    userspace_t *us;
    int code;
    const uint64_t pmm_before = moe_pmm_free_count();

    if (!g_ring3_ready) {
        sse_enable();
        g_ring3_ready = 1;
    }
    /* IA32_KERNEL_GS_BASE must be re-armed for EVERY run, not just the first one:
     * ring3_exit_user() restores the MSRs it found on entry (so the kernel's own
     * GS state is intact afterwards), which means the pointer is back to 0 when
     * the next program starts. With it at 0 the first `syscall` instruction's
     * swapgs is a no-op and `mov %gs:8,%rsp` loads the kernel stack pointer from
     * linear address 8 - the real-mode IVT - which is exactly the garbage stack
     * (0xf000ff53...) the signal self test hit. Every program that used only
     * int 0x80 never noticed. */
    wrmsr(0xC0000102, (uint64_t)(uintptr_t)&g_ring3_gs);

    if (len == 0 || len > (uint64_t)USERSPACE_CODE_PAGES * 4096u) {
        console_printf("[user] '%s': blob unusable (len=%llu, limit %u)\n",
                       (name != NULL) ? name : "?", len,
                       (int64_t)(USERSPACE_CODE_PAGES * 4096));
        return -1;
    }

    /* One session at a time: the processes of a session share the user VA window
     * and the single `syscall` gate state. */
    if (proc_session_begin() != 0) {
        console_printf("[user] '%s': a ring-3 session is already running\n",
                       (name != NULL) ? name : "?");
        return -1;
    }
    if (proc_root_create(name, blob, len) != 0) {
        console_printf("[user] '%s': cannot create an address space\n",
                       (name != NULL) ? name : "?");
        proc_session_end();
        return -1;
    }
    us = proc_root_us();
    if (us == NULL) {
        proc_session_end();
        return -1;
    }

    console_printf("[vma] pmm free before=%llu (program '%s')\n",
                   pmm_before, (name != NULL) ? name : "?");
    code = user_enter_root(name, us, argline, 4u * USER_PAGE);
    if (code >= 0)
        console_printf("[user] '%s' exited with %d\n",
                       (name != NULL) ? name : "?", (int64_t)code);
    /* The session is over: every child the program may have left behind is
     * destroyed here (nothing is running any more, so their kernel stacks can be
     * handed back to the PMM). */
    proc_session_end();
    console_printf("[vma] pmm free after=%llu delta=%lld\n",
                   moe_pmm_free_count(),
                   (long long)moe_pmm_free_count() - (long long)pmm_before);
    return code;
}

int user_run_blob(const char *name, const uint8_t *blob, uint64_t len)
{
    return user_run_blob_argv(name, blob, len, NULL);
}

/* W5: load a statically linked ELF64 executable from the VFS (the FAT32 system
 * volume) and run it in a fresh address space built by the VMA loader - the
 * image is *not* copied into the old 16-page window. Segments get their ELF
 * rights (R-X / RW+NX, BSS zeroed), the stack is 256 KiB and argv[0] is the
 * path. The shell command `runbig <path>` calls this (shell.c is Lead's file). */
int user_run_disk_elf(const char *path)
{
    userspace_t *us;
    uint8_t *file;
    size_t len = 0;
    elf_seg_t segs[ELF_SEG_MAX];
    int nseg = 0, code;
    uint64_t entry = 0, end = 0;
    const uint64_t pmm_before = moe_pmm_free_count();

    if (path == NULL || path[0] == '\0') return -1;
    if (!g_ring3_ready) {
        sse_enable();
        g_ring3_ready = 1;
    }
    wrmsr(0xC0000102, (uint64_t)(uintptr_t)&g_ring3_gs);

    file = (uint8_t *)vfs_read_file(path, &len);
    if (file == NULL || len < 64) {
        /* The kernel's FAT32 system volume is mounted at /mnt/fat, so a fixture
         * path like /system/bin/hello resolves through the mount point. Retry
         * once with the mount point prefixed (and say so), instead of making the
         * caller guess the mount layout. */
        if (path[0] == '/' && strncmp(path, "/mnt/", 5) != 0) {
            char alt[192];
            const size_t plen = strlen(path);
            if (plen + 9 < sizeof(alt)) {
                memcpy(alt, "/mnt/fat", 8);
                memcpy(alt + 8, path, plen + 1);
                console_printf("[bigelf] %s: retrying as %s\n", path, alt);
                file = (uint8_t *)vfs_read_file(alt, &len);
            }
        }
        if (file == NULL || len < 64) {
            if (file != NULL) lemis_heap_free(file);
            console_printf("[bigelf] %s: cannot read the file\n", path);
            return -1;
        }
    }
    if (elf_read_image(file, len, &entry, segs, &nseg, &end) != 0) {
        console_printf("[bigelf] %s: not a static ELF64 executable inside "
                       "0x%llx..0x%llx\n", path, USER_CODE_BASE, USER_DATA_MAX);
        lemis_heap_free(file);
        return -1;
    }
    console_printf("[bigelf] load entry=0x%llx segments=%d total=0x%llx\n",
                   entry, (int64_t)nseg, end);

    if (proc_session_begin() != 0) {
        console_printf("[bigelf] a ring-3 session is already running\n");
        lemis_heap_free(file);
        return -1;
    }
    if (proc_root_create("bigelf", (const uint8_t *)BIGELF_DUMMY_BLOB, 3) != 0) {
        console_printf("[bigelf] cannot create an address space\n");
        proc_session_end();
        lemis_heap_free(file);
        return -1;
    }
    us = proc_root_us();
    if (us == NULL) {
        proc_session_end();
        lemis_heap_free(file);
        return -1;
    }

    console_printf("[vma] pmm free before=%llu (program '%s')\n", pmm_before, path);
    /* Replace the placeholder image with the segments of the file. The image
     * pages are copies, so the file buffer is released before entering user
     * mode (it may be the most of a MiB). */
    userspace_reset(us);
    for (int i = 0; i < nseg; i++) {
        const uint32_t rwx = VMA_R |
                             (((segs[i].flags & ELF_PF_W) != 0) ? VMA_W : 0) |
                             (((segs[i].flags & ELF_PF_X) != 0) ? VMA_X : 0);
        /* v0.74: np is a PAGE COUNT, not the end page number.  The old
         * expression divided the aligned end VA by the page size, so for the
         * ring-3 shell it produced 0x41ee2 (4.3 million), always exceeded the
         * cap and left the whole segment RX. */
        const uint64_t seg_lo = segs[i].vaddr & ~0xFFFULL;
        const uint64_t seg_hi = (segs[i].vaddr + segs[i].memsz + 0xFFFULL) &
                                ~0xFFFULL;
        const uint64_t np = (seg_hi - seg_lo) / USER_PAGE;
        uint8_t *rights = NULL;
        int rc;
        /* v0.74: the ring-3 Rust shell has one ~7900-page LOAD segment (most
         * of it .bss), so the former 4096-page cap dropped the per-page rights
         * table and the whole segment became RX - the first data write then
         * died with a #PF ("kind=code-write").  The 64 MiB image window needs
         * at most 16384 pages; allow 65536. */
        if (np <= 65536u) rights = (uint8_t *)lemis_heap_alloc((size_t)np);
        if (rights != NULL &&
            elf_segment_rights(file, len, &segs[i], rights, np) < 0) rights = NULL;
        rc = userspace_elf_map(us, segs[i].vaddr, segs[i].filesz, segs[i].memsz,
                               rwx, rights, file + segs[i].offset);
        if (rights != NULL) lemis_heap_free(rights);
        if (rc != 0) {
            console_printf("[bigelf] %s: mapping segment %d failed\n", path,
                           (int64_t)i);
            proc_session_end();
            lemis_heap_free(file);
            return -1;
        }
        console_printf("[bigelf] seg %d vaddr=0x%llx filesz=0x%llx memsz=0x%llx "
                       "flags=%x\n", (int64_t)i, segs[i].vaddr, segs[i].filesz,
                       segs[i].memsz, (uint64_t)segs[i].flags);
    }
    userspace_set_entry(us, entry);
    lemis_heap_free(file);

    code = user_enter_root(path, us, path, RING3_ELF_STACK_BYTES);
    if (code >= 0)
        console_printf("[user] '%s' exited with %d\n", path, (int64_t)code);
    proc_session_end();
    console_printf("[vma] pmm free after=%llu delta=%lld\n",
                   moe_pmm_free_count(),
                   (long long)moe_pmm_free_count() - (long long)pmm_before);
    return code;
}

/* ---------------- built-in program registry ---------------- */

#ifndef SUTUREOS_CORE_PROFILE
extern const uint8_t _binary_hello_bin_start[];
extern const uint8_t _binary_hello_bin_end[];
extern const uint8_t _binary_hello_bin_size[];
extern const uint8_t _binary_probe_bin_start[];
extern const uint8_t _binary_probe_bin_end[];
extern const uint8_t _binary_probe_bin_size[];
extern const uint8_t _binary_shell_bin_start[];
extern const uint8_t _binary_shell_bin_end[];
extern const uint8_t _binary_shell_bin_size[];
/* ITEM 5 acceptance: the signal-semantics program (user/apps/sigtest.c). */
extern const uint8_t _binary_sigtest_bin_start[];
extern const uint8_t _binary_sigtest_bin_end[];
extern const uint8_t _binary_sigtest_bin_size[];
/* Multi-process acceptance: fork + COW + wait4 + getppid (user/apps/forktest.c). */
extern const uint8_t _binary_forktest_bin_start[];
extern const uint8_t _binary_forktest_bin_end[];
extern const uint8_t _binary_forktest_bin_size[];
/* B5 file tools (user/apps/r*.c): the ring-3 side of ls/cat/cp/mv/rm/mkdir/touch/df.
 * They are the same kind of built-in blob as the acceptance programs above: `run
 * <name>` starts one with no arguments (it then uses the current directory), and
 * the ring-3 shell execs them with an argument line ("rls /mnt/fat"). */
extern const uint8_t _binary_rls_bin_start[];
extern const uint8_t _binary_rls_bin_end[];
extern const uint8_t _binary_rls_bin_size[];
extern const uint8_t _binary_rcat_bin_start[];
extern const uint8_t _binary_rcat_bin_end[];
extern const uint8_t _binary_rcat_bin_size[];
extern const uint8_t _binary_rcp_bin_start[];
extern const uint8_t _binary_rcp_bin_end[];
extern const uint8_t _binary_rcp_bin_size[];
extern const uint8_t _binary_rmv_bin_start[];
extern const uint8_t _binary_rmv_bin_end[];
extern const uint8_t _binary_rmv_bin_size[];
extern const uint8_t _binary_rrm_bin_start[];
extern const uint8_t _binary_rrm_bin_end[];
extern const uint8_t _binary_rrm_bin_size[];
extern const uint8_t _binary_rmkdir_bin_start[];
extern const uint8_t _binary_rmkdir_bin_end[];
extern const uint8_t _binary_rmkdir_bin_size[];
extern const uint8_t _binary_rtouch_bin_start[];
extern const uint8_t _binary_rtouch_bin_end[];
extern const uint8_t _binary_rtouch_bin_size[];
extern const uint8_t _binary_rdf_bin_start[];
extern const uint8_t _binary_rdf_bin_end[];
extern const uint8_t _binary_rdf_bin_size[];
/* v0.56.0: ring-3 probe for the Wayland prerequisites (socketpair + memfd +
 * MAP_SHARED + SCM_RIGHTS), driven through the int 0x80 probe ABI. */
extern const uint8_t _binary_wlprobe_bin_start[];
extern const uint8_t _binary_wlprobe_bin_end[];
extern const uint8_t _binary_wlprobe_bin_size[];
/* v0.58.0: the first ring-3 Wayland client (user/apps/wlclient.c). It talks to
 * the minimal server through int 0x80 numbers 15/16 (named AF_UNIX endpoints)
 * and publishes one shared-memory surface, so `run wlclient` is the acceptance. */
extern const uint8_t _binary_wlclient_bin_start[];
extern const uint8_t _binary_wlclient_bin_end[];
extern const uint8_t _binary_wlclient_bin_size[];
/* Multi-client batch: the *second* ring-3 Wayland client (user/apps/wltwo.c).
 * It opens two connections, publishes two differently sized/scaled surfaces,
 * uses wl_region + wl_subcompositor, and collects live wl_keyboard/wl_pointer
 * events; `run wltwo` is the acceptance. */
/* W4 fixtures (temporary local hook, see build/w4_temp_ring3.py) */
extern const uint8_t _binary_musltest_bin_start[];
extern const uint8_t _binary_musltest_bin_end[];
extern const uint8_t _binary_musltest_bin_size[];
extern const uint8_t _binary_muslhello_bin_start[];
extern const uint8_t _binary_muslhello_bin_end[];
extern const uint8_t _binary_muslhello_bin_size[];

extern const uint8_t _binary_wltwo_bin_start[];
extern const uint8_t _binary_wltwo_bin_end[];
extern const uint8_t _binary_wltwo_bin_size[];
/* W1 (v0.73): the modern-address-space acceptance program (user/apps/memvma.c).
 * The memvma2/3/4 entries run the *same* blob with an argument line so the gate
 * can drive the three fatal phases (out-of-bounds / stack guard / code write)
 * without a second fixture; each phase ends with the process being killed. */
extern const uint8_t _binary_memvma_bin_start[];
extern const uint8_t _binary_memvma_bin_end[];
extern const uint8_t _binary_memvma_bin_size[];
/* M2 seed (Lead): user/apps/desktop.c - the ring-3 desktop frame. It needs the
 * W3 /dev/fb0 + /dev/input/event0 front doors and int 0x80 17..21; registering
 * the blob here is the only kernel-side work (`run desktop`). */
extern const uint8_t _binary_desktop_bin_start[];
extern const uint8_t _binary_desktop_bin_end[];
extern const uint8_t _binary_desktop_bin_size[];
/* W3 fixtures: /dev/fb0 pixel probe and /dev/input/event0 event probe. */
extern const uint8_t _binary_fbtest_bin_start[];
extern const uint8_t _binary_fbtest_bin_size[];
extern const uint8_t _binary_evtest_bin_start[];
extern const uint8_t _binary_evtest_bin_size[];
extern const uint8_t _binary_preempt_bin_start[];
extern const uint8_t _binary_preempt_bin_end[];
extern const uint8_t _binary_preempt_bin_size[];
extern const uint8_t _binary_blk_bin_start[];
extern const uint8_t _binary_blk_bin_end[];
extern const uint8_t _binary_blk_bin_size[];
#endif /* !SUTUREOS_CORE_PROFILE */

typedef struct {
    const char *name;
    const uint8_t *start;
    const uint8_t *size_ptr;
} user_program_t;

#ifndef SUTUREOS_CORE_PROFILE
static const user_program_t g_programs[] = {
    { "hello", _binary_hello_bin_start, _binary_hello_bin_size },
    { "probe", _binary_probe_bin_start, _binary_probe_bin_size },
    { "shell", _binary_shell_bin_start, _binary_shell_bin_size },
    /* Signal semantics acceptance (ITEM 5). Deliberately NOT auto-run at boot:
     * `run sigtest` from the shell is the acceptance path, so the frozen boot
     * log gains nothing. */
    { "sigtest", _binary_sigtest_bin_start, _binary_sigtest_bin_size },
    /* Multi-process acceptance: `run forktest`. Also not auto-run - the boot log
     * must stay byte-for-byte the same shape. */
    { "forktest", _binary_forktest_bin_start, _binary_forktest_bin_size },
    /* B5 file tools. Not auto-run either: the boot log stays unchanged. */
    { "rls", _binary_rls_bin_start, _binary_rls_bin_size },
    { "rcat", _binary_rcat_bin_start, _binary_rcat_bin_size },
    { "rcp", _binary_rcp_bin_start, _binary_rcp_bin_size },
    { "rmv", _binary_rmv_bin_start, _binary_rmv_bin_size },
    { "rrm", _binary_rrm_bin_start, _binary_rrm_bin_size },
    { "rmkdir", _binary_rmkdir_bin_start, _binary_rmkdir_bin_size },
    { "rtouch", _binary_rtouch_bin_start, _binary_rtouch_bin_size },
    { "rdf", _binary_rdf_bin_start, _binary_rdf_bin_size },
    { "wlprobe", _binary_wlprobe_bin_start, _binary_wlprobe_bin_size },
    { "wlclient", _binary_wlclient_bin_start, _binary_wlclient_bin_size },
    { "wltwo", _binary_wltwo_bin_start, _binary_wltwo_bin_size },
    /* W1 address-space acceptance (memvma phase 1 + three fatal variants). */
    { "memvma", _binary_memvma_bin_start, _binary_memvma_bin_size },
    { "memvma2", _binary_memvma_bin_start, _binary_memvma_bin_size },
    { "memvma3", _binary_memvma_bin_start, _binary_memvma_bin_size },
    { "memvma4", _binary_memvma_bin_start, _binary_memvma_bin_size },
    /* M2 seed: ring-3 desktop frame (Lead's user/apps/desktop.c). */
    { "desktop", _binary_desktop_bin_start, _binary_desktop_bin_size },
    { "fbtest", _binary_fbtest_bin_start, _binary_fbtest_bin_size },
    { "evtest", _binary_evtest_bin_start, _binary_evtest_bin_size },
    { "musltest", _binary_musltest_bin_start, _binary_musltest_bin_size },
    { "muslhello", _binary_muslhello_bin_start, _binary_muslhello_bin_size },
    /* W2 scheduling acceptance (task-13): `run preempt` (two self-spinning
     * children, heartbeat interleaving = timer preemption) and `run blk`
     * (blocking read/poll + the socketpair distinct-fd regression). */
    { "preempt", _binary_preempt_bin_start, _binary_preempt_bin_size },
    { "blk", _binary_blk_bin_start, _binary_blk_bin_size },
};
#else
/* Core profile: the only embedded ring-3 blob is user/init.S (selftest).
 * Distributions ship their own ELF programs on disk, not in this table. */
static const user_program_t g_programs[] = {
    { "", 0, 0 },
};
#endif

/* Argument line for the variant entries (NULL = no argv frame). */
static const char *program_argline(const char *name)
{
    if (strcmp(name, "memvma2") == 0) return "memvma 2";
    if (strcmp(name, "memvma3") == 0) return "memvma 3";
    if (strcmp(name, "memvma4") == 0) return "memvma 4";
    return NULL;
}

/* ---- execve support ----
 * Called from syscall_dispatch_c() for SYS_EXECVE: rebuilds the *current* address
 * space with the requested built-in program and rewrites the syscall return frame
 * so iretq lands at the new entry point. Returns 0 or a negative errno. */

/* ---------------- argument passing ----------------
 * SutureOS' ring-3 exec form takes ONE string: the program name, optionally
 * followed by a space-separated argument list ("rls /mnt/fat"). The kernel builds
 * the [argc][argv..][NULL][envp NULL] start frame inside the new address space
 * itself, which is exactly the frame user/lib/crt0.S already reads when [rsp]
 * looks like an argc (1..16). Without arguments the old blob convention
 * ([rsp] == 0 -> argc = 1, argv[0] = "user64") is kept byte for byte.
 *
 * Why the kernel does this and not the libc: execve replaces the image, so the
 * argument bytes have to be copied out of the window before userspace_load()
 * zeroes it, and the pointers have to be rewritten to their new addresses.
 */
#define RING3_ARG_MAX     8
#define RING3_ARGLINE_MAX 256
#define RING3_FRAME_BYTES 1024
#define RING3_FRAME_STR   128        /* bytes reserved for argc/argv[8]/NULL/envp[0] */

/* Map a VA inside the user address space to the kernel's identity-mapped bytes.
 * Only one page is allowed: every caller writes a small frame into the stack,
 * never across a page boundary. The page is prefaulted here, so the kernel write
 * never takes a #PF (under the VMA scheme the stack is lazy until touched). */
static uint8_t *user_va_bytes(userspace_t *us, uint64_t va, uint64_t len)
{
    uint64_t pa;

    if (us == NULL || len == 0 || len > USER_PAGE) return NULL;
    if ((va & 0xFFF) + len > USER_PAGE) return NULL;
    if (userspace_prefault(us, va & ~0xFFFULL, USER_PAGE) != 0) return NULL;
    pa = userspace_phys(us, va);
    if (pa == 0) return NULL;
    return (uint8_t *)(uintptr_t)pa;
}

/* Copy an exec line out of user memory (the window is zeroed by the load). */
static void copy_argline(char *dst, size_t cap, const char *src)
{
    size_t n = 0;

    if (cap == 0) return;
    if (src != NULL) {
        while (src[n] != '\0' && n + 1 < cap) {
            dst[n] = src[n];
            n++;
        }
    }
    dst[n] = '\0';
}

/* Split `line` in place on spaces/tabs. Returns the token count. */
static int split_argline(char *line, char **tok, int max)
{
    int n = 0;
    char *p = line;

    while (*p != '\0' && n < max) {
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\0') break;
        tok[n++] = p;
        while (*p != '\0' && *p != ' ' && *p != '\t') p++;
        if (*p != '\0') *p++ = '\0';
    }
    return n;
}

/* Build the initial process frame at the top of the user stack. Returns the stack
 * pointer to start with (16-byte aligned), or 0 when the line does not fit. */
static uint64_t user_build_argv(userspace_t *us, char *line)
{
    char *tok[RING3_ARG_MAX];
    uint64_t base_va = userspace_stack_top(us) - RING3_FRAME_BYTES;
    uint8_t *k;
    uint64_t argc, i;
    uint64_t str_off = RING3_FRAME_STR;

    if (us == NULL) return 0;
    base_va &= ~0xFULL;
    k = user_va_bytes(us, base_va, RING3_FRAME_BYTES);
    if (k == NULL) return 0;
    {
        const int n = split_argline(line, tok, RING3_ARG_MAX);
        if (n <= 0) return 0;
        argc = (uint64_t)n;
    }
    memset(k, 0, RING3_FRAME_BYTES);
    *(uint64_t *)(void *)(k + 0) = argc;
    for (i = 0; i < argc; i++) {
        const size_t n = strlen(tok[i]) + 1;
        if (str_off + n + 16 > RING3_FRAME_BYTES) return 0;    /* does not fit */
        memcpy(k + str_off, tok[i], n);
        *(uint64_t *)(void *)(k + 8 + 8 * i) = base_va + str_off;
        str_off += n;
    }
    /* argv[argc] = NULL, envp[0] = NULL (crt0 derives envp as argv + argc + 1). */
    *(uint64_t *)(void *)(k + 8 + 8 * argc) = 0;
    *(uint64_t *)(void *)(k + 8 + (8 * (argc + 1))) = 0;
    return base_va;
}

int user_exec_in_place(const char *path, void *ctx_void)
{
    user_context_t *ctx = (user_context_t *)ctx_void;
    userspace_t *us = proc_current_us();      /* the *calling* process's window */
    const uint8_t *blob = NULL;
    uint64_t len = 0;
    uint64_t rsp;
    char line[RING3_ARGLINE_MAX];
    char pname[RING3_ARGLINE_MAX];
    char *args = NULL;

    if (path == NULL || us == NULL || ctx == NULL) return -14;          /* EFAULT */
    /* The line lives in the user window that userspace_load() is about to zero. */
    copy_argline(line, sizeof(line), path);
    {
        char *p = line;
        while (*p == '/') p++;                     /* accept "/rls" as well */
        {
            size_t n = 0;
            while (p[n] != '\0' && p[n] != ' ' && p[n] != '\t') n++;
            if (n >= sizeof(pname)) n = sizeof(pname) - 1;
            memcpy(pname, p, n);
            pname[n] = '\0';
            if (p[n] == ' ' || p[n] == '\t') args = p + n + 1;
        }
        /* keep the full line (name + arguments) in `line` for user_build_argv */
        if ((const char *)p != line) {
            size_t n = strlen(p) + 1;
            memmove(line, p, n);
        }
    }

    for (uint64_t i = 0; i < sizeof(g_programs) / sizeof(g_programs[0]); i++) {
        if (strcmp(g_programs[i].name, pname) == 0) {
            blob = g_programs[i].start;
            len = (uint64_t)(uintptr_t)g_programs[i].size_ptr;
            break;
        }
    }
    if (blob == NULL) return -2;                                        /* ENOENT */

    if (userspace_load(us, blob, len) != 0) return -12;                 /* ENOMEM */
    mmu_flush_tlb();

    rsp = userspace_stack_top(us);
    if (args != NULL) {
        const uint64_t built = user_build_argv(us, line);
        if (built == 0) return -7;                                      /* E2BIG */
        rsp = built;
    }

    ctx->rip = userspace_entry(us);
    ctx->rsp = rsp;
    ctx->rax = 0;
    console_printf("[user] execve('/%s') -> new image, entry=0x%llx\n",
                   pname, (uint64_t)ctx->rip);
    return 0;
}

/* execve through the int 0x80 gate: rebuild the image and rewrite the interrupt
 * frame so iretq returns into the new program. Frame offsets are the ones the stub
 * really produces (see kernel/syscall/int80.c). */
int user_exec_from_frame(const char *path, void *frame_void)
{
    uint8_t *f = (uint8_t *)frame_void;
    userspace_t *us = proc_current_us();      /* the *calling* process's window */
    const uint8_t *blob = NULL;
    uint64_t len = 0;
    uint64_t rsp;
    char line[RING3_ARGLINE_MAX];
    char pname[RING3_ARGLINE_MAX];
    char *args = NULL;

    if (path == NULL || us == NULL || f == NULL) return -14;            /* EFAULT */
    copy_argline(line, sizeof(line), path);
    {
        char *p = line;
        while (*p == '/') p++;
        {
            size_t n = 0;
            while (p[n] != '\0' && p[n] != ' ' && p[n] != '\t') n++;
            if (n >= sizeof(pname)) n = sizeof(pname) - 1;
            memcpy(pname, p, n);
            pname[n] = '\0';
            if (p[n] == ' ' || p[n] == '\t') args = p + n + 1;
        }
        if ((const char *)p != line) {
            size_t n = strlen(p) + 1;
            memmove(line, p, n);
        }
    }

    for (uint64_t i = 0; i < sizeof(g_programs) / sizeof(g_programs[0]); i++) {
        if (strcmp(g_programs[i].name, pname) == 0) {
            blob = g_programs[i].start;
            len = (uint64_t)(uintptr_t)g_programs[i].size_ptr;
            break;
        }
    }
    if (blob == NULL) return -2;                                        /* ENOENT */
    if (userspace_load(us, blob, len) != 0) return -12;                 /* ENOMEM */
    mmu_flush_tlb();

    rsp = userspace_stack_top(us);
    if (args != NULL) {
        const uint64_t built = user_build_argv(us, line);
        if (built == 0) return -7;                                      /* E2BIG */
        rsp = built;
    }

    *(uint64_t *)(void *)(f + 0x88) = userspace_entry(us);              /* rip */
    *(uint64_t *)(void *)(f + 0xA0) = rsp;                              /* rsp */
    *(uint64_t *)(void *)(f + 0x70) = 0;                                /* rax = 0 */
    console_printf("[user] execve('/%s') ok, entry=0x%llx\n",
                   pname, userspace_entry(us));
    return 0;
}

/* Console input for ring 3 (`int 0x80` read on fd 0). Returns the number of bytes
 * placed in buf, 0 on an empty poll, or a negative errno. */
extern int console_getc(void);

extern void console_putc(char c);

int user_console_read(char *buf, unsigned len)
{
    unsigned got = 0;
    if (buf == NULL || len == 0) return -22;
    while (got < len) {
        int c = console_getc();
        if (c < 0) {
            if (got == 0) return -11;               /* EAGAIN */
            break;
        }
        if (c == '\r') c = '\n';
        /* echo: the user program cannot paint the console itself, the kernel does
         * it here so the ring-3 shell behaves like a real terminal */
        if (c == 8 || c == 127) {                   /* backspace */
            if (got > 0) {
                got--;
                console_puts("\b \b");
            }
            continue;
        }
        buf[got++] = (char)c;
        console_putc((char)c);
        if (c == '\n') break;
    }
    return (int)got;
}

int user_run_builtin(const char *name)
{
    if (name == NULL) return -1;

    for (uint64_t i = 0; i < sizeof(g_programs) / sizeof(g_programs[0]); i++) {
        if (strcmp(g_programs[i].name, name) == 0) {
            const uint64_t len = (uint64_t)(uintptr_t)g_programs[i].size_ptr;
            return user_run_blob_argv(g_programs[i].name, g_programs[i].start, len,
                                      program_argline(name));
        }
    }
    return -1;
}

const char *user_builtin_list(void)
{
    return "hello probe shell sigtest forktest "
           "rls rcat rcp rmv rrm rmkdir rtouch rdf "
           "wlprobe wlclient wltwo memvma memvma2 memvma3 memvma4 desktop "
           "fbtest evtest preempt blk";
}

/* ---------------- acceptance ---------------- */

static uint32_t g_checks;
static uint32_t g_failed;

static void st_report(const char *what, int ok)
{
    g_checks++;
    if (!ok) g_failed++;
    console_printf("ring3 selftest: %s ... %s\n", what, ok ? "PASS" : "FAIL");
}

int ring3_selftest(void)
{
    g_checks = 0;
    g_failed = 0;

    st_report("a user blob is embedded in the kernel",
              (uint64_t)(uintptr_t)_binary_init_bin_size > 0);
    st_report("user pages were mapped user-accessible",
              g_user_base != 0 && g_user_base == (g_user_base & ~0xFFFULL));
    {
        uint64_t cr4;
        __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
        st_report("SSE enabled (CR4.OSFXSR|OSXMMEXCPT)",
                  (cr4 & ((1ULL << 9) | (1ULL << 10))) == ((1ULL << 9) | (1ULL << 10)));
    }
    {
        uint64_t cr0;
        __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
        st_report("FPU emulation/task-switch flags clear (CR0.EM|TS)",
                  (cr0 & ((1ULL << 2) | (1ULL << 3))) == 0);
    }
    {
        /* The syscall entry does swapgs on the way in and out, so after a round
         * trip the block lives in the other MSR. Either one proving reachable is
         * the invariant that matters: swapgs must land on &g_ring3_gs. */
        const uint64_t gs_base = rdmsr(0xC0000100 + 1);   /* IA32_GS_BASE */
        const uint64_t kgs_base = rdmsr(0xC0000100 + 2);  /* IA32_KERNEL_GS_BASE */
        st_report("the syscall per-CPU block is reachable via swapgs",
                  gs_base == (uint64_t)(uintptr_t)&g_ring3_gs ||
                  kgs_base == (uint64_t)(uintptr_t)&g_ring3_gs);
    }
    st_report("the user program ran to exit()", g_ring3_ran && g_ring3_exit_code >= 0);
    st_report("exit code 42 propagated from ring 3", g_ring3_exit_code == 42);

    /* Page-permission proof: walk the tables the CPU uses. */
    {
        uint64_t *pml4 = (uint64_t *)(uintptr_t)(read_cr3() & ~0xFFFULL);
        const uint64_t v = g_user_base;
        uint64_t *pdpt;
        uint64_t *pd;
        uint64_t *pt;
        uint64_t pte_code;
        uint64_t pte_kernel;

        pdpt = (uint64_t *)(uintptr_t)(pml4[(v >> 39) & 0x1FF] & ~0xFFFULL);
        pd   = (uint64_t *)(uintptr_t)(pdpt[(v >> 30) & 0x1FF] & ~0xFFFULL);
        pt   = (uint64_t *)(uintptr_t)(pd[(v >> 21) & 0x1FF] & ~0xFFFULL);
        pte_code = pt[(v >> 12) & 0x1FF];
        {
            const uint64_t kv = 0x100000;              /* kernel text */
            uint64_t *kpdpt = (uint64_t *)(uintptr_t)(pml4[(kv >> 39) & 0x1FF] & ~0xFFFULL);
            uint64_t *kpd   = (uint64_t *)(uintptr_t)(kpdpt[(kv >> 30) & 0x1FF] & ~0xFFFULL);
            uint64_t *kpd_e = &kpd[(kv >> 21) & 0x1FF];
            if ((*kpd_e & PTE_PS) != 0) {
                pte_kernel = *kpd_e;                    /* 2 MiB page: U bit is what matters */
            } else {
                uint64_t *kpt = (uint64_t *)(uintptr_t)(*kpd_e & ~0xFFFULL);
                pte_kernel = kpt[(kv >> 12) & 0x1FF];
            }
        }
        st_report("user code PTE has U/S=1 and P=1",
                  (pte_code & (PTE_P | PTE_U)) == (PTE_P | PTE_U));
        st_report("kernel text is NOT user accessible (U/S=0)",
                  (pte_kernel & PTE_U) == 0);
    }

    console_printf("ring3 selftest: RESULT %s (%u/%u)\n",
                   (g_failed == 0) ? "PASS" : "FAIL",
                   g_checks - g_failed, g_checks);
    return (g_failed == 0) ? 0 : 1;
}
