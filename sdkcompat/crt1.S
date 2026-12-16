/*
 * program startup for armv7 executables on ios 5, which predates the lc_main entry point.
 * ld64 links this as crt1.3.1.o for deployment targets below ios 6.
 *
 * dyld jumps to start with sp pointing at the kernel's argument block:
 *   argc, argv[0..argc-1], null, envp[...], null, apple[...], null
 * it reads __program_vars to give libsystem the addresses of the globals below,
 * which this file also fills in itself so they are valid before main runs.
 */
    .syntax unified

    .section __DATA,__data
    .globl _NXArgc
    .globl _NXArgv
    .globl _environ
    .globl ___progname
    .p2align 2
_NXArgc:
    .long 0
_NXArgv:
    .long 0
_environ:
    .long 0
___progname:
    .long 0

    .section __DATA,__program_vars,regular,no_dead_strip
    .p2align 2
    .long __mh_execute_header
    .long _NXArgc
    .long _NXArgv
    .long _environ
    .long ___progname

    .text
    .arm
    .globl start
    .p2align 2
start:
    ldr     r0, [sp]                @ argc
    add     r1, sp, #4              @ argv
    add     r4, r0, #1
    add     r2, r1, r4, lsl #2      @ envp follows argv's null terminator
    mov     r3, r2
1:  ldr     r4, [r3], #4            @ apple follows envp's null terminator
    cmp     r4, #0
    bne     1b
    bic     sp, sp, #7              @ the abi wants an 8 byte aligned stack at calls
    mov     r5, r0
    mov     r6, r1
    mov     r7, r2
    mov     r8, r3
    ldr     r9, L_vars
L_pc:
    add     r9, pc, r9
    str     r5, [r9, #0]            @ NXArgc
    str     r6, [r9, #4]            @ NXArgv
    str     r7, [r9, #8]            @ environ
    ldr     r4, [r6]                @ progname is argv[0] after its last slash
    mov     r10, r4
2:  ldrb    r11, [r4], #1
    cmp     r11, #0
    beq     3f
    cmp     r11, #47
    moveq   r10, r4
    b       2b
3:  str     r10, [r9, #12]
    mov     r0, r5
    mov     r1, r6
    mov     r2, r7
    mov     r3, r8
    bl      _main
    bl      _exit
    trap

    .p2align 2
L_vars:
    .long _NXArgc - (L_pc + 8)

    .subsections_via_symbols
