/* SutureKernel: the reusable kernel under SutureOS.
 *
 * Naming contract:
 *   - SutureKernel = the kernel proper (can be built headless, without any
 *     desktop, shell or in-kernel application).
 *   - SutureOS     = the reference distribution that links the full desktop,
 *     terminal shell, in-kernel fallback runners and userland applications.
 *
 * The full SutureOS boot presentation is frozen and does not print this name;
 * the standalone core profile prints it in its banner.
 */
#ifndef SUTUREOS_KERNEL_NAME_H
#define SUTUREOS_KERNEL_NAME_H

#define SUTUREKERNEL_NAME        "SutureKernel"
#define SUTUREKERNEL_DESCRIPTION "reusable x86_64 kernel core of SutureOS"

#endif /* SUTUREOS_KERNEL_NAME_H */
