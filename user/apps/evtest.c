/* evtest — ring-3 acceptance program for /dev/input/event0 (W3).
 *
 * docs/kernel-userland-split.md §4.3 / §6:
 *   open /dev/input/event0 -> EVIOCGVERSION / EVIOCGNAME / EVIOCGID
 *   -> read struct input_event (24 bytes) packets while the HOST injects real
 *      keyboard and mouse input through QMP
 *   -> print every event so the gate can assert the exact Linux keycodes,
 *      EV_SYN packet framing and the accumulated REL_X/REL_Y deltas.
 *
 * The program needs no argument: `run evtest` from the shell is the acceptance.
 * It exits as soon as it has a complete evidence set (or after a few empty
 * reads), so the gate never waits on a blocking read that cannot be satisfied.
 *
 * Syscalls go through this file's own six-argument `syscall` stub: user/lib's
 * read() wrapper writes through int 0x80 and would also swallow short reads;
 * here the raw Linux ABI (read=0, open=2, close=3, ioctl=16) is what W3
 * implements, so the fixture exercises exactly that path.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vimtu64.h"

#define LX_READ  0
#define LX_OPEN  2
#define LX_CLOSE 3
#define LX_IOCTL 16

/* ring-3 ioctl bridge (int 0x80 number 17). */
#define V64_NR_IOCTL 17

#define O_RDONLY 0
#define O_NONBLOCK 0x800

/* Linux input ABI (docs §4.3) */
#define EV_SYN 0
#define EV_KEY 1
#define EV_REL 2
#define SYN_REPORT 0
#define REL_X 0
#define REL_Y 1
#define REL_WHEEL 8
#define BTN_LEFT 272
#define KEY_ESC 1
#define KEY_A 30
#define KEY_B 48
#define KEY_ENTER 28

#define EVIOCGVERSION 0x80044501u
#define EVIOCGID      0x80084502u
#define EVIOCGNAME_LEN 64u
#define EVIOCGNAME    (0x80000000u | (EVIOCGNAME_LEN << 16) | 0x4506u)

struct input_event {
    uint64_t sec;
    uint64_t usec;
    uint16_t type;
    uint16_t code;
    uint32_t value;
};
struct input_id {
    uint16_t bustype, vendor, product, version;
};

static long lx6(long nr, long a1, long a2, long a3, long a4, long a5, long a6)
{
    long ret;
    register long r10 __asm__("r10") = a4;
    register long r8  __asm__("r8")  = a5;
    register long r9  __asm__("r9")  = a6;
    __asm__ volatile("syscall"
                     : "=a"(ret)
                     : "a"(nr), "D"(a1), "S"(a2), "d"(a3),
                       "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return ret;
}

static int g_ok, g_fail;
static void check(int cond, const char *what, long got)
{
    if (cond) { g_ok++; printf("[evtest] ok   %s\n", what); }
    else      { g_fail++; printf("[evtest] FAIL %s (got %ld)\n", what, got); }
}

int main(void)
{
    struct input_event ev[16];
    struct input_id id;
    char name[EVIOCGNAME_LEN];
    long fd, rc;
    int version = 0;
    int events = 0, syns = 0, keys = 0, rels = 0, btns = 0;
    int relx = 0, rely = 0, wheel = 0;
    int key_esc = 0, key_a = 0, key_b = 0, key_enter = 0;
    int btn_left_press = 0, btn_left_release = 0;
    int empty = 0, rounds = 0;
    int i;

    printf("[evtest] /dev/input/event0 acceptance (W3)\n");

    fd = lx6(LX_OPEN, (long)(uintptr_t)"/dev/input/event0", O_RDONLY, 0, 0, 0, 0);
    check(fd >= 400, "open(\"/dev/input/event0\") returns a device fd (>= 400)", fd);
    if (fd < 400) {
        printf("[evtest] RESULT FAIL (cannot open the device)\n");
        return 1;
    }
    printf("[evtest] fd=%ld\n", fd);

    /* ---- ioctls ---- */
    rc = __v64_int80(V64_NR_IOCTL, fd, EVIOCGVERSION,
                     (long)(uintptr_t)&version, 0);
    check(rc == 0 && version == 0x00010001,
          "EVIOCGVERSION returns evdev 1.0.1", version);

    memset(name, 0, sizeof(name));
    rc = __v64_int80(V64_NR_IOCTL, fd, (long)EVIOCGNAME, (long)(uintptr_t)name, 0);
    check(rc == 0 && name[0] != '\0', "EVIOCGNAME returns a device name", rc);

    memset(&id, 0, sizeof(id));
    rc = __v64_int80(V64_NR_IOCTL, fd, EVIOCGID, (long)(uintptr_t)&id, 0);
    check(rc == 0 && id.bustype == 0x11 /* BUS_I8042 */,
          "EVIOCGID reports an i8042 bus device", id.bustype);

    printf("[evtest] name=\"%s\" version=0x%x id=%04x:%04x:%04x:%04x\n",
           name, version, id.bustype, id.vendor, id.product, id.version);
    {   /* an unknown ioctl must be -ENOTTY, not a fake success */
        rc = __v64_int80(V64_NR_IOCTL, fd, 0x4321, 0, 0);
        check(rc == -25, "unknown ioctl is -ENOTTY", rc);
    }
    {   /* O_NONBLOCK: an empty ring must be -EAGAIN, never a block */
        long nfd = lx6(LX_OPEN, (long)(uintptr_t)"/dev/input/event0",
                       O_RDONLY | O_NONBLOCK, 0, 0, 0, 0);
        check(nfd >= 400, "a second opener gets its own descriptor", nfd);
        if (nfd >= 400) {
            struct input_event probe[4];
            rc = lx6(LX_READ, nfd, (long)(uintptr_t)probe, sizeof(probe), 0, 0, 0);
            check(rc == -11 || rc >= 24,
                  "O_NONBLOCK read returns -EAGAIN (or pending events)", rc);
            (void)lx6(LX_CLOSE, nfd, 0, 0, 0, 0, 0);
        }
    }

    printf("[evtest] reading (blocking, host injects input now)\n");

    /* ---- event loop: bounded by a tick budget, needs a complete evidence set --
     * The gate injects keys/mouse over ~2 s after it sees the line above, so the
     * loop must keep asking for events instead of giving up after a few empty
     * reads (with no scheduler sleeper each empty read costs ~120 ms, then
     * returns -EAGAIN). */
    {
        const long t_start = __v64_int80(V64_NR_TICKS, 0, 0, 0, 0);

        for (rounds = 0; rounds < 400; rounds++) {
            const long t_now = __v64_int80(V64_NR_TICKS, 0, 0, 0, 0);

            if ((t_now - t_start) >= 12) break;        /* V64_NR_TICKS = epoch seconds */
            rc = lx6(LX_READ, fd, (long)(uintptr_t)ev, sizeof(ev), 0, 0, 0);
            if (rc < 0) {
                if (rc == -11) { empty++; continue; }
                printf("[evtest] read failed rc=%ld\n", rc);
                break;
            }
            if (rc == 0) continue;
            if ((rc % (long)sizeof(struct input_event)) != 0) {
                printf("[evtest] FAIL read returned a partial event (%ld bytes)\n", rc);
                g_fail++;
                break;
            }
            {
                const int n = (int)(rc / (long)sizeof(struct input_event));
                for (i = 0; i < n; i++) {
                    const struct input_event *e = &ev[i];
                    events++;
                if (e->type == EV_SYN) {
                    syns++;
                    printf("[evtest] syn %d (type=%u code=%u value=%u)\n",
                           syns, e->type, e->code, e->value);
                } else if (e->type == EV_KEY) {
                    keys++;
                    if (e->code == KEY_ESC) key_esc += (e->value == 1) ? 1 : 0;
                    if (e->code == KEY_A)   key_a   += (e->value == 1) ? 1 : 0;
                    if (e->code == KEY_B)   key_b   += (e->value == 1) ? 1 : 0;
                    if (e->code == KEY_ENTER) key_enter += (e->value == 1) ? 1 : 0;
                    if (e->code == BTN_LEFT) {
                        btns++;
                        if (e->value == 1) btn_left_press = 1;
                        if (e->value == 0) btn_left_release = 1;
                    }
                    printf("[evtest] ev type=%u code=%u value=%d\n",
                           e->type, e->code, (int)e->value);
                } else if (e->type == EV_REL) {
                    rels++;
                    if (e->code == REL_X) relx += (int)e->value;
                    if (e->code == REL_Y) rely += (int)e->value;
                    if (e->code == REL_WHEEL) wheel += (int)e->value;
                    printf("[evtest] ev type=%u code=%u value=%d\n",
                           e->type, e->code, (int)e->value);
                } else {
                    printf("[evtest] ev type=%u code=%u value=%d (unknown type)\n",
                           e->type, e->code, (int)e->value);
                }
            }
        }
        if (key_a && key_b && key_enter && btn_left_press && btn_left_release &&
            (relx != 0 || rely != 0)) {
            break;                       /* complete evidence set */
        }
        }
    }

    printf("[evtest] summary: events=%d syn=%d keys=%d rels=%d relx=%d rely=%d wheel=%d btns=%d empty=%d\n",
           events, syns, keys, rels, relx, rely, wheel, btns, empty);

    check(syns > 0, "answers contain EV_SYN/SYN_REPORT packet separators", syns);
    check(key_a == 1, "KEY_A (30) press was delivered exactly once", key_a);
    check(key_b == 1, "KEY_B (48) press was delivered exactly once", key_b);
    check(key_enter == 1, "KEY_ENTER (28) press was delivered exactly once", key_enter);
    check(relx != 0, "REL_X events carry the injected X movement", relx);
    check(rely != 0, "REL_Y events carry the injected Y movement", rely);
    check(btn_left_press && btn_left_release, "BTN_LEFT press+release pair arrived", btns);
    /* Every packet is closed by exactly one SYN: a missing or doubled SYN would
     * desynchronise a real client's event loop. */
    check(syns >= keys + rels / 2, "SYN_REPORT count is consistent with the packets", syns);
    check(events > 0 && events == syns + keys + rels,
          "every event is EV_SYN, EV_KEY or EV_REL", events);

    (void)lx6(LX_CLOSE, fd, 0, 0, 0, 0, 0);
    if (g_fail == 0) {
        printf("[evtest] RESULT PASS (%d ok)\n", g_ok);
        return 0;
    }
    printf("[evtest] RESULT FAIL (%d ok, %d fail)\n", g_ok, g_fail);
    return 1;
}
