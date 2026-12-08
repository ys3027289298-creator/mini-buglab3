/*
 * probe_sys_s390x.S —— s390x Linux raw syscall 包装。
 * C 调用约定：参数依次在 r2(fd)、r3(buf)、r4(len)，
 * 系统调用号放 r1，执行 svc 0，返回值在 r2。
 */
    .text
    .globl hdr_sys_write
    .type  hdr_sys_write, @function
hdr_sys_write:
    lghi   %r1, 4            /* __NR_write */
    svc    0
    br     %r14
    .size  hdr_sys_write, .-hdr_sys_write

    .globl hdr_sys_exit
    .type  hdr_sys_exit, @function
hdr_sys_exit:
    lghi   %r1, 1            /* __NR_exit */
    svc    0
    br     %r14              /* 内核不返回；兜底 */
    .size  hdr_sys_exit, .-hdr_sys_exit

    .section .note.GNU-stack,"",@progbits
