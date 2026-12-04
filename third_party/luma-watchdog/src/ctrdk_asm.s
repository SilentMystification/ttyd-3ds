@   ctrdk-loader (GPLv3). Part of the modified Luma3DS build in third_party/luma-watchdog: MODIFIED VERSION, NOT the
@   original Luma3DS; do not report problems with it to the Luma3DS authors. See LICENSE-GPLv3.
@
@   ITCM stub of the Kernel9 idle loop hook. The hooked word pair becomes "ldr pc,[pc,#-4]" + the address of
@   ctrdkIdleStub. The stub keeps every register and the condition flags, calls ctrdkIdleC and continues in
@   ctrdkIdleTramp, which holds the two displaced words and the jump back (written at patch time, ctrdk_idle.h).

.syntax unified
.arm
.section .text.ctrdkidle, "ax", %progbits
.align 4

.global ctrdkIdleTramp
.type   ctrdkIdleTramp, %object
ctrdkIdleTramp:
    .space 32

.global ctrdkIdleStub
.type   ctrdkIdleStub, %function
ctrdkIdleStub:
    push {r0-r4, r12, lr}
    mrs r0, cpsr
    push {r0}                       @ flags
    mov r4, sp                      @ r4 is callee-saved in C: keeps the possibly unaligned sp over the call
    bic sp, sp, #7                  @ AAPCS: 8-byte aligned sp at the call
    bl ctrdkIdleC
    mov sp, r4
    pop {r0}
    msr cpsr_f, r0                  @ flags only: mode and IRQ bits stay as they are
    pop {r0-r4, r12, lr}
    ldr pc, ctrdkIdleTrampPtr       @ run the displaced words, then back into Kernel9
ctrdkIdleTrampPtr:
    .word ctrdkIdleTramp
