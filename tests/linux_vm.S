.global _start

.text
_start:
    // Expand and shrink the heap, then verify the released page is inaccessible.
    mov x25, #1
    mov x0, #0
    mov x8, #214                    // brk
    svc #0
    cbz x0, fail
    mov x19, x0
    add x20, x19, #83
    mov x0, x20
    svc #0
    cmp x0, x20
    b.ne fail
    strb wzr, [x19]
    add x0, x19, #0x800, lsl #12     // outside this process's memory window
    svc #0
    cmp x0, x20
    b.ne fail
    mov x0, x19
    svc #0
    cmp x0, x19
    b.ne fail
    mov x0, #1
    mov x1, x19
    mov x2, #1
    mov x8, #64                     // write
    svc #0
    cmn x0, #14                     // EFAULT
    b.ne fail

    // Request a writable private page and copy two ARM64 instructions into it.
    mov x25, #2
    mov x0, #0
    mov x1, #123
    mov x2, #3                      // PROT_READ | PROT_WRITE
    mov x3, #34                     // MAP_PRIVATE | MAP_ANONYMOUS
    mov x4, #-1
    mov x5, #0
    mov x8, #222                    // mmap
    svc #0
    cmp x0, #0
    b.le fail
    mov x19, x0
    adr x9, code
    ldr x10, [x9]
    str x10, [x19]

    // PROT_NONE disables syscall buffer access while preserving mapped bytes.
    mov x25, #3
    mov x0, x19
    mov x1, #123
    mov x2, #0
    mov x8, #226                    // mprotect
    svc #0
    cbnz x0, fail
    mov x0, #1
    mov x1, x19
    mov x2, #1
    mov x8, #64
    svc #0
    cmn x0, #14
    b.ne fail

    // Solin enforces W^X. RX must preserve and execute the bytes copied above.
    mov x25, #4
    mov x0, x19
    mov x1, #123
    mov x2, #7
    mov x8, #226
    svc #0
    cmn x0, #22                     // EINVAL
    b.ne fail
    mov x0, x19
    mov x1, #123
    mov x2, #5
    svc #0
    cbnz x0, fail
    blr x19
    cmp x0, #42
    b.ne fail

    // Fixed mappings may neither replace occupied pages with NOREPLACE nor
    // reach the kernel's privileged RAM.
    mov x25, #5
    mov x0, x19
    mov x1, #4096
    mov x2, #3
    mov x3, #0x100000               // MAP_FIXED_NOREPLACE
    add x3, x3, #34
    mov x4, #-1
    mov x5, #0
    mov x8, #222
    svc #0
    cmn x0, #17                     // EEXIST
    b.ne fail
    mov x0, #0x40080000
    mov x3, #50                     // MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS
    svc #0
    cmn x0, #12                     // ENOMEM
    b.ne fail

    // Unmap a sub-page length and remap the entire page with fresh zeroes.
    mov x25, #6
    mov x0, x19
    mov x1, #123
    mov x8, #215                    // munmap
    svc #0
    cbnz x0, fail
    mov x0, x19
    mov x1, #4096
    mov x2, #3
    mov x3, #0x100000
    add x3, x3, #34
    mov x4, #-1
    mov x5, #0
    mov x8, #222
    svc #0
    cmp x0, x19
    b.ne fail
    ldr x9, [x19]
    cbnz x9, fail

    // An unhinted allocation must reuse an unmapped hole below live mappings.
    mov x25, #8
    mov x0, #0
    mov x1, #4096
    mov x2, #3
    mov x3, #34
    mov x4, #-1
    mov x5, #0
    mov x8, #222
    svc #0
    cmp x0, x19
    b.le fail
    mov x0, x19
    mov x1, #4096
    mov x8, #215
    svc #0
    cbnz x0, fail
    mov x0, #0
    mov x1, #4096
    mov x2, #3
    mov x3, #34
    mov x4, #-1
    mov x5, #0
    mov x8, #222
    svc #0
    cmp x0, x19
    b.ne fail

    // Fork preserves all vector and FP status state. A scheduled child can
    // change that state without changing the state the parent resumes with.
    mov x25, #7
    movi v0.16b, #0x33
    movi v31.16b, #0x55
    mov x9, #0x400000
    msr fpcr, x9
    mov x9, #0x10
    msr fpsr, x9
    mov x0, #17                     // SIGCHLD
    mov x1, #0
    mov x8, #220                    // clone
    svc #0
    cmp x0, #0
    b.lt fail
    b.eq simd_child
    mov x19, x0
    sub sp, sp, #16
simd_wait:
    mov x0, x19
    mov x1, sp
    mov x2, #1                      // WNOHANG leaves the parent runnable
    mov x3, #0
    mov x8, #260                    // wait4
    svc #0
    cbz x0, simd_wait
    cmp x0, x19
    b.ne fail
    ldr w9, [sp]
    add sp, sp, #16
    cbnz w9, fail
    bl check_inherited_simd

    mov x0, #1
    adr x1, success
    mov x2, #success_end - success
    mov x8, #64
    svc #0
    mov x0, #0
    b finish

simd_child:
    bl check_inherited_simd
    movi v0.16b, #0xff
    movi v31.16b, #0
    mov x9, #0x800000
    msr fpcr, x9
    mov x9, #1
    msr fpsr, x9
    mov x8, #172                    // getpid
    svc #0
    mov x0, #-1
    mov x1, #0
    mov x2, #0x800000
    mov x3, #1
    bl check_simd
    mov x0, #0
    b finish

check_inherited_simd:
    mov x0, #0x3333333333333333
    mov x1, #0x5555555555555555
    mov x2, #0x400000
    mov x3, #0x10
check_simd:
    umov x9, v0.d[0]
    cmp x9, x0
    b.ne fail
    umov x9, v0.d[1]
    cmp x9, x0
    b.ne fail
    umov x9, v31.d[0]
    cmp x9, x1
    b.ne fail
    umov x9, v31.d[1]
    cmp x9, x1
    b.ne fail
    mrs x9, fpcr
    cmp x9, x2
    b.ne fail
    mrs x9, fpsr
    cmp x9, x3
    b.ne fail
    ret

fail:
    mov x0, x25
finish:
    mov x8, #94
    svc #0

.balign 8
code:
    mov x0, #42
    ret
success:
    .ascii "Linux memory mapping and SIMD checks passed.\n"
success_end:
