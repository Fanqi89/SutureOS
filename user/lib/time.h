/* time.h - 时间（Vimtu64 用户态 C 运行时）
 *
 * ★ 语义如实标注：本内核只有 **PIT tick（250Hz，启动以来计数）**，没有 RTC/epoch ——
 *   所以 time() 返回的是"启动以来的秒数"，不是 Unix 时间戳。内核也没有这之外的时钟号段
 *   （Linux 号段里的 clock_gettime(228) 内核有实现，但本轮 A2 不做 time() 之外的时间 API）。 */
#ifndef VIMTU64_TIME_H
#define VIMTU64_TIME_H

#include <sys/types.h>

#define VIMTU64_TICKS_HZ 250

/* 启动以来的秒数（整除 PIT tick / 250）。tloc 非空时同时写回。 */
time_t time(time_t* tloc);

/* ---- W4: POSIX clocks over the kernel's Linux numbers ----
 * The kernel's only clock source is the 100 Hz scheduler tick, so every clock
 * this runtime serves has 10 ms resolution (clock_getres reports exactly that,
 * not an idealised 1 ns). clock_nanosleep(230) is real; TIMER_ABSTIME is turned
 * into a relative delay inside the kernel (kernel/syscall/syscall_ext.c). */
#ifndef VIMTU64_TIMESPEC_DEFINED
#define VIMTU64_TIMESPEC_DEFINED
struct timespec {
    long tv_sec;
    long tv_nsec;
};
#endif

#define CLOCK_REALTIME           0
#define CLOCK_MONOTONIC          1
#define CLOCK_PROCESS_CPUTIME_ID 2
#define CLOCK_THREAD_CPUTIME_ID  3
#define CLOCK_MONOTONIC_RAW      4
#define CLOCK_REALTIME_COARSE    5
#define CLOCK_MONOTONIC_COARSE   6
#define CLOCK_BOOTTIME           7

#define TIMER_ABSTIME 1

int clock_gettime(int clk_id, struct timespec* tp);
int clock_getres(int clk_id, struct timespec* res);
int clock_nanosleep(int clk_id, int flags, const struct timespec* req,
                    struct timespec* rem);
int nanosleep(const struct timespec* req, struct timespec* rem);

#endif /* VIMTU64_TIME_H */
