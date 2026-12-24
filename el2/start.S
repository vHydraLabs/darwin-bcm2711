/* EL2 entry, vectors and small assembly helpers for the Pi 4 (Cortex-A72). */
.section .text.boot, "ax"
.global _start
_start:
    b 1f
    .long 0
    .quad 0x80000, _image_size, 0, 0, 0, 0      /* arm64 Image header: text offset, size */
    .ascii "ARM\x64"
    .long 0
1:  mrs x19, mpidr_el1
    and x19, x19, #3
    cbz x19, 2f
9:  wfe                                          /* secondaries wait in the firmware's pen, not here */
    b 9b
2:  adrp x0, __bss_start
    add x0, x0, :lo12:__bss_start
    adrp x1, __bss_end
    add x1, x1, :lo12:__bss_end
3:  cmp x0, x1
    b.hs 4f
    stp xzr, xzr, [x0], #16
    b 3b
4:  adrp x0, _start                              /* drop stale cache lines over what was written uncached */
    dc ivac, x0
    add x0, x0, #64
    cmp x0, x1
    b.lo 4b + 4
    dsb sy
.global secondary_entry
secondary_entry:
    mrs x19, mpidr_el1
    and x19, x19, #3
    msr daifset, #15
    adrp x0, stacks
    add x0, x0, :lo12:stacks
    add x1, x19, #1
    add x0, x0, x1, lsl #15
    mov sp, x0
    adr x0, vectors
    msr vbar_el2, x0
    isb
    mov x0, x19
    bl el2_main
0:  b 0b

.global el2_mmu_on
el2_mmu_on:                                      /* x0 = ttbr, x1 = tcr, x2 = mair */
    msr mair_el2, x2
    msr tcr_el2, x1
    msr ttbr0_el2, x0
    dsb sy
    tlbi alle2
    tlbi vmalls12e1
    ic iallu
    dsb sy
    isb
    ldr x3, =0x30c5183d                          /* RES1 | I | SA | C | M */
    msr sctlr_el2, x3
    isb
    ret

.global enter_guest
enter_guest:                                     /* x0 = pc, x1 = guest x0 */
    msr elr_el2, x0
    mov x2, #0x3c5
    msr spsr_el2, x2
    mov x0, x1
    mov x1, xzr
    mov x2, xzr
    mov x3, xzr
    eret

.macro SAVE
    sub sp, sp, #272
    stp x0, x1, [sp, #0]
    stp x2, x3, [sp, #16]
    stp x4, x5, [sp, #32]
    stp x6, x7, [sp, #48]
    stp x8, x9, [sp, #64]
    stp x10, x11, [sp, #80]
    stp x12, x13, [sp, #96]
    stp x14, x15, [sp, #112]
    stp x16, x17, [sp, #128]
    stp x18, x19, [sp, #144]
    stp x20, x21, [sp, #160]
    stp x22, x23, [sp, #176]
    stp x24, x25, [sp, #192]
    stp x26, x27, [sp, #208]
    stp x28, x29, [sp, #224]
    mrs x0, elr_el2
    mrs x1, spsr_el2
    stp x30, x0, [sp, #240]
    str x1, [sp, #256]
    mov x0, sp
.endm
.global restore_and_eret
restore_and_eret:
    ldr x1, [sp, #256]
    ldp x30, x0, [sp, #240]
    msr spsr_el2, x1
    msr elr_el2, x0
    ldp x28, x29, [sp, #224]
    ldp x26, x27, [sp, #208]
    ldp x24, x25, [sp, #192]
    ldp x22, x23, [sp, #176]
    ldp x20, x21, [sp, #160]
    ldp x18, x19, [sp, #144]
    ldp x16, x17, [sp, #128]
    ldp x14, x15, [sp, #112]
    ldp x12, x13, [sp, #96]
    ldp x10, x11, [sp, #80]
    ldp x8, x9, [sp, #64]
    ldp x6, x7, [sp, #48]
    ldp x4, x5, [sp, #32]
    ldp x2, x3, [sp, #16]
    ldp x0, x1, [sp], #272
    eret

.section .text.vectors, "ax"
.balign 2048
vectors:
.macro V target
    .balign 128
    b \target
.endm
    V fatal0
    V fatal0
    V fatal0
    V fatal0
    V fatal0
    V fatal0
    V fatal0
    V fatal0
    V sync
    V irq
    V irq
    V serror
    V fatal0
    V fatal0
    V fatal0
    V fatal0
sync:   SAVE
    bl handle_sync
    b restore_and_eret
irq:    SAVE
    bl handle_irq
    b restore_and_eret
serror: SAVE
    bl handle_serror
    b restore_and_eret
fatal0: SAVE
    bl handle_fatal                              /* returns only for a guarded access */
    b restore_and_eret

/* One vector register to/from a 16-byte buffer: qget(n, buf), qput(n, buf) */
.global qget
qget: adr x2, 1f
    add x2, x2, x0, lsl #3
    br x2
1:  .irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    str q\n, [x1]
    ret
    .endr
.global qput
qput: adr x2, 1f
    add x2, x2, x0, lsl #3
    br x2
1:  .irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    ldr q\n, [x1]
    ret
    .endr

.section .bss.stacks, "aw", %nobits
.balign 4096
stacks: .skip 4 * 0x8000
