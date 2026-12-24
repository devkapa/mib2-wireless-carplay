@ Minimal ARM crt0 for QNX 6.5 userland (route C: clang + arm-none-eabi-ld).
@ Process entry: QNX passes argc/argv/envp on the stack, UNIX-style.
    .syntax unified
    .arm
    .global _start
    .type _start, %function
_start:
    mov   fp, #0
    mov   lr, #0
    ldr   r0, [sp]        @ argc
    add   r1, sp, #4      @ argv
    mov   r2, #0          @ envp (unused by our mains)
    bic   sp, sp, #7      @ force 8-byte alignment (kernel argv block not guaranteed aligned)
    sub   sp, sp, #8
    bl    main
    bl    exit            @ never returns
    b     .
    .size _start, .-_start
