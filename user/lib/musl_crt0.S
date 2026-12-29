/* musl_crt0.S - Linux-style `_start` for a musl-linked ring-3 program (W4).
 *
 * Why this exists: musl ships its own arch/x86_64/crt1.s, which assumes the
 * kernel handed it a Linux process stack (argc/argv/envp/auxv already laid out).
 * SutureOS' blob loader does not: it copies the program to USERSPACE_VA, sets
 * RSP to the (cleared) stack top and jumps. The programs linked against the small
 * libc use user/lib/crt0.S, which calls main() directly; a musl program instead
 * needs __libc_start_main() *and* an auxiliary vector, because musl's startup reads
 * AT_PAGESZ / AT_RANDOM / AT_ENTRY / AT_UID... from it (musl-libc
 * src/env/__libc_start_main.c: __init_libc()).
 *
 * So this stub does what a kernel would: it builds a Linux-shaped initial stack -
 *
 *     [argc][argv[0..argc-1]][NULL][envp NULL][auxv pairs][AT_NULL]
 *
 * - and calls __libc_start_main(main, argc, argv, 0, 0, 0). It accepts either the
 * kernel's small frame ([rsp] = argc in 1..16, argv at rsp+8) or a zeroed stack
 * (argc = 1, argv = {"user64"}), exactly like user/lib/crt0.S documents.
 *
 * Auxv values are the honest ones for this kernel: no interpreter (AT_BASE = 0),
 * 4 KiB pages, uid/gid all 0 (ring 3 runs as root here), AT_SECURE = 0, and
 * AT_CLKTCK = 100 because the scheduler tick is 100 Hz.
 */
    .section .text.start,"ax",@progbits
    .globl _start
    .type  _start, @function
_start:
    /* ---- normalize argc/argv from the kernel frame ---------------------------- */
    movq    %rsp, %rbx                  /* old frame (kernel-provided) */
    movq    (%rbx), %rax                /* candidate argc */
    cmpq    $1, %rax
    jb      .Ldefaults
    cmpq    $16, %rax
    ja      .Ldefaults
    movq    %rax, %r12                  /* argc */
    leaq    8(%rbx), %r13               /* argv */
    jmp     .Lbuild

.Ldefaults:
    movq    $1, %r12
    /* argv must be a pointer to an ARRAY of char* ("user64", NULL) - pointing it at
     * the string itself makes musl load the characters 'u','s','e','r','6','4' as
     * a char* and fault at CR2=0x343672657375. That exact fault was the first musl
     * ring-3 run on this kernel: keep the array and the string separate. */
    leaq    musl_argv(%rip), %r13

.Lbuild:
    /* ---- new stack: 16-aligned, 640 bytes below the old one ------------------- */
    movq    %rsp, %r14
    andq    $-16, %r14
    subq    $640, %r14
    movq    %r14, %rsp

    movq    %r12, 0(%r14)               /* [0] = argc */

    xorq    %rcx, %rcx                  /* copy argv pointers */
1:  cmpq    %r12, %rcx
    jae     2f
    movq    (%r13,%rcx,8), %rdx
    movq    %rdx, 8(%r14,%rcx,8)
    incq    %rcx
    jmp     1b
2:
    leaq    8(%r14,%r12,8), %rdi        /* rdi = &argv[argc]  (argv terminator) */
    movq    $0, (%rdi)
    leaq    8(%rdi), %rdi               /* rdi = envp[0] = NULL (no environment) */
    movq    $0, (%rdi)
    leaq    8(%rdi), %rdi               /* rdi = auxv */

    /* AT_PHDR(3)=0, AT_PHENT(4)=56, AT_PHNUM(5)=0 (no program headers to walk) */
    movq    $3, %rax
    movq    %rax, 0(%rdi)
    movq    $0, 8(%rdi)
    movq    $4, %rax
    movq    %rax, 16(%rdi)
    movq    $56, 24(%rdi)
    movq    $5, %rax
    movq    %rax, 32(%rdi)
    movq    $0, 40(%rdi)
    /* AT_PAGESZ(6)=4096 */
    movq    $6, %rax
    movq    %rax, 48(%rdi)
    movq    $4096, 56(%rdi)
    /* AT_BASE(7)=0 (static: no interpreter) */
    movq    $7, %rax
    movq    %rax, 64(%rdi)
    movq    $0, 72(%rdi)
    /* AT_ENTRY(9)=&_start */
    movq    $9, %rax
    movq    %rax, 80(%rdi)
    leaq    _start(%rip), %rax
    movq    %rax, 88(%rdi)
    /* AT_UID(11)=AT_EUID(12)=AT_GID(13)=AT_EGID(14)=0 - pairwise equal, so musl
     * does not take its privilege-drop path (which needs /dev/null + poll). */
    movq    $11, %rax
    movq    %rax, 96(%rdi)
    movq    $0, 104(%rdi)
    movq    $12, %rax
    movq    %rax, 112(%rdi)
    movq    $0, 120(%rdi)
    movq    $13, %rax
    movq    %rax, 128(%rdi)
    movq    $0, 136(%rdi)
    movq    $14, %rax
    movq    %rax, 144(%rdi)
    movq    $0, 152(%rdi)
    /* AT_HWCAP(16)=0, AT_CLKTCK(17)=100 */
    movq    $16, %rax
    movq    %rax, 160(%rdi)
    movq    $0, 168(%rdi)
    movq    $17, %rax
    movq    %rax, 176(%rdi)
    movq    $100, 184(%rdi)
    /* AT_SECURE(23)=0 */
    movq    $23, %rax
    movq    %rax, 192(%rdi)
    movq    $0, 200(%rdi)
    /* AT_RANDOM(25)=16 readable bytes (musl's stack canary seed) */
    movq    $25, %rax
    movq    %rax, 208(%rdi)
    leaq    musl_random(%rip), %rax
    movq    %rax, 216(%rdi)
    /* AT_NULL(0)=0 */
    movq    $0, 224(%rdi)
    movq    $0, 232(%rdi)

    /* ---- __libc_start_main(main, argc, argv, 0, 0, 0) ------------------------ */
    leaq    main(%rip), %rdi
    movq    %r12, %rsi
    leaq    8(%r14), %rdx
    xorq    %rcx, %rcx
    xorq    %r8, %r8
    xorq    %r9, %r9
    /* SysV: rsp must be 16-byte aligned at the call so the callee sees
     * rsp%16==8 with the return address pushed. musl's __libc_start_main
     * and printf use movaps; without this the first movaps faulted at 0x0
     * (err=0x5) and muslhello exited 142 right after stage1 (v0.73). */
    andq    $-16, %rsp
    call    __libc_start_main

    /* musl's exit() never returns; if it somehow does, stop instead of running
     * off the end of the image. */
3:  hlt
    jmp     3b
    .size  _start, .-_start

    .section .rodata
musl_arg0:
    .asciz  "user64"
/* The argv ARRAY the kernel frame normally provides: one pointer plus the NULL
 * terminator. musl's __libc_start_main does argv+argc+1 to find envp, so this must
 * be an array of pointers, never the string itself. */
    .balign 8
musl_argv:
    .quad   musl_arg0
    .quad   0
/* Fixed 16 bytes: this kernel has no entropy source wired into the blob loader,
 * and a fixed seed is more honest than pretending to be random. */
    .balign 16
musl_random:
    .byte   0x53, 0x75, 0x74, 0x75, 0x72, 0x65, 0x4f, 0x53
    .byte   0x6d, 0x75, 0x73, 0x6c, 0x63, 0x72, 0x74, 0x30

    .section .note.GNU-stack,"",@progbits
