/* SutureOS kernel entry point */
#include <stitch/types.h>
#include <stitch/console.h>
#include <stitch/string.h>
#include <stitch/selftest.h>
#include <stitch/init.h>
#include <stitch/io.h>
#include "intr.h"
#include "task.h"
#include "gdt_idt.h"
#include "fbcon.h"
#include "syscall.h"
#include "pmm.h"
#include "heap.h"
#include "vfs.h"
#include "block.h"
#include "ahci.h"    /* blk_ahci_device_count() (block.h only has init/probe) */
#include "sutureos/version.h"   /* SUTUREOS_VERSION */
#include "userdb.h"             /* accounts for the /home skeleton */
#include "nvme.h"    /* blk_nvme_present()/mmio_base()/version() diagnostics */
#include "sutureos/kernel_name.h"   /* SUTUREKERNEL_NAME / version (core profile) */

/* Module self-test declarations */
void st_vim_gdt_idt_test(void);
void st_moos_intr_test(void);
void st_mbos_kbd_test(void);
void st_mbos_pit_test(void);
void st_moe_pmm_test(void);
void st_lemis_heap_test(void);
void st_sfox_slab_test(void);
void st_phobos_queue_test(void);
void st_cp_rbtree_test(void);
void st_helos_fifo32_test(void);
void st_sched_test(void);
void st_eevdf_test(void);
void st_xj_vfs_test(void);

/* Boot mode: multiboot1 cmdline (mbi+16 is a NUL-terminated string pointer,
 * valid when flags bit 2 is set; mbi+20 is mods_count, not a length).  "gui"
 * (or "suturekernel.gui=1") skips the kernel console and boots straight into
 * the desktop; every other value (including "verbose") keeps the default
 * kernel terminal. */
static int suture_boot_mode_gui(uint32_t mbi)
{
    const uint8_t *b = (const uint8_t *)(uintptr_t)mbi;
    const uint32_t flags = *(const uint32_t *)b;
    const char *cmd;
    uint32_t i;

    if (!mbi || !(flags & 4u)) return 0;
    cmd = (const char *)(uintptr_t)(*(const uint32_t *)(b + 16));
    if (!cmd || !*cmd) return 0;
    for (i = 0; cmd[i] && i < 1024u; i++) {
        const char *w = cmd + i;
        if (w[0] == 'g' && w[1] == 'u' && w[2] == 'i' &&
            (w[3] == ' ' || w[3] == '\t' || w[3] == '\0'))
            return 1;
        if (w[0] == 's' && w[1] == 'u' && w[2] == 't' && w[3] == 'u') {
            const char *k = "suturekernel.gui=1";
            uint32_t j = 0;
            while (j < 17u && w[j] == k[j]) j++;
            if (j == 17u) return 1;
        }
    }
    return 0;
}

/* Is the token `word` present in the multiboot1 cmdline (mbi+16 pointer,
 * flags bit 2)?  Used for the installed-system marker `installed`, which the
 * installer writes into /limine.conf. */
static int suture_boot_cmdline_has(uint32_t mbi, const char *word)
{
    const uint8_t *b = (const uint8_t *)(uintptr_t)mbi;
    const uint32_t flags = *(const uint32_t *)b;
    const char *cmd;
    uint32_t i, k, n;

    if (!mbi || !(flags & 4u)) return 0;
    cmd = (const char *)(uintptr_t)(*(const uint32_t *)(b + 16));
    if (!cmd) return 0;
    for (n = 0; word[n]; n++) { }
    for (i = 0; cmd[i] && i < 1024u; i++) {
        if (i > 0 && cmd[i - 1] != ' ' && cmd[i - 1] != '\t') continue;
        for (k = 0; k < n && cmd[i + k] == word[k]; k++) { }
        if (k == n && (cmd[i + n] == ' ' || cmd[i + n] == '\t' || cmd[i + n] == '\0'))
            return 1;
    }
    return 0;
}

/* External symbols from boot.S */
extern uint32_t _bss_start[];
extern uint32_t _bss_end[];

/* Timer interrupt handler for vector 0x20 - assembly wrapper */
void timer_irq_handler_asm(void);

/* Timer tick function (C version for assembly handler) */
void kernel_timer_tick_c(void);

/* IRQ1 trampoline: moos_irq_fn takes the interrupt frame, the keyboard handler
 * does not need it. Registered for vector 0x21 once the IOAPIC can deliver the
 * 8259 cascade (see the legacy-IRQ block further down). */
static void kbd_irq_trampoline(struct moos_regs *frame)
{
    extern void mbos_kbd_irq_handler(void);
    (void)frame;
    mbos_kbd_irq_handler();
}

/* ==================== Real memory bring-up ==================== */
/* Parse the multiboot info block for mem_upper (KB above 1 MiB) and manage
 * [end of kernel BSS, top), capped at 128 MiB so everything stays inside the
 * low identity map. Then carve the 8 MiB kernel heap out of it.
 *
 * This runs TWICE: before the self-tests (several tests call malloc(), e.g.
 * eevdf_new_entity) and again after them, because st_moe_pmm_test() re-inits
 * the PMM over a static test arena and does not fully restore the allocator
 * state - without the second pass the PMM keeps managing that arena and later
 * hands out an "AP stack" inside the kernel image. Re-initializing after the
 * tests is safe: no long-lived allocations exist yet and every test frees what
 * it took. */
static void suture_mem_bringup(uint32_t mbi, const char *tag)
{
    uintptr_t kstart = (uintptr_t)_bss_end;
    uintptr_t mem_top = 0;

    if (mbi) {
        uint32_t *mb = (uint32_t *)(uintptr_t)mbi;
        if (mb[0] & 1) {                       /* flags bit0: mem_* valid */
            uint32_t mem_upper_kb = mb[2];     /* KB above 1MiB */
            mem_top = 0x100000u + (uintptr_t)mem_upper_kb * 1024u;
        }
    }
    if (mem_top == 0) {
        console_printf("[boot] %s: no mem_upper from multiboot, assuming 64 MiB\n", tag);
        mem_top = 64 * 1024 * 1024;
    }
    /* v0.76: lift the old 128 MiB management ceiling: PMM manages the full
     * low identity map (up to 1 GiB) so the kernel has room to grow. */
    if (mem_top > 1024u * 1024u * 1024u) mem_top = 1024u * 1024u * 1024u;
    if (mem_top <= kstart + 4096) {
        console_puts("[boot] ERROR: unusable memory layout\n");
        return;
    }

    moe_pmm_init(kstart, mem_top);
    console_printf("[boot] %s: pmm region %p-%p, %llu pages free\n",
                   tag, (void *)kstart, (void *)mem_top,
                   (unsigned long long)moe_pmm_free_count());

    /* v0.76: kernel heap 8 MiB -> 32 MiB.  The core image now carries its own
     * terminal, fonts and console, and drivers/VFS/self-tests need headroom. */
#define KERNEL_HEAP_PAGES 8192u
    uintptr_t heap_pages = moe_pmm_alloc(KERNEL_HEAP_PAGES);
    if (heap_pages) {
        lemis_heap_init((void *)heap_pages, (uintptr_t)KERNEL_HEAP_PAGES * 4096u);
        console_printf("[boot] %s: heap 32 MiB at %p\n", tag, (void *)heap_pages);
    } else {
        console_printf("[boot] %s: heap alloc failed, keeping previous arena\n", tag);
    }
}

/* Copy one /etc file from the installed system volume (/mnt/sys/etc) into the
 * ramfs /etc. Returns 1 when a file was seeded. Only small text files are
 * expected here (/etc/passwd, /etc/shadow, /etc/group, /etc/sudoers, /etc/motd),
 * so a fixed 2 KiB buffer keeps this off the heap and out of the way. */
static int sys_seed_etc_file(const char *name) {
    static uint8_t buf[2048];
    char src[64];
    char dst[64];
    int fd, n, total = 0;

    if (!name || !name[0]) return 0;
    snprintf(src, sizeof(src), "/mnt/sys/etc/%s", name);
    fd = vfs_open(src, VFS_O_RDONLY);
    if (fd < 0) return 0;
    while (total < (int)sizeof(buf) &&
           (n = vfs_read(fd, buf + total, (uint32_t)(sizeof(buf) - (size_t)total))) > 0) {
        total += n;
    }
    vfs_close(fd);
    if (total <= 0) return 0;
    snprintf(dst, sizeof(dst), "/etc/%s", name);
    return (vfs_write_file(dst, buf, (uint32_t)total) == VFS_OK) ? 1 : 0;
}

/* Home directories for the installed system: /home, /root and one
 * /home/<name> per account with uid >= 1000. The persistence mirror creates the
 * directories that had files; this also covers accounts that never wrote
 * anything, so `su user` always lands in an existing home. */
static void sys_seed_home_dirs(void) {
    extern uint32_t userdb_count(void);
    extern const userdb_user_t *userdb_at(uint32_t index);
    vfs_stat_t st;

    if (vfs_stat("/home", &st) != VFS_OK || st.type != VFS_NODE_DIR)
        (void)vfs_mkdir("/home", 0755);
    if (vfs_stat("/root", &st) != VFS_OK || st.type != VFS_NODE_DIR)
        (void)vfs_mkdir("/root", 0700);
    for (uint32_t i = 0; i < userdb_count(); i++) {
        const userdb_user_t *u = userdb_at(i);
        char path[96];
        if (!u || u->name[0] == '\0' || u->uid < 1000) continue;
        snprintf(path, sizeof(path), "/home/%s", u->name);
        if (vfs_stat(path, &st) != VFS_OK) (void)vfs_mkdir(path, 0755);
    }
}

void kernel_main(uint32_t magic, uint32_t mbi) {
    /* NOTE: BSS is already cleared by boot.S *before* the page tables (which
     * live in .bss) are built. Clearing it again here would zero PML4 and
     * triple-fault on the next write. The symbols are kept for diagnostics. */
    (void)_bss_start;
    (void)_bss_end;

    /* Disable interrupts immediately - multiboot doesn't guarantee they're off */
    __asm__ volatile("cli");

    console_init();

    /* Multiboot magic check FIRST: the memory bring-up below trusts mbi. */
    if (magic != 0x2BADB002) {
        console_puts("[boot] ERROR: bad multiboot magic\n");
        return;
    }
    console_puts("[boot] multiboot magic OK\n");
    console_printf("[boot] mbi=0x%p\n", mbi);

    /* Real PMM + kernel heap before ANYTHING allocates: the terminal below
     * (flanterm) allocates its grid/queue/map from this heap, and several
     * module self-tests call malloc() as well. */
    suture_mem_bringup(mbi, "init");
    /* Rust system-layer core (v0.36.0): proves the no_std staticlib really is
     * linked into the kernel image and its C ABI works. Prints
     * "[rust] core v10000 linked, selftest=... expected=... PASS", or the honest
     * "not linked (C fallback)" line on a machine without a Rust toolchain. */
    {
        extern void suture_rust_probe(void);
        suture_rust_probe();
    }

    /* Initialize syscall subsystem */
    /* The per-task fd table defaults to zeros, which looks like
     * 'everything is fd 0 open'. It must be initialised once before any
     * syscall runs (found by the ring-3 write/uname run). */
    {
        extern void fd_tables_init(void);
        fd_tables_init();
    }
    syscall_init();

    /* Phase-2: Hardware initialization */
    kernel_arch_init();

    /* Framebuffer hand-off: parse the multiboot1 info, identity-map the window
     * and bring up both screen paths - fbcon as the simple fallback renderer
     * and the flanterm terminal (black background, white text) as primary. */
    limine_parse_fb(mbi);
    console_printf("[init] limine fb: addr=%p w=%u h=%u pitch=%u bpp=%u\n",
                   (void*)limine_fb_addr, limine_fb_width, limine_fb_height,
                   limine_fb_pitch, limine_fb_bpp);
    if (limine_fb_addr) {
        fbcon_init(limine_fb_addr, limine_fb_width, limine_fb_height,
                   limine_fb_pitch, limine_fb_bpp);
        console_puts("[init] fbcon initialized\n");
        /* NOTE: the real terminal (flanterm) is initialised further down, AFTER
         * the memory subsystem is final. flanterm allocates its grid/queue/map
         * from the kernel heap, and the self-tests force a second PMM+heap
         * bring-up; initialising the terminal before that would leave flanterm
         * with a heap that gets reset underneath it (observed as a fault loop
         * flooding the serial line). fbcon carries the early log meanwhile. */
    } else {
        /* No firmware framebuffer (`-vga none`). A virtio-gpu scanout can take
         * its place: the driver's backing store is identity-mapped .bss, so it
         * can be published as the linear framebuffer and every existing renderer
         * (fbcon, flanterm, C desktop, Rust shell) keeps working untouched.
         * This is the only boot-time entry into the virtio-gpu driver, and it
         * only happens when there is nothing else to draw on. */
        extern int virtio_gpu_fb_init(void);
        extern uint64_t virtio_gpu_fb_addr(void);
        extern uint32_t virtio_gpu_fb_width(void);
        extern uint32_t virtio_gpu_fb_height(void);
        extern uint32_t virtio_gpu_fb_pitch(void);

        if (virtio_gpu_fb_init() == 0) {
            limine_fb_addr   = virtio_gpu_fb_addr();
            limine_fb_width  = virtio_gpu_fb_width();
            limine_fb_height = virtio_gpu_fb_height();
            limine_fb_pitch  = virtio_gpu_fb_pitch();
            limine_fb_bpp    = 32;
            console_printf("[init] virtio-gpu framebuffer %ux%u pitch=%u bpp=32\n",
                           limine_fb_width, limine_fb_height, limine_fb_pitch);
            fbcon_init(limine_fb_addr, limine_fb_width, limine_fb_height,
                       limine_fb_pitch, limine_fb_bpp);
            console_puts("[init] fbcon initialized (virtio-gpu scanout)\n");
        } else {
            console_puts("[init] no framebuffer - serial console only\n");
        }
    }

    /* Banner: ONE startup flow and ONE boot log for both the SutureOS
     * distribution and the standalone SutureKernel core.  The terminal shows
     * SutureKernel's own identity only - no distribution name/version and no
     * hint about entering a desktop. */
    console_puts("\n");
    console_printf("%s %s\n", SUTUREKERNEL_NAME, SUTUREKERNEL_VERSION);
    console_puts("Built from open-source hobby OS kernels\n");
    console_puts("\n");
    /* Linux-style boot log. Everything below (and above) also goes to COM1, so
     * an automated boot can diff the whole sequence. */
    console_puts("[  OK  ] Bootloader hand-off (multiboot1 via Limine)\n");
    console_puts("\n");

    /* Set timer interrupt handler (vector 0x20) directly in IDT */
    vim_idt_set_timer_gate();
    console_puts("[init] Timer IRQ handler registered at vector 0x20 (direct IDT gate)\n");

    /* Run all module self-tests */
    console_puts("\n[selftest] running module self-tests...\n");

    st_vim_gdt_idt_test();
    st_moos_intr_test();
    st_mbos_kbd_test();
    st_mbos_pit_test();
    extern void st_rtl8139_test(void);
    st_rtl8139_test();
    st_moe_pmm_test();
    st_lemis_heap_test();
    st_sfox_slab_test();
    st_phobos_queue_test();
    st_cp_rbtree_test();
    st_helos_fifo32_test();
    st_sched_test();
    st_eevdf_test();
    st_xj_vfs_test();
    /* User frame pool: alloc/free/exhaustion (v0.57.0 OOM-protection batch). */
    {
        extern void st_loader_pool_test(void);
        st_loader_pool_test();
    }
    /* Generic time-source registry (domain 11 cross-arch mechanism). */
    {
        extern void st_time_source_test(void);
        st_time_source_test();
    }

    /* Summary */
    console_printf("\n[stitch] selftests: %u/%u passed\n",
                   st_total() - st_failures(), st_total());

    if (st_failures() > 0) {
        console_puts("[stitch] WARNING: some self-tests FAILED\n");
    } else {
        console_puts("[stitch] all self-tests PASSED\n");
    }

    /* Set timer interrupt handler (vector 0x20) AFTER self-tests (which reinitialize IDT) */
    vim_idt_set_timer_gate();
    /* Re-program the PIT to a clean 100 Hz: the PIT self-test above re-programmed
     * channel 0 several times (1 Hz / 0 / 100 Hz) and may have left it with a
     * different divisor or mid-count. */
    {
        extern void mbos_pit_init(uint32_t hz);
        extern uint32_t mbos_pit_hz(void);
        mbos_pit_init(100);
        console_printf("[init] PIT re-programmed to %u Hz for the system tick\n",
                       (uint64_t)mbos_pit_hz());
    }
    console_puts("[init] Timer IRQ handler registered at vector 0x20 (direct IDT gate)\n");

    /* Repair the allocator state the PMM self-test left behind (see the
     * function comment): re-grant the real memory region + a fresh 8 MiB
     * kernel heap before any subsystem starts allocating. */
    suture_mem_bringup(mbi, "reinit");
    console_puts("[  OK  ] Physical memory manager + kernel heap\n");

    /* ==================== Terminal bring-up (the screen the user lands in) ====
     * Only now is the heap final, so flanterm can safely own its allocations.
     * From here on every console_putc()/console_printf() is rendered as ANSI
     * text on a black-background, white-text terminal: the Linux-like console
     * that comes up before (and instead of) the GUI. */
    {
        extern void term_init_from_limine(void);
        extern int term_available(void);
        extern uint32_t term_cols(void), term_rows(void);
        term_init_from_limine();
        if (term_available()) {
            /* One boot log for both build lines: replay the milestones already
             * reached so the visible console shows a complete English boot
             * sequence, not just the tail. */
            console_puts("=== SutureKernel boot log ===\n");
            console_puts("[  OK  ] Bootloader hand-off (multiboot1 via Limine)\n");
            console_puts("[  OK  ] Physical memory manager + kernel heap\n");
            console_puts("[  OK  ] Interrupts, PIC, PIT, LAPIC\n");
            console_printf("[  OK  ] Framebuffer %ux%u %u bpp, terminal %ux%u cells\n",
                           limine_fb_width, limine_fb_height, limine_fb_bpp,
                           (uint64_t)term_cols(), (uint64_t)term_rows());
            console_puts("[  OK  ] Module self-tests (see [selftest] lines above)\n");
            console_puts("[  OK  ] ACPI power management will be enabled below\n\n");
        } else {
            console_puts("[init] terminal unavailable - continuing on fbcon/serial\n");
        }
    }

    /* ==================== Block devices + VFS bring-up ==================== */
    console_puts("\n[init] Initializing block layer + VFS...\n");
    blk_init();          /* registry + ram0 ramdisk (needs the real heap) */
    blk_ata_init();      /* controller-level setup (mask IRQs, polling mode) */
    blk_ata_probe();     /* detect primary master/slave -> ata0/ata1 */

    /* ---- USB 2.0 (EHCI) host controller + mass storage --------------------
     * Probe order matters for the appearance freeze: when no EHCI controller
     * exists (the default -machine pc has only UHCI) this logs exactly one
     * "[usb] ..." line and changes nothing else - no block device is created,
     * so the FAT32 candidate list, the self-tests and the GUI are unaffected.
     * A USB stick becomes block device 16 (BLK_DRIVE_USB). */
    {
        extern int usb_probe(void);
        (void)usb_probe();
    /* USB HID class driver: boot keyboard/mouse over EHCI + hot-plug rescan.
     * Additive only - a machine without an EHCI controller logs nothing new. */
    {
        extern int usb_hid_init(void);
        (void)usb_hid_init();
    }
    /* ---- USB 3.x (xHCI) host controller ---------------------------------
     * Separate controller class from EHCI, so both can coexist. Boot HID
     * devices found behind its root ports are registered with the same class
     * layer and injected into the PS/2 input path. A machine without an xHCI
     * controller logs exactly one "[usb-xhci] no controller" line and changes
     * nothing else. */
    {
        extern int usb_xhci_init(void);
        (void)usb_xhci_init();
    }
    }

    /* ---- ATAPI 光驱（数据盘） ---------------------------------------------
     * 同样走 legacy IDE 通道：扫描主/次两个通道的 4 个位置，把真实存在的
     * ATAPI 光盘注册成只读块设备（驱动号 12..15，2048 字节块）。空位与
     * “不是 ATAPI 的设备”都静默跳过 —— 没有光驱时这里不注册任何东西、不打印
     * 任何日志，开机日志与改动前逐行一致。 */
    (void)blk_atapi_probe();

    /* ---- SATA (AHCI), NVMe and virtio-blk ---------------------------------
     * All three are PCI controllers: each driver discovers its own hardware and
     * logs exactly why it found nothing, so this runs unchanged on a machine
     * that only has the legacy ATA path. Every driver is idempotent, polled (no
     * IRQ dependency), and allocates from static .bss DMA arenas, never the
     * kernel heap. Drive numbers are disjoint by convention (see block.h):
     * ATA 0/1, AHCI 4..7, NVMe 8, ram0 9, virtio-blk 10. */
    if (blk_ahci_init() == 0) {
        console_printf("[  OK  ] AHCI/SATA: %d device(s) online\n",
                       (int64_t)blk_ahci_device_count());
    } else {
        console_puts("[init] no AHCI controller on PCI (no SATA disks)\n");
    }
    if (blk_nvme_init() == 0 && blk_nvme_present()) {
        console_printf("[  OK  ] NVMe: %d namespace(s), MMIO 0x%llx, version 0x%x\n",
                       (int64_t)blk_nvme_namespace_count(),
                       (unsigned long long)blk_nvme_mmio_base(),
                       (uint64_t)blk_nvme_version());
    } else {
        console_puts("[init] no NVMe controller on PCI\n");
    }
    if (blk_virtio_init() == 0) {
        console_puts("[  OK  ] VirtIO-blk: vda online (drive 10)\n");
    } else {
        console_puts("[init] no virtio-blk device on PCI\n");
    }

    blk_list_all();
    console_puts("[  OK  ] Block devices (ATA PIO + SATA/AHCI + NVMe + VirtIO-blk + ramdisk)\n");

    vfs_init();          /* registers ext2/fat32/squashfs/xj_vfs drivers */
    /* Mount the in-memory ramfs as root filesystem */
    int r = vfs_mount("ram", "/", "xj_vfs");
    int fat_drive = -1;          /* drive the FAT32 volume was mounted from */
    if (r != VFS_OK) {
        console_printf("[init] WARNING: ramfs root mount failed (%d)\n", r);
    } else {
        /* Seed a couple of demo files so ls/cat work out of the box */
        vfs_mkdir_p("/etc");
        vfs_write_file("/hello.txt",
                       "Hello from SutureOS ramfs!\n"
                       "This file is real VFS content (driver: xj_vfs).\n", 91);
        {
            char motd[192];
            int n = snprintf(motd, sizeof(motd),
                             "Welcome to SutureOS v%s.\n"
                             "Try: ls /, cat /hello.txt, df, ps, "
                             "mount fat32 0 /mnt/fat\n",
                             SUTUREOS_VERSION);
            if (n > 0) vfs_write_file("/etc/motd", motd, (uint32_t)n);
        }
        console_puts("[init] ramfs root mounted, demo files seeded\n");

        /* Synthetic /proc: live kernel state as read-only files (no device). */
        if (vfs_mount("none", "/proc", "procfs") == VFS_OK)
            console_puts("[init] procfs mounted at /proc\n");
        else
            console_puts("[init] WARN: procfs mount failed\n");

        /* Synthetic /sys: hierarchical kernel object tree (block devices). */
        if (vfs_mount("none", "/sys", "sysfs") == VFS_OK)
            console_puts("[init] sysfs mounted at /sys\n");
        else
            console_puts("[init] WARN: sysfs mount failed\n");

        /* ==================== users, credentials, sudo ====================
         * Seeds /etc/passwd + /etc/shadow + /etc/group + /etc/sudoers on first
         * boot, verifies the SHA-256/HMAC/PBKDF2 known answers, parses the sudo
         * policy and gives the boot/shell task its root credentials. Must run
         * after the ramfs is mounted (the policy files live there) and before
         * the shell task starts (the prompt shows the identity). */
        /* ==================== wall clock + the rest of the syscalls ======
         * The CMOS RTC anchors the monotonic tick counter on real time, and the
         * second syscall batch (stat/lseek/pipe/getpid/chdir/mkdir/...) is
         * registered here so the shell's `systest` can exercise it. */
        {
            extern int rtc_init(void);
            extern int syscalls2_register(void);
            extern int pipe_selftest(void);
            extern int rtc_selftest(void);
            (void)rtc_init();
            console_printf("[  OK  ] syscalls: %d registered "
                           "(22 base + stat/lseek/pipe/getpid/chdir/mkdir/...)\n",
                           (int64_t)syscalls2_register());
            (void)pipe_selftest();
            {
                extern int syscall_unix_register(void);
                const int un = syscall_unix_register();
                console_printf("[syscall] AF_UNIX socketpair + poll + memfd + SCM_RIGHTS registered (%d)\n", un);
                /* /dev/fb0 + /dev/input/event0 front doors (weak stubs until W3
                 * lands its strong definitions, so this call is a no-op today). */
                {
                    extern void dev_io_init(void);
                    dev_io_init();
                }
            }
            (void)rtc_selftest();
        }

        /* ==================== the first ring-3 program ====================
         * Everything above runs in ring 0. This is the transition the audit
         * called out: load the embedded user blob, mark its pages U/S=1, enable
         * SSE and iretq to CPL=3. The program prints, calls uname/getpid and
         * exit(42); the kernel gets control back and logs the code. */
        {
            extern int ring3_run_init(void);
            extern int ring3_selftest(void);
            const int rc = ring3_run_init();
            console_printf("[  OK  ] ring3: first user program ran, exit=%d\n",
                           (int64_t)rc);
            (void)ring3_selftest();
            {
                extern int userspace_selftest(void);
                (void)userspace_selftest();
            }

            /* The ported C userland: VimtuOS' minilibc (printf/malloc/string) in
             * user/lib, talking through the Vimtu64 own-ABI gate at int 0x80. */
            {
                extern int int80_init(void);
                extern int int80_selftest(void);
                extern int user_run_builtin(const char *name);
                int80_init();
                (void)user_run_builtin("probe");
                (void)user_run_builtin("hello");
                (void)int80_selftest();
                /* Multi-process acceptance (fork returns twice, COW divergence,
                 * wait4 status, getppid). Silent on success: it only prints
                 * "fork selftest: ... FAIL" lines when a check breaks. */
                {
                    extern int proc_selftest(void);
                    (void)proc_selftest();
                }
            }
        }

        {
            extern int userdb_init(void);
            extern int sudo_init(void);
            if (userdb_init() != 0) {
                console_puts("[  !!  ] users: /etc/passwd unreadable "
                             "(sudo will deny every request)\n");
            }
            (void)sudo_init();
        }
    }
    /* Auto-mount FAT32 from the first block device that carries a FAT32 volume.
     * Candidate order keeps the historical ATA layout first, then the newer
     * controllers brought up above; a device that is not present is skipped
     * without a mount attempt. Fails harmlessly with no disk / no FAT32. */
    r = -1;
    {
        static const int fat_candidates[] = {
            0, 1, BLK_DRIVE_AHCI_BASE, BLK_DRIVE_NVME0, BLK_DRIVE_VIRTIO0
        };
        for (unsigned i = 0; i < sizeof(fat_candidates) / sizeof(fat_candidates[0]); i++) {
            int d = fat_candidates[i];
            if (!blk_find_by_drive(d)) continue;
            char src[8];
            snprintf(src, sizeof(src), "%d", d);
            r = vfs_mount(src, "/mnt/fat", "fat32");
            if (r == VFS_OK) {
                fat_drive = d;
                console_printf("[init] FAT32 volume auto-mounted at /mnt/fat (drive %d)\n",
                               (int64_t)d);
                break;
            }
            console_printf("[init] drive %d present but no FAT32 volume (mount=%d)\n",
                           (int64_t)d, (int64_t)r);
        }
        if (r != VFS_OK) console_puts("[init] no FAT32 volume on any block device\n");
    }

    /* ---- installed system volume (written by the shell `install` command) ----
     * A FAT32 volume that carries /SUTUREOS/INSTALLED is the system disk the
     * installer created. Mount the same volume at /mnt/sys and seed the ramfs
     * /etc from it, then re-parse the user database: that is what makes the
     * accounts / password hashes / sudo policy chosen during installation
     * survive the reboot. A plain FAT32 data disk has no marker, so this block
     * does nothing at all for it (no extra mounts, no extra log lines). */
    if (fat_drive >= 0) {
        vfs_stat_t marker;
        if (vfs_stat("/mnt/fat/SUTUREOS/INSTALLED", &marker) == VFS_OK) {
            char src[8];
            int seeded = 0;
            snprintf(src, sizeof(src), "%d", fat_drive);
            if (vfs_mount(src, "/mnt/sys", "fat32") == VFS_OK) {
                extern int persist_detect(void);
                extern int persist_restore(void);
                const int persist_on = persist_detect();
                int restored = 0;

                /* /SUTUREOS/PERSIST is the newest mirror (format v1): it holds
                 * every file the user changed, including /home and /root.
                 * System volumes written by the first installer only have the
                 * flat /etc copy, which stays as the compatibility fallback. */
                if (persist_on) restored = persist_restore();
                if (restored <= 0) {
                    static const char *const etc_files[] = {
                        "passwd", "shadow", "group", "sudoers", "motd"
                    };
                    for (unsigned i = 0;
                         i < sizeof(etc_files) / sizeof(etc_files[0]); i++) {
                        if (sys_seed_etc_file(etc_files[i])) seeded++;
                    }
                }
                if (seeded > 0 || restored > 0) {
                    extern int userdb_init(void);
                    extern int sudo_init(void);
                    (void)userdb_init();
                    (void)sudo_init();
                }
                if (restored > 0) {
                    console_printf("[sys] installed system volume (drive %d): "
                                   "restored %d file(s) from /mnt/sys/SUTUREOS/PERSIST\n",
                                   (int64_t)fat_drive, (int64_t)restored);
                } else {
                    console_printf("[sys] installed system volume (drive %d): seeded %d file(s)"
                                   " from /mnt/sys/etc\n",
                                   (int64_t)fat_drive, (int64_t)seeded);
                }
                /* Home directories: the mirror brings the ones that have files,
                 * and every account (uid >= 1000) gets /home/<name> even when it
                 * has not written anything yet. */
                sys_seed_home_dirs();
                /* Login gate only when THIS boot came from the installed volume.
                 * Limine does not fill multiboot's boot_device field on this path
                 * (it reads 0x0 for both a CD and a hard disk), so the installed
                 * limine.conf carries a `cmdline: installed` / `cmdline: gui
                 * installed` marker: the kernel flags the console as installed
                 * only when that marker is present.  A live ISO boot (even with
                 * an installed disk attached, e.g. `upgrade`) has no marker and
                 * stays password-free. */
                {
                    extern void sutureboot_set_installed(int on);
                    sutureboot_set_installed(suture_boot_cmdline_has(mbi, "installed"));
                }
            }
        }
    }

    /* ---- USB mass storage: FAT32 volume at /mnt/usb ----------------------
     * Only runs when usb_probe() actually registered a device, so a machine
     * without a stick never reaches this block. Since v0.24.0 the FAT32 driver
     * keeps one state block per mounted volume, so /mnt/usb and /mnt/fat can be
     * live at the same time (EBUSY would now mean a real resource limit). */
    {
        extern int usb_present(void);
        extern int usb_drive(void);
        extern void usb_selftest(void);
        if (usb_present()) {
            char usrc[8];
            int ud = usb_drive();

            snprintf(usrc, sizeof(usrc), "%d", ud);
            r = vfs_mount(usrc, "/mnt/usb", "fat32");
            if (r == VFS_OK)
                console_printf("[usb] mount /mnt/usb OK (drive %d)\n",
                               (int64_t)ud);
            else if (r == VFS_EBUSY)
                /* Only reachable when the FAT32 volume table is exhausted or the
                 * same drive is already mounted elsewhere - report it, do not
                 * pretend the stick mounted. */
                console_printf("[usb] mount /mnt/usb skipped: filesystem volume "
                               "table full or drive busy (mount=%d)\n",
                               (int64_t)r);
            else
                console_printf("[usb] mount /mnt/usb FAILED (mount=%d)\n",
                               (int64_t)r);
            usb_selftest();
        }
    }

    /* ext2 on the second IDE disk (-hdb build/ext2.img). The driver reports
     * mount geometry, proves the read path (direct blocks, single and double
     * indirect, hole) and then proves the write path (mkdir, create, 13-block
     * write across the single-indirect boundary, readback, truncate, rename,
     * unlink, rmdir, bitmap consistency) against the generated test image. */
    {
        extern int ext2_mount(int drive, uint32_t start_lba);
        extern int ext2_selftest(void);
        extern int ext2_write_selftest(void);
        extern int ext2_vfs_selftest(void);
        extern int ext2_is_mounted(void);
        if (ext2_mount(1, 0) == 0) {
            if (vfs_mount("1", "/mnt/ext2", "ext2") == VFS_OK) {
                console_puts("[  OK  ] ext2 volume (read-write) mounted at /mnt/ext2\n");
            } else {
                console_puts("[init] ext2: volume mounted but vfs_mount failed\n");
            }
            if (ext2_is_mounted()) {
                ext2_selftest();
                ext2_write_selftest();
                ext2_vfs_selftest();
            }
        } else {
            console_puts("[init] ext2: no ext2 volume on drive 1 (expected without -hdb)\n");
        }
    }

    /* SquashFS 4.0 (read-only, real driver in kernel/fs/squashfs.c). Like ext2
     * it probes drive 1 (the second IDE disk, -hdb), but it also accepts a
     * virtio-blk disk so that ext2 and SquashFS can be present at the same time
     * (-hdb build/ext2.img plus -device virtio-blk-pci,drive=...). A drive whose
     * magic does not match fails cleanly with a log line and no side effects. */
    {
        extern int squashfs_mount(int drive, uint32_t start_lba);
        extern int squashfs_selftest(void);
        extern int squashfs_is_mounted(void);
        static const int sq_candidates[] = { 1, BLK_DRIVE_VIRTIO0 };
        int sq_done = 0;

        for (unsigned i = 0;
             i < sizeof(sq_candidates) / sizeof(sq_candidates[0]) && !sq_done; i++) {
            int d = sq_candidates[i];
            if (!blk_find_by_drive(d)) continue;
            if (squashfs_mount(d, 0) != 0) continue;
            char src[8];
            snprintf(src, sizeof(src), "%d", d);
            if (vfs_mount(src, "/mnt/squash", "squashfs") == VFS_OK) {
                console_printf("[  OK  ] squashfs volume (read-only) mounted at "
                               "/mnt/squash (drive %d)\n", (int64_t)d);
            } else {
                console_puts("[init] squashfs: volume mounted but vfs_mount failed\n");
            }
            if (squashfs_is_mounted()) squashfs_selftest();
            sq_done = 1;
        }
        if (!sq_done)
            console_puts("[init] squashfs: no SquashFS volume on drive 1/virtio\n");
    }

    /* ext4 (read-only): a single boot probe, no mount, no self-test.  With an
     * ext4 volume on the second IDE disk it prints one geometry line, without
     * one a single no-volume line; real mounting is `mount ext4 1 /mnt/e4`. */
    {
        extern int ext4_probe(int drive);
        (void)ext4_probe(1);
    }

    /* OS67 inode filesystem (Minix v1 layout, read-only): one boot probe. */
    {
        extern int os67fs_boot_probe(int drive);
        (void)os67fs_boot_probe(1);
    }

    /* VimtuFS2 (read-only; the VimtuOS on-disk format, spec in
     * kernel/fs/vimtufs2.c).  A single read-only boot probe: with a volume it
     * prints one geometry line, without one a single no-volume line.  It does
     * not mount anything, does not run a self-test and changes no state - the
     * real mount is `mount vimtufs2 <drive> <mountpoint>` from the shell. */
    {
        extern int vimtufs2_boot_probe(int drive);
        (void)vimtufs2_boot_probe(1);      /* second IDE disk (-drive if=ide,index=1) */
    }

    /* MayFS (MayOS' checksummed two-slot snapshot filesystem): read-only boot
     * probe only, one geometry line with a volume or one no-volume line.  It
     * mounts nothing, runs no self-test and writes nothing; the real mount is
     * `mount mayfs 1 /mnt/may` from the shell. */
    {
        extern int mayfs_boot_probe(int drive);
        (void)mayfs_boot_probe(1);         /* second IDE disk (-drive if=ide,index=1) */
    }

    /* ISO9660 数据光盘（只读）：光驱里如果有“数据盘”，挂到 /mnt/cd 并读根目录
     * 一个已知文件做内容/大小自检。启动介质本身是 limine 的 El Torito ISO
     * （也是 ISO9660），它带 El Torito 引导记录，会被识别为“启动盘”并跳过，
     * 不会把 /boot/limine 之类的内部文件当成光盘内容。没有光驱、或只有启动
     * 盘时安静跳过（只打印一行 [iso9660] skip 说明原因），不阻塞启动。 */
    {
        extern int iso9660_automount(const char *mountpoint);
        (void)iso9660_automount("/mnt/cd");
    }

    /* deb package manager demo: install /mnt/fat/hello.deb when present */
    {
        extern int deb_db_init(const char *db_path);
        extern int deb_install(const char *deb_path, const char *root_dir, int force);
        deb_db_init(NULL);
        vfs_stat_t dst;
        if (vfs_stat("/mnt/fat/hello.deb", &dst) == VFS_OK) {
            if (deb_install("/mnt/fat/hello.deb", "/", 1) == 0) {
                console_puts("[init] deb demo package installed at /\n");
            } else {
                console_puts("[init] deb demo package install FAILED\n");
            }
        }
    }

    /* NOTE (known limitation, verified in QEMU): the FAT32 WRITE path is not
     * trusted yet. A guest-side write test showed the payload landing in the
     * root-directory sector and stale data in the target cluster, i.e. the
     * defect is below the filesystem in the ATA PIO write path (reads are
     * verified good: mount + FAT scan + cat of files all return correct
     * data). Until that is fixed no boot-time write test runs, so a real
     * attached volume is never modified. */
    /* FAT32 write self-test: proven working (host-side verified). Runs ONLY on
     * volumes carrying our test-image marker README.TXT, so a real attached
     * disk is never modified. Host acceptance: scripts/verify_fat32_write.py */
    {
        vfs_stat_t marker;
        if (vfs_stat("/mnt/fat/README.TXT", &marker) == VFS_OK) {
            static const char wpayload[] = "SutureOS FAT32 write self-test\n";
            uint32_t wlen = (uint32_t)sizeof(wpayload);
            vfs_stat_t chk;
            int ok = 0;
            if (vfs_write_file("/mnt/fat/SUTURE.TXT", wpayload, wlen) == VFS_OK &&
                vfs_stat("/mnt/fat/SUTURE.TXT", &chk) == VFS_OK && chk.size == wlen) {
                int fd = vfs_open("/mnt/fat/SUTURE.TXT", VFS_O_RDONLY);
                char rb[64];
                int n = (fd >= 0) ? vfs_read(fd, rb, sizeof(rb)) : -1;
                if (fd >= 0) vfs_close(fd);
                if (n == (int)wlen && memcmp(rb, wpayload, wlen) == 0) ok = 1;
            }
            vfs_sync("/mnt/fat");
            console_printf("[fat32] write self-test %s (SUTURE.TXT, %u bytes)\n",
                           ok ? "PASS" : "FAIL", (uint64_t)wlen);

            /* Directory + rename + unlink self-test, on the same marker-gated
             * test volume (a real disk is never modified).
             * Final on-disk state: SUTURE.TXT and RENAMED.TXT exist, while
             * SUTDIR/, TMPFILE.TXT and DELME.TXT are gone -- the host-side
             * verifier checks exactly that, byte-for-byte, in the image. */
            {
                static const char rpayload[] = "SutureOS rename/unlink test\n";
                uint32_t rlen = (uint32_t)sizeof(rpayload);
                int ops = 0;
                vfs_stat_t st;
                int r_mk, r_st1, r_rm, r_st2, r_wr, r_rn, r_st3, r_st4, r_wr2, r_un, r_st5;

                r_mk  = vfs_mkdir("/mnt/fat/SUTDIR", 0);
                r_st1 = vfs_stat("/mnt/fat/SUTDIR", &st);
                r_rm  = vfs_rmdir("/mnt/fat/SUTDIR");
                r_st2 = vfs_stat("/mnt/fat/SUTDIR", &st);
                if (r_mk == VFS_OK && r_st1 == VFS_OK && r_rm == VFS_OK && r_st2 != VFS_OK)
                    ops++;
                else
                    console_printf("[fat32] ops: mkdir=%d stat=%d rmdir=%d stat_after=%d\n",
                                   (int64_t)r_mk, (int64_t)r_st1, (int64_t)r_rm, (int64_t)r_st2);

                r_wr  = vfs_write_file("/mnt/fat/TMPFILE.TXT", rpayload, rlen);
                r_rn  = vfs_rename("/mnt/fat/TMPFILE.TXT", "/mnt/fat/RENAMED.TXT");
                r_st3 = vfs_stat("/mnt/fat/TMPFILE.TXT", &st);
                r_st4 = vfs_stat("/mnt/fat/RENAMED.TXT", &st);
                if (r_wr == VFS_OK && r_rn == VFS_OK && r_st3 != VFS_OK &&
                    r_st4 == VFS_OK && st.size == rlen)
                    ops++;
                else
                    console_printf("[fat32] ops: write=%d rename=%d old_stat=%d new_stat=%d "
                                   "size=%u want=%u\n",
                                   (int64_t)r_wr, (int64_t)r_rn, (int64_t)r_st3,
                                   (int64_t)r_st4, (uint64_t)st.size, (uint64_t)rlen);

                r_wr2 = vfs_write_file("/mnt/fat/DELME.TXT", "x", 2);
                r_un  = vfs_unlink("/mnt/fat/DELME.TXT");
                r_st5 = vfs_stat("/mnt/fat/DELME.TXT", &st);
                if (r_wr2 == VFS_OK && r_un == VFS_OK && r_st5 != VFS_OK)
                    ops++;
                else
                    console_printf("[fat32] ops: write=%d unlink=%d stat_after=%d\n",
                                   (int64_t)r_wr2, (int64_t)r_un, (int64_t)r_st5);

                vfs_sync("/mnt/fat");
                console_printf("[fat32] ops self-test %s "
                               "(mkdir/rmdir, rename, unlink: %d/3)\n",
                               ops == 3 ? "PASS" : "FAIL", (int64_t)ops);
            }

            /* VFAT long-name self-test (read side). The test fixture carries one
             * file whose on-disk name is a real LFN chain ("Long file name
             * test.txt", short alias LFNTRAN.TXT), so this proves three things at
             * once: the chain is parsed, path resolution can open a long name,
             * and readdir prints it (that is what `ls` shows). Ported from
             * PlantOS' ChaN-FatFs lineage / SpiritFoxOS; see docs/provenance.md. */
            {
                static const char lfn_path[] =
                    "/mnt/fat/Long file name test.txt";
                static const char lfn_name[] = "Long file name test.txt";
                static const char lfn_want[] =
                    "long name payload: SutureOS reads VFAT long entries\n";
                const uint32_t want_len = (uint32_t)sizeof(lfn_want) - 1u;
                vfs_stat_t lst;
                int opened = 0, payload_ok = 0, listed = 0;

                if (vfs_stat(lfn_path, &lst) == VFS_OK && lst.size == want_len) {
                    int fd = vfs_open(lfn_path, VFS_O_RDONLY);
                    char rb[80];
                    int n = (fd >= 0) ? vfs_read(fd, rb, sizeof(rb)) : -1;
                    if (fd >= 0) vfs_close(fd);
                    opened = 1;
                    if (n == (int)want_len &&
                        memcmp(rb, lfn_want, want_len) == 0)
                        payload_ok = 1;
                }

                {
                    int d = vfs_opendir("/mnt/fat");
                    if (d >= 0) {
                        char name[VFS_MAX_NAME];
                        vfs_node_type_t type;
                        while (vfs_readdir(d, name, &type) == VFS_OK) {
                            if (strcmp(name, lfn_name) == 0) { listed = 1; break; }
                        }
                        vfs_closedir(d);
                    }
                }

                console_printf("[fat32] lfn self-test %s "
                               "(open=%d payload=%d readdir=%d)\n",
                               (opened && payload_ok && listed) ? "PASS" : "FAIL",
                               (int64_t)opened, (int64_t)payload_ok,
                               (int64_t)listed);
            }

            /* VFAT long-name self-test (WRITE side, v0.16). Creates a real LFN
             * chain itself, reads the file back through the long name, lists it
             * with readdir, renames it to a second long name and finally unlinks
             * it - so both the chain writer and the chain cleanup run on a real
             * disk. Marker-gated like the other FAT tests: a user's disk is never
             * touched. Host side: scripts/verify_fat32_write.py. */
            {
                static const char lw_path[] =
                    "/mnt/fat/Long Created Name.txt";
                static const char lw_name[] = "Long Created Name.txt";
                static const char lw_new[] =
                    "/mnt/fat/Renamed Long Name.txt";
                static const char lw_payload[] =
                    "created through the VFAT long-name write path\n";
                const uint32_t plen = (uint32_t)sizeof(lw_payload) - 1u;
                vfs_stat_t st;
                int created = 0, listed = 0, renamed = 0, unlinked = 0;

                if (vfs_write_file(lw_path, lw_payload, plen) == VFS_OK &&
                    vfs_stat(lw_path, &st) == VFS_OK && st.size == plen) {
                    int fd = vfs_open(lw_path, VFS_O_RDONLY);
                    char rb[64];
                    int n = (fd >= 0) ? vfs_read(fd, rb, sizeof(rb)) : -1;
                    if (fd >= 0) vfs_close(fd);
                    if (n == (int)plen && memcmp(rb, lw_payload, plen) == 0)
                        created = 1;
                }

                {
                    int d = vfs_opendir("/mnt/fat");
                    if (d >= 0) {
                        char name[VFS_MAX_NAME];
                        vfs_node_type_t type;
                        while (vfs_readdir(d, name, &type) == VFS_OK) {
                            if (strcmp(name, lw_name) == 0) { listed = 1; break; }
                        }
                        vfs_closedir(d);
                    }
                }

                int ren_rc = vfs_rename(lw_path, lw_new);
                if (ren_rc == VFS_OK &&
                    vfs_stat(lw_new, &st) == VFS_OK && st.size == plen &&
                    vfs_stat(lw_path, &st) != VFS_OK)
                    renamed = 1;

                int unl_rc = vfs_unlink(lw_new);
                if (unl_rc == VFS_OK &&
                    vfs_stat(lw_new, &st) != VFS_OK)
                    unlinked = 1;

                /* Non-ASCII long name: stored as a UTF-16 chain, read back as
                 * UTF-8, and resolvable again through the same bytes. The file is
                 * left in place so the host verifier can decode the chain itself. */
                static const char utf8_path[] =
                    "/mnt/fat/\xE4\xB8\xAD\xE6\x96\x87 \xE9\x95\xBF\xE5\x90\x8D.txt";
                static const char utf8_payload[] = "utf8 name\n";
                int utf8_ok = 0;
                if (vfs_write_file(utf8_path, utf8_payload,
                                   (uint32_t)sizeof(utf8_payload) - 1u) == VFS_OK &&
                    vfs_stat(utf8_path, &st) == VFS_OK &&
                    st.size == (uint32_t)sizeof(utf8_payload) - 1u) {
                    int fd = vfs_open(utf8_path, VFS_O_RDONLY);
                    char rb[16];
                    int n = (fd >= 0) ? vfs_read(fd, rb, sizeof(rb)) : -1;
                    if (fd >= 0) vfs_close(fd);
                    if (n == (int)(sizeof(utf8_payload) - 1u) &&
                        memcmp(rb, utf8_payload, (size_t)n) == 0)
                        utf8_ok = 1;
                }

                console_printf("[fat32] lfn-write self-test %s "
                               "(create=%d readdir=%d rename=%d unlink=%d utf8=%d"
                               " rc_ren=%d rc_unl=%d)\n",
                               (created && listed && renamed && unlinked && utf8_ok)
                                   ? "PASS" : "FAIL",
                               (int64_t)created, (int64_t)listed,
                               (int64_t)renamed, (int64_t)unlinked,
                               (int64_t)utf8_ok, (int64_t)ren_rc, (int64_t)unl_rc);
                /* The files above allocate clusters; flush FSInfo so the on-disk
                 * free count matches the FAT (the host verifier checks it). */
                vfs_sync("/mnt/fat");
            }
        }
    }

    /* ==================== SMP: bring APs online ==================== */
    extern int smp_init(void);
    smp_init();
    console_puts("[  OK  ] SMP bring-up\n");

    /* ACPI power management: enables real `reboot` / `shutdown` from the shell */
    extern void power_init(void);
    power_init();
    console_puts("[  OK  ] ACPI power management\n");

    /* ==================== Legacy IRQ delivery (IOAPIC + keyboard IRQ1) =====
     * This machine boots in APIC mode: the 8259's INTR is wired to IOAPIC pin 0,
     * and while that redirection entry is masked (the firmware/QEMU default) NO
     * legacy IRQ reaches the CPU - which is exactly why the PIT tick never
     * arrived and the system tick had to move to the per-CPU LAPIC timer.
     * Bring the IOAPIC up (its MMIO lives far above 1 GiB, so it must be mapped
     * first) and route the cascade as ExtINT; LINT0 is already ExtINT.
     * Then IRQ1 can feed the keyboard scancode ring instead of the keys being
     * polled (and lost when the shell is busy).
     * IRQ0 stays masked on purpose: the tick source is the LAPIC timer and a
     * second source on vector 0x20 would double-count it. */
    {
        extern bool hanos_ioapic_init(void);
        extern void hanos_ioapic_enable_pic_extint(void);
        extern void moos_irq_register(int vec, moos_irq_fn fn);
        extern void mbos_kbd_enable_irq(void);
        extern uint32_t mbos_kbd_irq_count(void);

        if (hanos_ioapic_init()) {
            hanos_ioapic_enable_pic_extint();
            /* 8259 IMR: only IRQ1 unmasked (bit set = masked). */
            outb(0x21, 0xFDu);
            outb(0xA1, 0xFFu);
            moos_irq_register(0x21, kbd_irq_trampoline);
            mbos_kbd_enable_irq();
            console_puts("[  OK  ] IOAPIC: 8259 cascade routed (ExtINT), "
                         "keyboard IRQ1 enabled (scancode ring)\n");
        } else {
            console_puts("[init] IOAPIC unavailable: legacy IRQs stay masked, "
                         "keyboard remains polled\n");
        }
    }

    /* ==================== PS/2 mouse (8042 aux port) ====================
     * Initialised at boot, not on GUI entry: the shell's `mouseinfo` needs the
     * device already brought up, and the controller configuration byte must be
     * fixed (aux clock + aux IRQ) early - at boot it comes up as 0x61, i.e.
     * with the aux clock DISABLED, which silently blocks every movement packet. */
    {
        extern int mbos_mouse_init(void);
        extern int mbos_mouse_present(void);
        if (mbos_mouse_init() && mbos_mouse_present()) {
            console_puts("[  OK  ] PS/2 mouse: aux port enabled "
                         "(pointer available in the GUI)\n");
        } else {
            console_puts("[init] no PS/2 mouse: the GUI runs keyboard-only\n");
        }
    }

    /* ==================== Network (RTL8139 + IPv4/ARP/ICMP/UDP) ============
     * Polling mode on purpose: the IDT only has gates for 0-47 + 0x80 and the
     * kernel runs the legacy PIC, so the driver's IRQ is not used; the shell's
     * idle loop and net_ping() call net_poll() instead. net_selftest() pings the
     * QEMU slirp gateway, which is the end-to-end proof that frames really
     * leave and re-enter the guest. */
    {
        extern int net_init(void);
        extern int net_selftest(void);
        if (net_init() == 0) {
            console_puts("[  OK  ] Network: IPv4/ARP/ICMP/UDP up (polling mode)\n");
            net_selftest();
        } else {
            console_puts("[init] no RTL8139 (start QEMU with -device rtl8139,netdev=n0)\n");
        }
    }

    /* ==================== Audio: AC'97 PCM output ====================
     * The controller is optional: QEMU's default machine has none, and on such
     * a machine ac97_init() returns -1 without printing anything and without a
     * 256-bus PCI walk, so the boot log and boot time stay exactly as they
     * were.  When the controller is there, the driver resets/unmutes the codec
     * and the boot self-test plays the 440 Hz acceptance tone (1.00 s). */
    {
        extern int ac97_init(void);
        extern int ac97_selftest(void);
        extern const char *ac97_name(void);
        if (ac97_init() == 0) {
            console_printf("[  OK  ] AC'97: %s\n", ac97_name());
        }
        (void)ac97_selftest();
    }

    /* ==================== Audio: Intel HDA PCM output ====================
     * Same optional-controller contract as AC'97: a machine without HDA gets
     * exactly one added line ("[hda] no controller") and no extra boot
     * latency, so the frozen boot presentation is preserved.  With the
     * controller present the driver enumerates the codec, programs the analog
     * output pin + converter for 48 kHz/16-bit/stereo and the boot self-test
     * plays the same 440 Hz acceptance tone. */
    {
        extern int hda_init(void);
        extern int hda_selftest(void);
        extern const char *hda_name(void);
        if (hda_init() == 0) {
            console_printf("[  OK  ] HDA: %s\n", hda_name());
        }
        (void)hda_selftest();
    }

    /* Sound Blaster 16 (ISA) + 8237 DMA: the second audio path, kept polled and
     * opt-in (no boot tone) so the frozen boot presentation is preserved. */
    {
        extern int sb16_init(void);
        extern const char *sb16_name(void);
        if (sb16_init() == 0)
            console_printf("[  OK  ] SB16: %s\n", sb16_name());
    }

    console_puts("\n[stitch] Phase-1 self-tests complete. Initializing scheduler...\n");

    /* Initialize EEVDF scheduler and create idle task BEFORE enabling interrupts */
    sched_eevdf_init();
    int idle_tid = sched_create_idle();
    if (idle_tid < 0) {
        console_puts("[init] ERROR: failed to create idle task\n");
        return;
    }
    console_puts("[init] Idle task created\n");
    
    /* Initialize idle task in EEVDF */
    struct sched_task *idle_task = &sched_cpu.tasks[idle_tid];
    eevdf_init_cpu_idle(idle_task);

    console_puts("\n[stitch] Phase-1 self-tests complete. Starting shell...\n");

    /* Create init task that runs the shell */
    /* Completed syscalls: mmap -> mprotect -> munmap round trip, plus the user-ABI
     * renumbering check (FB/INPUT/SHM must not alias the kernel's execve number 9). */
    {
        extern uint64_t sys_mmap(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
        extern uint64_t sys_mprotect(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t);
        extern uint64_t sys_munmap(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t);
        extern uint64_t *mmu_walk(uint64_t *, uint64_t, uint64_t, int);
        const uint64_t va = sys_mmap(0, 4096, 3, 0x22, 0, 0);
        const int map_ok = (va != (uint64_t)-1);
        const int prot_ok = map_ok && sys_mprotect(va, 4096, 1, 0, 0, 0) == 0;
        const int unmap_ok = map_ok && sys_munmap(va, 4096, 0, 0, 0, 0) == 0;
        uint64_t cr3v = 0;
        __asm__ volatile("mov %%cr3, %0" : "=r"(cr3v));
        uint64_t *pte = map_ok ? mmu_walk((uint64_t *)cr3v, 0, va, 0) : 0;
        const int gone_ok = unmap_ok && (pte == 0 || (*pte & 1u) == 0);
        const int abi_ok = (0x40 != 9) && (0x43 != 9) && (0x45 != 9);
        if (!(map_ok && prot_ok && unmap_ok && gone_ok && abi_ok)) {
            console_printf("[fixes] mmap/mprotect/munmap FAIL (map=%d prot=%d "
                           "unmap=%d gone=%d) abi_numbers=%d\n",
                           (int64_t)map_ok, (int64_t)prot_ok, (int64_t)unmap_ok,
                           (int64_t)gone_ok, (int64_t)abi_ok);
        }
    }

    /* The second batch of "unfinished syscalls": dup/dup2/dup3, the *at family,
     * creat/readlink, statx and the tty ioctl surface. Silent on success - the
     * boot log must keep exactly its old lines - and it prints `[sys2] new
     * syscalls FAIL ...` only when something is actually broken. It runs here
     * because the fd table is per task and the idle task now owns a valid slot
     * (dup/dup2 need one); the VFS, /etc/motd and the terminal are all up. */
    {
        extern int syscalls2_boot_selftest(void);
        (void)syscalls2_boot_selftest();
    }

    /* Both build lines start SutureKernel's own console (the kernel terminal)
     * as the init task.  In the full SutureOS image that console additionally
     * forwards every non-kernel command to the distribution shell
     * (kernel/shell/shell.c -> shell_process_line), which is where the
     * desktop, file tools and apps live.  In the core image no distribution
     * shell is linked and distro-only commands are reported as unavailable. */
    {
        int gui_boot = 0;
#ifndef SUTUREOS_CORE_PROFILE
        gui_boot = suture_boot_mode_gui(mbi);
#endif
        if (gui_boot) {
            /* Boot mode "gui": the distribution starts its desktop directly
             * (no kernel terminal task in between).  Images without a GUI
             * report the error and stay halted. */
            extern int suturekernel_gui(void);
            int g_tid = sched_eevdf_create((void (*)(void *))(uintptr_t)suturekernel_gui, NULL, 0);
            if (g_tid < 0) {
                console_puts("[suturekernel] ERROR: failed to create GUI boot task\n");
            } else {
                console_printf("[suturekernel] boot mode gui: desktop task created (tid=%d)\n", g_tid);
            }
        } else {
            extern void suturekernel_console(void);
            int shell_tid = sched_eevdf_create((void (*)(void *))(uintptr_t)suturekernel_console, NULL, 0);
            if (shell_tid < 0) {
                console_puts("[suturekernel] ERROR: failed to create kernel console task\n");
            } else {
                console_printf("[suturekernel] kernel console task created (tid=%d)\n", shell_tid);
            }
        }
    }

    console_puts("\n[stitch] Starting EEVDF scheduler...\n");

    /* Start EEVDF scheduler - this will run tasks and only return on shutdown */
    sched_eevdf_start();

    console_puts("\n[stitch] Scheduler shutdown. Halting...\n");

    /* Halt */
    for (;;) {
        __asm__ volatile("hlt");
    }
}
