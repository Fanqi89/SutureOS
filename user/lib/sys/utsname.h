/* sys/utsname.h - kernel/system identification (W4).
 *
 * Byte-exact Linux x86_64 `struct utsname`: six 65-byte NUL-terminated fields,
 * no padding. kernel/syscall/syscalls2.c fills sysname=SutureOS and
 * release=<this build's version string>.
 */
#ifndef VIMTU64_SYS_UTSNAME_H
#define VIMTU64_SYS_UTSNAME_H

struct utsname {
    char sysname[65];
    char nodename[65];
    char release[65];
    char version[65];
    char machine[65];
    char domainname[65];
};

int uname(struct utsname* u);

#endif /* VIMTU64_SYS_UTSNAME_H */
