/* SutureKernel: the reusable kernel under SutureOS.
 *
 * Naming contract (v0.76):
 *   - SutureKernel = the kernel proper, with its OWN version number.  It can be
 *     built without any desktop, distribution shell or in-kernel application
 *     and still boots with its own console / terminal interface.
 *   - SutureOS     = the reference distribution built on that kernel; it has
 *     its own version (include/sutureos/version.h).
 *
 * Both build lines share the same startup flow and the same boot log: there is
 * no separate "SutureOS boot log" vs "SutureKernel boot log".  The banner shows
 * the distribution version and additionally the kernel version.
 */
#ifndef SUTUREOS_KERNEL_NAME_H
#define SUTUREOS_KERNEL_NAME_H

#include "version.h"   /* SUTUREOS_VERSION_STRINGIFY */

#define SUTUREKERNEL_NAME        "SutureKernel"
#define SUTUREKERNEL_DESCRIPTION "reusable x86_64 kernel with a built-in console"

/* SutureKernel has its own version line, independent from SutureOS releases.
 * Bump SUTUREKERNEL_VERSION_* when kernel ABI/behaviour changes independently
 * of a distribution release.  The string keeps the same SemVer shape. */
#define SUTUREKERNEL_VERSION_MAJOR 0
#define SUTUREKERNEL_VERSION_MINOR 77
#define SUTUREKERNEL_VERSION_PATCH 0
#define SUTUREKERNEL_VERSION_PRE   "alpha"

#define SUTUREKERNEL_VERSION \
    SUTUREOS_VERSION_STRINGIFY(SUTUREKERNEL_VERSION_MAJOR) "." \
    SUTUREOS_VERSION_STRINGIFY(SUTUREKERNEL_VERSION_MINOR) "." \
    SUTUREOS_VERSION_STRINGIFY(SUTUREKERNEL_VERSION_PATCH) "-" SUTUREKERNEL_VERSION_PRE

/* "SutureKernel 0.77.0-alpha" */
#define SUTUREKERNEL_BANNER SUTUREKERNEL_NAME " " SUTUREKERNEL_VERSION

#endif /* SUTUREOS_KERNEL_NAME_H */
