/* Example "third-party OS" init task for SutureKernel.
 *
 * It is deliberately NOT part of libsuturekernel.a: scripts/build_suturekernel.py
 * compiles this file on its own and links it against the kernel archive.  An
 * adopter replaces this one entry point (and adds any drivers/apps it wants)
 * without touching the kernel tree.
 */
#include <stitch/console.h>
#include <sutureos/kernel_name.h>
#include <sutureos/version.h>

extern uint64_t moe_pmm_free_count(void);
extern uint64_t time_source_now_ns(void);
extern volatile uint64_t g_tick_count;

int suturekernel_main(void);

int suturekernel_main(void)
{
    const uint64_t free_pages = moe_pmm_free_count();
    const uint64_t ns = time_source_now_ns();

    console_printf("\n[suturekernel] %s %s\n", SUTUREKERNEL_NAME, SUTUREOS_VERSION);
    console_puts("[suturekernel] image: libsuturekernel.a + examples/suturekernel-hello\n");
    console_puts("[suturekernel] services: pmm console time interrupts scheduler vfs syscalls\n");
    console_printf("[suturekernel] evidence: pmm_free_pages=%llu tick=%llu ns=%llu\n",
                   (unsigned long long)free_pages,
                   (unsigned long long)g_tick_count,
                   (unsigned long long)ns);
    if (free_pages > 0 && ns > 0) {
        console_puts("[suturekernel] adopter init task ran; no GUI or shell linked\n");
        console_puts("[suturekernel] RESULT: PASS\n");
    } else {
        console_puts("[suturekernel] RESULT: FAIL\n");
    }

    for (;;)
        __asm__ volatile("hlt");
    return 0;
}
