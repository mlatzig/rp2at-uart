/* pm_roundtrip.S - 80286 protected-mode round trip, run by test/unit/test_cpu_286_pm_prog.c.
 * Loaded at 0000:7C00 and entered in real mode (CS = 0). Not part of the build: the bytes are generated once with
 * GNU as/ld into pm_roundtrip.h (the generator is not part of this repository; the build itself needs no assembler).
 *
 * Path: LGDT/LIDT, LMSW (PE), far JMP into the protected mode, LTR; a word written and read back above 1 MB (needs
 * A20); IRET to ring 3; from ring 3 a CALL through a call gate to ring 0 and back (RETF to the outer level), INT 30h
 * to a ring-0 handler and back (IRET), a deliberate #GP (MOV ES with a DPL 0 selector) whose ring-0 handler logs the
 * error code and skips the instruction, a task switch by CALL to TSS2 and back by IRET (NT); finally "PM OK"
 * through a ring-3 video segment into the CGA text buffer at B8000 and a mark in `done`. Each step leaves a mark
 * (see the data at the end) that the test checks. */
    .code16
    .arch i286
    .text
    .globl _start
_start:
    cli
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %ss
    movw $0x7000, %sp
    lgdt gdtr
    lidt idtr
    movw $1, %ax
    lmsw %ax
    ljmp $0x08, $pm

pm:
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %ss
    movw $0x7000, %sp
    movw %ax, %es
    movw $0x30, %ax
    ltr %ax
    movw $0x48, %ax                 /* data segment at 100000 */
    movw %ax, %es
    movw $0x1234, %es:0
    movw %es:0, %ax
    movw %ax, res_hi
    pushw $0x2B                     /* to ring 3: SS, SP, FLAGS, CS, IP */
    pushw $0x6800
    pushf
    pushw $0x23
    pushw $ring3
    iret

ring3:
    movw $0x2B, %ax
    movw %ax, %ds
    lcall $0x43, $0                 /* call gate -> cg_handler (ring 0) */
    int $0x30                       /* -> int30_handler (ring 0) */
    movw $0x10, %ax
    movw %ax, %es                   /* #GP(0010): the handler skips these 2 bytes */
    lcall $0x3B, $0                 /* task switch to TSS2 */
    movw $0x1B, %ax                 /* video segment */
    movw %ax, %es
    movw $0x1F50, %es:0             /* "PM OK", white on blue */
    movw $0x1F4D, %es:2
    movw $0x1F20, %es:4
    movw $0x1F4F, %es:6
    movw $0x1F4B, %es:8
    movw $1, done
done_loop:
    jmp done_loop                   /* HLT is privileged at ring 3 */

cg_handler:
    movw $1, mark_cg                /* DS: still the ring-3 data segment (DPL 3) */
    lret

int30_handler:
    movw $1, mark_int
    iret

gp_handler:
    popw %ax                        /* error code */
    movw %ax, mark_gp
    movw %sp, %bp
    addw $2, (%bp)                  /* skip MOV ES,AX */
    iret

task2:
    movw $1, mark_task
    iret                            /* NT: back to task 1 */
    jmp task2

/* ---- data ---- */
gdtr:
    .word gdt_end - gdt - 1
    .word gdt
    .word 0
idtr:
    .word idt_end - idt - 1
    .word idt
    .word 0

    .macro desc base_lo, base_hi, limit, rights
    .word \limit
    .word \base_lo
    .byte \base_hi
    .byte \rights
    .word 0
    .endm
    .macro gate sel, off, rights
    .word \off
    .word \sel
    .byte 0
    .byte \rights
    .word 0
    .endm

gdt:
    .word 0, 0, 0, 0
    desc 0, 0, 0xFFFF, 0x9A         /* 08: code, ring 0 */
    desc 0, 0, 0xFFFF, 0x92         /* 10: data / stack, ring 0 */
    desc 0x8000, 0x0B, 0x0FFF, 0xF2 /* 18: CGA text buffer, DPL 3 */
    desc 0, 0, 0xFFFF, 0xFA         /* 20: code, ring 3 */
    desc 0, 0, 0xFFFF, 0xF2         /* 28: data / stack, ring 3 */
    desc tss1, 0, 0x002B, 0x81      /* 30: TSS of task 1 */
    desc tss2, 0, 0x002B, 0xE1      /* 38: TSS of task 2, DPL 3 */
    gate 0x08, cg_handler, 0xE4     /* 40: call gate, DPL 3 */
    desc 0, 0x10, 0xFFFF, 0xF2      /* 48: data at 100000, DPL 3 */
gdt_end:

idt:
    .fill 13 * 8, 1, 0
    gate 0x08, gp_handler, 0x86     /* 0D: #GP */
    .fill (0x30 - 14) * 8, 1, 0
    gate 0x08, int30_handler, 0xE6  /* 30: DPL 3 */
idt_end:

tss1:
    .word 0, 0x7000, 0x10           /* link, SP0, SS0 (ring-0 stack for the gates) */
    .fill 0x2C - 6, 1, 0
tss2:
    .word 0, 0, 0, 0, 0, 0, 0       /* link, SP0..SS2 */
    .word task2, 0x0002             /* IP, FLAGS */
    .word 0, 0, 0, 0, 0x6000, 0, 0, 0   /* AX CX DX BX SP BP SI DI */
    .word 0x10, 0x08, 0x10, 0x10, 0 /* ES CS SS DS LDT */

res_hi:    .word 0
mark_cg:   .word 0
mark_int:  .word 0
mark_gp:   .word 0
mark_task: .word 0
done:      .word 0
