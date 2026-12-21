/* pctest.S - PCTEST.COM, the DOS test program of RP2AT-UART (the AT/286 groups, no graphics and COM groups; usage
 * and checks: README.md).
 * GNU as (AT&T syntax, .code16), linked at 100h and copied out as a flat binary by CMakeLists.txt (host build).
 *
 * Usage: PCTEST [/G:<group>] [/E9] [/EXPECTFAIL] [/C]
 * Groups (in this order; /G: runs one): CPU BDA PIT PIC KBD CMOS A20 BIOS I15.
 * Output, one line per check: "PASS <id> <text>" or "FAIL <id> <text>: want <x> got <y>", at the end
 * "PCTEST DONE FAIL=<n>" (decimal); exit code = number of FAILs (at most 255). /E9: every output line goes to port
 * E9h as well, and at the very end "[exit <n>]" (n = FAILs, at most 255) - the host runner ends with that exit code.
 * /EXPECTFAIL: the result of BDA.3 is inverted (the counter-check of the ctests: one FAIL).
 * /C: booted from a hard disk C: - BDA.2 does not check the floppy bit, BIOS.3/BIOS.4 use drive 80h (unused here).
 *
 * The machine is an AT with a 286, CGA (text only), one floppy and no serial ports; there are no XT/8088/V20
 * checks.
 * Rules: only 8086 instructions (.arch i8086), never an 0Fh opcode for a detection (8088: POP CS); time limits only
 * against the PIT (channel 2 as a free-running time base, see tb_*) or the RTC, generous, never against loop counts.
 * A wait ends at its PIT time limit; the only other exit is the hang guard "PIT stalled" (STALL_POLLS polls in a row
 * without any change of the PIT count - impossible for a running PIT at any CPU speed), so a broken device cannot
 * hang the program and a fast CPU cannot cut a wait short.
 * Everything (code, texts, variables) lives in .text: the build copies only .text and stops if the object has data
 * in any other section (cmake/pctest_sections.cmake). Every group is one routine "grp_<name>" in the group table;
 * it saves and restores what it changes (vectors, IMRs, RTC and CMOS registers, port 61h, the 8042 command byte and
 * output port, port 92h, the A20 state, memory it borrows; channel 2 of the PIT ends in mode 3 with the BIOS beep count,
 * see tb_disarm). Buffers (BUF0-2) lie behind the program (prog_end), inside the 64 KB of the .COM segment. */
    .code16
    .arch i8086
    .text
    .globl _start

/* report formats (BL = got, BH = want) */
    .set F_HEX4, 0
    .set F_HEX2, 1
    .set F_DEC, 2
    .set F_STR, 3

/* CPU types (det_cpu; the machine is expected to be a 286, the others are only named in a FAIL line) */
    .set CPU_8088, 1
    .set CPU_V20, 2
    .set CPU_286, 3

    .set TB_100MS, 119318           /* PIT input clocks (1.193182 MHz) */
    .set STALL_POLLS, 10000         /* hang guard: polls without any PIT change (see the header) */
    .set TB_5MS, 5966
    .set TB_20MS, 23864
    .set TB_200MS, 238636
    .set TB_1100MS, 1312500

_start:
    cld
    movw %sp, %bp
    inb $0x61, %al
    movb %al, port61_saved
    call parse_args
    jc .Largs_bad
    call detect_cpu
    call print_header
    call tb_arm

    movw $groups, %si
.Lgroup_loop:
    movw (%si), %di                 /* group name (asciz) */
    orw %di, %di
    jz .Lgroups_done
    cmpb $0, sel_group
    je .Lrun_group
    push %si
    movw %di, %si
    movw $sel_group, %di
    call streq
    pop %si
    jne .Lnext_group
.Lrun_group:
    movb $1, group_ran
    push %si
    call *2(%si)
    pop %si
.Lnext_group:
    addw $4, %si
    jmp .Lgroup_loop
.Lgroups_done:
    cmpb $0, group_ran
    jne .Ldone
    movw $s_bad_group, %si
    movw $s_groups, %dx
    movw $sel_group, %ax
    movw $(F_STR << 8) | F_STR, %bx
    stc
    call report
    jmp .Ldone

.Largs_bad:
    movw $s_args, %si
    movw $s_usage, %dx
    movw $arg_bad, %ax
    movw $(F_STR << 8) | F_STR, %bx
    stc
    call report

.Ldone:
    call tb_disarm
    movw $s_done, %si
    call puts
    movw fails, %ax
    call put_dec
    call crlf
    movw fails, %ax
    orb %ah, %ah
    jz 1f
    movw $255, %ax
1:  cmpb $0, opt_e9                 /* /E9: "[exit <n>]" ends the host runner / test build with n */
    je 2f
    movb $0, out_tty                /* to E9h only */
    movw $s_exit_open, %si
    call puts
    call put_dec
    movw $s_exit_close, %si
    call puts
2:  movb $0x4C, %ah
    int $0x21

/* ======================================================================================================== groups */

    .p2align 1
groups:
    .word g_cpu, grp_cpu
    .word g_bda, grp_bda
    .word g_pit, grp_pit
    .word g_pic, grp_pic
    .word g_kbd, grp_kbd
    .word g_cmos, grp_cmos
    .word g_a20, grp_a20
    .word g_bios, grp_bios
    .word g_i15, grp_i15
    .word 0, 0

g_cpu: .asciz "CPU"
g_bda: .asciz "BDA"
g_pit: .asciz "PIT"
g_pic: .asciz "PIC"
g_kbd: .asciz "KBD"
g_cmos: .asciz "CMOS"
g_a20: .asciz "A20"
g_bios: .asciz "BIOS"
g_i15: .asciz "I15"

/* ----------------------------------------------------------------------------------------------------------- CPU */
/* detect_cpu: det_cpu, cpu_flags (bits 12-15 after POPF 0000h | after POPF F000h >> 8: F0F0h on 8088/V20, 0000h on
 * the 286 in real mode), cpu_pushsp (SP before PUSH SP - pushed value: 2 on 8088/V20, 0 on the 286), cpu_aad (AL of
 * AAD 16 on AX = 0102h: 12h when the operand is used as the base - 8088, 286 -, 0Ch on the V20, which always takes
 * base 10). The machine is expected to be a 286; the other types are only told apart for the FAIL line of CPU.4. */
detect_cpu:
    pushf
    xorw %ax, %ax
    push %ax
    popf
    pushf
    pop %ax
    andw $0xF000, %ax
    movw %ax, %bx
    movw $0xF000, %ax
    push %ax
    popf
    pushf
    pop %ax
    andw $0xF000, %ax
    movb %ah, %bl
    popf
    movw %bx, cpu_flags

    movw %sp, %ax
    push %sp
    pop %bx
    subw %bx, %ax
    movw %ax, cpu_pushsp

    movw $0x0102, %ax
    .byte 0xD5, 0x10                /* AAD 16 (written as bytes: as only knows AAD with base 10) */
    movb %al, cpu_aad

    movb $CPU_286, %al
    cmpw $0, cpu_flags
    je 1f
    movb $CPU_V20, %al
    cmpb $0x0C, cpu_aad
    je 1f
    movb $CPU_8088, %al
1:  movb %al, det_cpu
    ret

grp_cpu:
    /* CPU.1: flag bits 12-15 (286 real mode: stuck at 0) */
    xorw %dx, %dx
    movw cpu_flags, %ax
    movw $s_cpu1, %si
    movw $(F_HEX4 << 8) | F_HEX4, %bx
    call check_eq
    /* CPU.2: PUSH SP (286: pushes the value before the decrement) */
    xorw %dx, %dx
    movw cpu_pushsp, %ax
    movw $s_cpu2, %si
    movw $(F_DEC << 8) | F_DEC, %bx
    call check_eq
    /* CPU.3: AAD 16 (286: the operand is the base) */
    movw $0x12, %dx
    xorw %ax, %ax
    movb cpu_aad, %al
    movw $s_cpu3, %si
    movw $(F_HEX2 << 8) | F_HEX2, %bx
    call check_eq
    /* CPU.4: the detected type is the 286 */
    movb det_cpu, %al
    call cpu_name
    movw $s_286, %dx
    movw $s_cpu4, %si
    movw $(F_STR << 8) | F_STR, %bx
    jmp check_eq                    /* same name string <=> same type */

/* cpu_name: AL = CPU type -> AX = name string */
cpu_name:
    movw $s_8088, %bx
    cmpb $CPU_8088, %al
    je 1f
    movw $s_v20, %bx
    cmpb $CPU_V20, %al
    je 1f
    movw $s_286, %bx
1:  movw %bx, %ax
    ret

/* ----------------------------------------------------------------------------------------------------------- BDA */
grp_bda:
    push %es
    movw $0x40, %ax
    movw %ax, %es
    /* BDA.1: INT 11h = equipment word 40:10h */
    int $0x11
    movw %es:0x10, %dx
    movw $s_bda1, %si
    movw $(F_HEX4 << 8) | F_HEX4, %bx
    call check_eq
    /* BDA.2: equipment bits: floppy present (0), no FPU (1), CGA 80x25 colour (5:4 = 10b), no serial ports (11:9 = 0) */
    movw %es:0x10, %ax
    andw $0x0E33, %ax
    movw $0x0021, %dx
    cmpb $0, opt_c                  /* /C: no floppy needed - bit 0 is not checked */
    je 1f
    andw $0x0E32, %ax
    movw $0x0020, %dx
1:  movw $s_bda2, %si
    movw $(F_HEX4 << 8) | F_HEX4, %bx
    call check_eq
    /* BDA.3: 40:13h = 640 KB */
    movw %es:0x13, %ax
    movw $640, %dx
    movw $s_bda3, %si
    movw $(F_DEC << 8) | F_DEC, %bx
    call check_eq
    /* BDA.4: INT 12h = 640 KB */
    int $0x12
    movw $640, %dx
    movw $s_bda4, %si
    movw $(F_DEC << 8) | F_DEC, %bx
    call check_eq
    /* BDA.5..7: vectors 08h, 09h, 13h in the ROM segment F000h or, hooked by DOS (FreeDOS: 08h/09h, MS-DOS: 13h),
     * in DOS: 0060h (above the BDA/DOS data area) up to below our PSP; BDA.8: 1Ah (no DOS hooks it) strictly F000h */
    xorw %ax, %ax
    movw %ax, %es
    movw %es:(0x08 * 4 + 2), %ax
    movw $s_bda5, %si
    call check_f000
    movw %es:(0x09 * 4 + 2), %ax
    movw $s_bda6, %si
    call check_f000
    movw %es:(0x13 * 4 + 2), %ax
    movw $s_bda7, %si
    call check_f000
    movw %es:(0x1A * 4 + 2), %ax
    movw $s_bda8, %si
    movw $0xF000, %dx
    movw $(F_HEX4 << 8) | F_HEX4, %bx
    call check_eq
    pop %es
    ret

check_f000:
    movw $s_rom_or_dos, %dx
    movw $(F_STR << 8) | F_HEX4, %bx
    cmpw $0xF000, %ax
    je 1f
    cmpw $0x0060, %ax
    jb 2f
    push %cs
    pop %cx
    cmpw %cx, %ax
    jae 2f
1:  clc
    jmp report
2:  stc
    jmp report

/* ----------------------------------------------------------------------------------------------------------- PIT */
grp_pit:
    /* PIT.1: channel 0 counts down (two latched reads, interrupts off) */
    cli
    call ch0_read
    movw %ax, %cx
    movw $20, %bx
1:  decw %bx
    jnz 1b
    call ch0_read
    sti
    subw %ax, %cx                   /* earlier - later, modulo 65536 (BIOS count 0 = 65536 wraps cleanly) */
    movw %cx, %ax
    movw $s_pit1, %si
    movw $s_range_1_7fff, %dx
    call check_1_7fff
    /* PIT.2: a latched count holds (latch, wait 2400 clocks = 2 ms of the time base, read; then a new latch) */
    cli
    movb $0x00, %al                 /* latch channel 0 */
    outb %al, $0x43
    call tb_mark
    movw $2400, %ax
    call tb_wait_short
    inb $0x40, %al
    movb %al, %cl
    inb $0x40, %al
    movb %al, %ch
    call ch0_read
    sti
    subw %ax, %cx
    movw %cx, %ax
    movw $s_pit2, %si
    movw $s_range_1000_7fff, %dx
    cmpw $1000, %ax
    jb .Lpit2_fail
    cmpw $0x8000, %ax
    jae .Lpit2_fail
    clc
    jmp 1f
.Lpit2_fail:
    stc
1:  movw $(F_STR << 8) | F_HEX4, %bx
    call report

    /* PIT.3..5: channel 2 over port 61h (gate, bit 0) and its output (61h bit 5); the time base
     * (channel 2) is re-armed afterwards, ch0_wait is the reference meanwhile */
    cli
    inb $0x61, %al
    andb $0xFC, %al                 /* gate off, speaker data off */
    outb %al, $0x61
    movb $0xB0, %al                 /* channel 2, lo/hi, mode 0, binary */
    outb %al, $0x43
    call out2_read                  /* PIT.3: OUT low after the mode 0 control word */
    xorw %dx, %dx
    movw $s_pit3, %si
    movw $(F_DEC << 8) | F_DEC, %bx
    call check_eq_cli
    movw $500, %ax                  /* count 500 with the gate low */
    outb %al, $0x42
    movb %ah, %al
    outb %al, $0x42
    movw $2400, %ax                 /* >= 1 ms (2 ms here; mode 3 counts by 2 on real chips) */
    call ch0_wait
    movb $0x80, %al                 /* PIT.4: latch channel 2: still 500 */
    outb %al, $0x43
    inb $0x42, %al
    movb %al, %cl
    inb $0x42, %al
    movb %al, %ch
    movw %cx, %ax
    movw $500, %dx
    movw $s_pit4, %si
    movw $(F_DEC << 8) | F_DEC, %bx
    call check_eq_cli
    inb $0x61, %al                  /* PIT.5: gate on -> OUT high after 500 clocks; checked within about 10 ms */
    orb $0x01, %al
    outb %al, $0x61
    call c0_mark
.Lpit5_poll:
    call out2_read
    orw %ax, %ax
    jnz .Lpit5_seen
    call c0_poll
    jc .Lpit5_seen
    cmpw $12000, %ax
    jb .Lpit5_poll
.Lpit5_seen:
    movw $1, %dx
    movw $s_pit5, %si
    movw $(F_DEC << 8) | F_DEC, %bx
    call check_eq_cli

    /* PIT.6: mode 3 (square wave), count 1193 (1 ms period): OUT2 toggles every half period - 6..40 changes within
     * 12000 clocks of channel 0 (10 ms; 5 ms on real chips, whose mode 3 counts by 2) */
    movb $0xB6, %al                 /* channel 2, lo/hi, mode 3, binary */
    movw $1193, %dx
    call ch2_start
    call c0_mark
    call out2_read
    movb %al, %bl                   /* last OUT2 */
    xorw %di, %di                   /* changes */
.Lpit6_poll:
    call out2_read
    cmpb %bl, %al
    je 1f
    incw %di
    movb %al, %bl
1:  call c0_poll
    jc .Lpit6_end
    cmpw $12000, %ax
    jb .Lpit6_poll
.Lpit6_end:
    sti
    movw %di, %ax
    movw $s_range_6_40, %dx
    movw $(F_STR << 8) | F_DEC, %bx
    movw $s_pit6, %si
    cmpw $6, %ax
    jb 1f
    cmpw $40, %ax
    ja 1f
    clc
    jmp 2f
1:  stc
2:  call report

    /* PIT.7/8: mode 2 (rate generator), count 1193: the latched count never exceeds 1193 (it reloads at the end of
     * the period instead of running on below 0 into FFFFh as mode 0 would) and reloads are seen (the count goes up),
     * at least 2 within 6000 clocks of channel 0 (5 ms; 2.5 ms on real chips) */
    cli
    movb $0xB4, %al                 /* channel 2, lo/hi, mode 2, binary */
    movw $1193, %dx
    call ch2_start
    movw $100, %ax                  /* the gate edge loads the count on the next clock */
    call ch0_wait
    call tb_read
    movw %ax, m2_prev
    movw %ax, m2_max
    movw $0, m2_reloads
    call c0_mark
.Lpit7_poll:
    call tb_read                    /* latched channel 2 count */
    cmpw m2_max, %ax
    jbe 1f
    movw %ax, m2_max
1:  cmpw m2_prev, %ax
    jbe 2f
    incw m2_reloads
2:  movw %ax, m2_prev
    call c0_poll
    jc .Lpit7_end
    cmpw $6000, %ax
    jb .Lpit7_poll
.Lpit7_end:
    sti
    movw m2_max, %ax
    movw $s_range_1_1193, %dx
    movw $(F_STR << 8) | F_DEC, %bx
    movw $s_pit7, %si
    orw %ax, %ax
    jz 1f
    cmpw $1193, %ax
    ja 1f
    clc
    jmp 2f
1:  stc
2:  call report
    movw m2_reloads, %ax
    movw $s_at_least_2, %dx
    movw $s_pit8, %si
    cmpw $2, %ax
    jb 1f
    clc
    jmp 2f
1:  stc
2:  call report
    call tb_arm                     /* the time base again (channel 2 mode 0) */
    ret

/* ch2_start: channel 2 with the gate off (61h bit 0 = 0, speaker data off): control word AL, count DX, then the gate
 * on (the rising edge starts modes 1-3) */
ch2_start:
    push %ax
    inb $0x61, %al
    andb $0xFC, %al
    outb %al, $0x61
    pop %ax
    outb %al, $0x43
    movb %dl, %al
    outb %al, $0x42
    movb %dh, %al
    outb %al, $0x42
    inb $0x61, %al
    orb $0x01, %al
    outb %al, $0x61
    ret

/* check_1_7fff: AX in 1..7FFFh -> PASS (DX = want string, SI = text) */
check_1_7fff:
    movw $(F_STR << 8) | F_HEX4, %bx
    orw %ax, %ax
    jz 1f
    cmpw $0x8000, %ax
    jae 1f
    clc
    jmp report
1:  stc
    jmp report

/* check_eq_cli: check_eq while interrupts are off (DOS output runs with interrupts on; restores IF = 0) */
check_eq_cli:
    sti
    call check_eq
    cli
    ret

/* out2_read: AX = PIT channel 2 output (0/1): port 61h bit 5 */
out2_read:
    inb $0x61, %al
    movb $5, %cl
    shrb %cl, %al
    andw $0x0001, %ax
    ret

/* ch0_read: AX = latched count of channel 0 */
ch0_read:
    movb $0x00, %al
    outb %al, $0x43
    inb $0x40, %al
    movb %al, %ah
    inb $0x40, %al
    xchgb %al, %ah
    ret

/* c0_mark starts a measurement on channel 0 (the BIOS timer, mode 3 with count 0: counts by 1 per clock here, by 2
 * on real chips); c0_poll -> AX = clocks since c0_mark (saturating at FFFFh; polls less than 27 ms apart), CF = 1
 * if the count stood still for STALL_POLLS polls (hang guard). Keep all other registers. */
c0_mark:
    push %ax
    call ch0_read
    movw %ax, c0_prev
    movw $0, c0_el
    movw $0, c0_stall
    pop %ax
    ret

c0_poll:
    push %dx
    call ch0_read
    movw c0_prev, %dx
    movw %ax, c0_prev
    subw %ax, %dx
    jnz 1f
    incw c0_stall
    jmp 2f
1:  movw $0, c0_stall
    addw %dx, c0_el
    jnc 2f
    movw $0xFFFF, c0_el
2:  movw c0_el, %ax
    pop %dx
    cmpw $STALL_POLLS, c0_stall
    cmc
    ret

/* ch0_wait: waits AX clocks of channel 0 (or until the PIT stalls); keeps IF and all registers but AX */
ch0_wait:
    push %bx
    movw %ax, %bx
    call c0_mark
1:  call c0_poll
    jc 2f
    cmpw %bx, %ax
    jb 1b
2:  pop %bx
    ret

/* ----------------------------------------------------------------------------------------------------------- PIC */
grp_pic:
    /* PIC.1: master IMR write/read (A5h, 5Ah); PIC.2: restored */
    movw $0x21, %dx
    movw $s_pic1, %si
    movw $s_pic2, %di
    call imr_check
    /* PIC.3: IRQ 0 comes within 100 ms after STI; PIC.4: it repeats (EOI by the handler); PIC.5: ISR bit 0 */
    movb $0x08, %al
    movw $irq0_hook, %dx
    movw $old08, %di
    call hook
    cli
    movw $0, irq0_count
    movb $0, isr_in
    movb $0xFF, isr_after
    call tb_mark
    sti
    movw $1, %ax
    call wait_irq0
    movw %ax, %cx
    movw $s_pic3, %si
    movw $s_tb100, %dx
    movw $(F_STR << 8) | F_STR, %bx
    movw $s_none, %ax
    jcxz 1f
    clc
    jmp 2f
1:  stc
2:  call report
    cli
    call tb_mark
    movw $0, irq0_count
    sti
    movw $3, %ax                    /* 3 IRQs take at most 2 periods (110 ms) + the first: within 300 ms */
    call wait_irq0_300
    movw $3, %dx
    movw $s_pic4, %si
    movw $(F_DEC << 8) | F_DEC, %bx
    cmpw %dx, %ax
    jae 1f
    stc
    jmp 2f
1:  movw %dx, %ax
    clc
2:  call report
    cli
    xorw %ax, %ax
    movb isr_in, %al
    andb $1, %al
    movb $4, %cl
    shlb %cl, %al
    movb isr_after, %ah
    andb $1, %ah
    orb %ah, %al
    xorb %ah, %ah
    sti
    movw $0x10, %dx
    movw $s_pic5, %si
    movw $(F_HEX2 << 8) | F_HEX2, %bx
    call check_eq
    movb $0x08, %al
    movw $old08, %di
    call unhook

    /* PIC.6: slave IMR write/read; PIC.7: restored */
    movw $0xA1, %dx
    movw $s_pic6, %si
    movw $s_pic7, %di
    call imr_check
    /* PIC.8: IRQ 8 (RTC periodic interrupt, 1024 Hz) arrives as INT 70h, twice within 100 ms; PIC.9: register C
     * showed PF in the handler. RTC registers A/B, both IMRs and the vector are restored. */
    movb $0x70, %al
    movw $irq8_hook, %dx
    movw $old70, %di
    call hook
    cli
    inb $0x21, %al
    movb %al, imr_saved
    inb $0xA1, %al
    movb %al, imr2_saved
    movb $0x0A, %al
    outb %al, $0x70
    inb $0x71, %al
    movb %al, rtc_a_saved
    movb $0x0B, %al
    outb %al, $0x70
    inb $0x71, %al
    movb %al, rtc_b_saved
    movw $0, irq8_count
    movb $0, rtc_c_seen
    movb $0x0A, %al                 /* rate 6: 1024 Hz */
    outb %al, $0x70
    movb rtc_a_saved, %al
    andb $0xF0, %al
    orb $0x06, %al
    outb %al, $0x71
    movb $0x0C, %al                 /* clear pending flags */
    outb %al, $0x70
    inb $0x71, %al
    movb $0x0B, %al                 /* PIE on */
    outb %al, $0x70
    movb rtc_b_saved, %al
    orb $0x40, %al
    outb %al, $0x71
    inb $0xA1, %al                  /* unmask IRQ 8 and the cascade IRQ 2 */
    andb $0xFE, %al
    outb %al, $0xA1
    inb $0x21, %al
    andb $0xFB, %al
    outb %al, $0x21
    call tb_mark
    sti
.Lirq8_poll:
    cmpw $2, irq8_count
    jae .Lirq8_end
    call tb_poll
    jc .Lirq8_end
    cmpw $(TB_100MS >> 16), %dx
    ja .Lirq8_end
    jb .Lirq8_poll
    cmpw $(TB_100MS & 0xFFFF), %ax
    jb .Lirq8_poll
.Lirq8_end:
    cli
    movb $0x0B, %al
    outb %al, $0x70
    movb rtc_b_saved, %al
    outb %al, $0x71
    movb $0x0A, %al
    outb %al, $0x70
    movb rtc_a_saved, %al
    outb %al, $0x71
    movb $0x0C, %al
    outb %al, $0x70
    inb $0x71, %al
    movb $0x0D, %al                 /* port 70h is write-only: index left on register D (read-only), NMI enabled */
    outb %al, $0x70                 /* (bit 7 = 0) - the state after the POST */
    movb imr2_saved, %al
    outb %al, $0xA1
    movb imr_saved, %al
    outb %al, $0x21
    sti
    movb $0x70, %al
    movw $old70, %di
    call unhook
    movw irq8_count, %ax
    movw $2, %dx
    movw $s_pic8, %si
    movw $(F_DEC << 8) | F_DEC, %bx
    cmpw %dx, %ax
    jae 1f
    stc
    jmp 2f
1:  movw %dx, %ax
    clc
2:  call report
    xorw %ax, %ax
    movb rtc_c_seen, %al
    andb $0x40, %al
    movw $0x40, %dx
    movw $s_pic9, %si
    movw $(F_HEX2 << 8) | F_HEX2, %bx
    call check_eq
    ret

/* imr_check: DX = IMR port; SI = text of the write/read check, DI = text of the restore check */
imr_check:
    push %di
    cli
    inb %dx, %al
    movb %al, imr_saved
    movb $0xA5, %al
    outb %al, %dx
    inb %dx, %al
    movb %al, %ah
    movb $0x5A, %al
    outb %al, %dx
    inb %dx, %al
    movw %ax, %cx
    movb imr_saved, %al
    outb %al, %dx
    inb %dx, %al
    sti
    movb %al, imr_read
    movw %cx, %ax
    push %dx
    movw $0xA55A, %dx
    movw $(F_HEX4 << 8) | F_HEX4, %bx
    call check_eq
    pop %dx
    pop %si
    xorw %ax, %ax
    movb imr_read, %al
    xorw %dx, %dx
    movb imr_saved, %dl
    movw $(F_HEX2 << 8) | F_HEX2, %bx
    jmp check_eq

/* wait_irq0: waits until irq0_count >= AX or 100 ms (time base) passed -> AX = irq0_count;
 * wait_irq0_300: the same with 300 ms */
wait_irq0:
    movw $(TB_100MS & 0xFFFF), %bx
    movw $(TB_100MS >> 16), %cx
    jmp 1f
wait_irq0_300:
    movw $((3 * TB_100MS) & 0xFFFF), %bx
    movw $((3 * TB_100MS) >> 16), %cx
1:  movw %ax, wait_target
    movw %bx, wait_lo
    movw %cx, wait_hi
2:  movw irq0_count, %ax
    cmpw wait_target, %ax
    jae 4f
    call tb_poll
    jc 4f
    cmpw wait_hi, %dx
    ja 4f
    jb 2b
    cmpw wait_lo, %ax
    jb 2b
4:  movw irq0_count, %ax
    ret

/* IRQ 0 hook: ISR (bit 0 = IRQ 0 in service) before the old handler and after its EOI, then counts */
irq0_hook:
    push %ax
    movb $0x0B, %al                 /* OCW3: read ISR */
    outb %al, $0x20
    inb $0x20, %al
    movb %al, %cs:isr_in
    movb $0x0A, %al                 /* back to IRR */
    outb %al, $0x20
    pop %ax
    pushf
    lcall *%cs:old08
    push %ax
    movb $0x0B, %al
    outb %al, $0x20
    inb $0x20, %al
    movb %al, %cs:isr_after
    movb $0x0A, %al
    outb %al, $0x20
    incw %cs:irq0_count
    pop %ax
    iret

/* IRQ 8 hook: reads RTC register C (clears the request, PF noted), EOI to slave and master, counts */
irq8_hook:
    push %ax
    movb $0x0C, %al
    outb %al, $0x70
    inb $0x71, %al
    orb %al, %cs:rtc_c_seen
    movb $0x20, %al
    outb %al, $0xA0
    outb %al, $0x20
    incw %cs:irq8_count
    pop %ax
    iret

/* hook: AL = vector, DX = new handler (CS), DI = 4 bytes for the old vector; unhook: AL = vector, DI = old vector */
hook:
    push %es
    push %bx
    push %ax
    movb $0x35, %ah
    int $0x21
    movw %bx, (%di)
    movw %es, 2(%di)
    pop %ax
    movb $0x25, %ah
    int $0x21                       /* DS:DX (DS = CS) */
    pop %bx
    pop %es
    ret

unhook:
    push %ds
    movw (%di), %dx
    movw 2(%di), %ds
    movb $0x25, %ah
    int $0x21
    pop %ds
    ret

/* ----------------------------------------------------------------------------------------------------------- KBD */
/* KBD.2-6 (there is no KBD.1, the id of an XT check): the 8042 and the keyboard behind it, polled with IRQ 1 masked
 * (and the output buffer read empty before every command), so INT 09h sees none of the replies; the command byte is written back unchanged. The MF2 ID 83h arrives as 41h while the 8042
 * translates (command byte bit 6), as on a real AT. */
grp_kbd:
    call irq1_mask
    call kbc_flush
    movb $0x20, %al                 /* read the command byte */
    call kbc_cmd
    call kbc_read
    movw %ax, kb_cmd1
    movb $0xAA, %al                 /* controller self-test */
    call kbc_cmd
    call kbc_read
    movw %ax, kb_self
    movw $0xFFFF, kb_cmd2
    cmpw $0xFF, kb_cmd1
    ja 1f                           /* no command byte: nothing to write back */
    movb $0x60, %al                 /* write it back unchanged, read it again */
    call kbc_cmd
    movb kb_cmd1, %al
    call kbc_data
    movb $0x20, %al
    call kbc_cmd
    call kbc_read
    movw %ax, kb_cmd2
    testb $0x10, kb_cmd1
    jnz 1f
    movb $0xAE, %al                 /* keyboard interface on (a real 8042 may leave it off after its self-test) */
    call kbc_cmd
1:  call kbc_flush
    movb $0xEE, %al                 /* keyboard: echo */
    call kbc_data
    call kbc_read
    movw %ax, kb_echo
    call kbc_flush
    movb $0xF2, %al                 /* keyboard: identify */
    call kbc_data
    call kbc_read
    movw %ax, kb_ack
    call kbc_read
    movb %al, kb_id + 1
    call kbc_read
    movb %al, kb_id
    call kbc_flush
    call irq1_restore

    movw kb_self, %ax               /* KBD.2 */
    movw $0x55, %dx
    movw $s_kbd2, %si
    movw $(F_HEX4 << 8) | F_HEX4, %bx
    call check_eq
    movw kb_cmd2, %ax               /* KBD.3 */
    movw kb_cmd1, %dx
    movw $s_kbd3, %si
    cmpw $0xFF, %dx
    jbe 1f
    movw %dx, %ax
    movw $s_kbd_byte, %dx
    movw $(F_STR << 8) | F_HEX4, %bx
    stc
    call report
    jmp 2f
1:  call check_eq
2:  movw kb_echo, %ax               /* KBD.4 */
    movw $0xEE, %dx
    movw $s_kbd4, %si
    call check_eq
    movw kb_ack, %ax                /* KBD.5 */
    movw $0xFA, %dx
    movw $s_kbd5, %si
    call check_eq
    movw kb_id, %ax                 /* KBD.6: AB41h with translation (command byte bit 6), AB83h without */
    movw $0xAB41, %dx
    testb $0x40, kb_cmd1
    jnz 3f
    movw $0xAB83, %dx
3:
    movw $s_kbd6, %si
    jmp check_eq

/* irq1_mask: masks IRQ 1 in the master IMR (the old bit in kb_imr); irq1_restore: IRQ 1 mask bit as before. Both keep
 * all registers and IF. */
irq1_mask:
    push %ax
    pushf
    cli
    inb $0x21, %al
    movb %al, kb_imr
    orb $0x02, %al
    outb %al, $0x21
    popf
    pop %ax
    ret

irq1_restore:
    push %ax
    pushf
    cli
    inb $0x21, %al
    andb $0xFD, %al
    movb kb_imr, %ah
    andb $0x02, %ah
    orb %ah, %al
    outb %al, $0x21
    popf
    pop %ax
    ret

/* kbc_wait_in: waits until the 8042 has taken the last byte (64h bit 1 = 0), at most 100 ms; keeps all registers */
kbc_wait_in:
    push %ax
    push %dx
    movw $(TB_100MS & 0xFFFF), %ax
    movw $(TB_100MS >> 16), %dx
    call tb_limit
1:  inb $0x64, %al
    testb $0x02, %al
    jz 2f
    call tb_over
    jnc 1b
2:  pop %dx
    pop %ax
    ret

/* kbc_cmd: AL = controller command (64h); kbc_data: AL = byte for 60h (keyboard command or command parameter) */
kbc_cmd:
    call kbc_wait_in
    outb %al, $0x64
    ret

kbc_data:
    call kbc_wait_in
    outb %al, $0x60
    ret

/* kbc_outport: AL = new 8042 output port (D1h; bit 0, the CPU reset line, is always kept at 1) */
kbc_outport:
    push %ax
    movb $0xD1, %al
    call kbc_cmd
    pop %ax
    push %ax
    orb $0x01, %al
    call kbc_data
    call kbc_wait_in
    pop %ax
    ret

/* kbc_read: AX = the next byte of the 8042 output buffer within 100 ms, FFFFh if none; keeps the other registers */
kbc_read:
    push %dx
    movw $(TB_100MS & 0xFFFF), %ax
    movw $(TB_100MS >> 16), %dx
    call tb_limit
1:  inb $0x64, %al
    testb $0x01, %al
    jnz 2f
    call tb_over
    jnc 1b
    movw $0xFFFF, %ax
    jmp 3f
2:  inb $0x60, %al
    xorb %ah, %ah
3:  pop %dx
    ret

/* kbc_flush: reads the 8042 output buffer until it stays empty for 5 ms (at most 32 bytes); keeps all registers */
kbc_flush:
    push %ax
    push %cx
    push %dx
    movw $32, %cx
1:  movw $TB_5MS, %ax
    xorw %dx, %dx
    call tb_limit
2:  inb $0x64, %al
    testb $0x01, %al
    jnz 3f
    call tb_over
    jnc 2b
    jmp 4f
3:  inb $0x60, %al
    loop 1b
4:  pop %dx
    pop %cx
    pop %ax
    ret

/* ---------------------------------------------------------------------------------------------------------- CMOS */
/* AT: CMOS RAM byte 3Fh (unused by the BIOS) written/read/restored, the checksum 2Eh/2Fh over 10h-2Dh, the extended
 * memory size 17h/18h against INT 15h AH=88h, and the RTC second changing within 1.1 s (measured on the PIT). */
grp_cmos:
    movb $0x3F, %al                 /* CMOS.1/2 */
    call cmos_rd
    movb %al, cm_saved
    movw $0xA53F, %ax
    call cmos_wr
    movb $0x3F, %al
    call cmos_rd
    movb %al, %bh
    movw $0x5A3F, %ax
    call cmos_wr
    movb $0x3F, %al
    call cmos_rd
    movb %al, %bl
    movb cm_saved, %ah
    movb $0x3F, %al
    call cmos_wr
    movb $0x3F, %al
    call cmos_rd
    movb %al, cm_read
    call cmos_idle
    movw %bx, %ax
    movw $0xA55A, %dx
    movw $s_cmos1, %si
    movw $(F_HEX4 << 8) | F_HEX4, %bx
    call check_eq
    xorw %ax, %ax
    movb cm_read, %al
    xorw %dx, %dx
    movb cm_saved, %dl
    movw $s_cmos2, %si
    movw $(F_HEX2 << 8) | F_HEX2, %bx
    call check_eq

    xorw %bx, %bx                   /* CMOS.3: checksum */
    movb $0x10, %cl
1:  movb %cl, %al
    call cmos_rd
    xorb %ah, %ah
    addw %ax, %bx
    incb %cl
    cmpb $0x2E, %cl
    jb 1b
    movb $0x2E, %al
    call cmos_rd
    movb %al, %dh
    movb $0x2F, %al
    call cmos_rd
    movb %al, %dl
    call cmos_idle
    movw %bx, %ax
    movw $s_cmos3, %si
    movw $(F_HEX4 << 8) | F_HEX4, %bx
    call check_eq

    movb $0x17, %al                 /* CMOS.4: 17h/18h = INT 15h AH=88h */
    call cmos_rd
    movb %al, %bl
    movb $0x18, %al
    call cmos_rd
    movb %al, %bh
    call cmos_idle
    movb $0x88, %ah
    clc
    int $0x15
    jnc 1f
    xorw %ax, %ax
1:  movw %ax, %dx
    movw %bx, %ax
    movw $s_cmos4, %si
    movw $(F_DEC << 8) | F_DEC, %bx
    call check_eq

    movw $(TB_1100MS & 0xFFFF), %ax /* CMOS.5: the second changes within 1.1 s */
    movw $(TB_1100MS >> 16), %dx
    call tb_limit
    call cmos_sec
    jc 4f
    movb %al, %bl
1:  call cmos_sec
    jc 4f
    cmpb %bl, %al
    jne 2f
    call tb_over
    jnc 1b
4:  movw $1, %cx                    /* not within the limit (or the PIT stalled) */
    jmp 3f
2:  call tb_poll
    xorw %cx, %cx
3:  call cmos_idle
    movw $1193, %bx                 /* clocks -> ms (DX < 1193: at most about 1.1 s here) */
    divw %bx
    movw $s_le_1100, %dx
    movw $s_cmos5, %si
    movw $(F_STR << 8) | F_DEC, %bx
    shrw $1, %cx                    /* CF = fail */
    jmp report

/* cmos_rd: AL = register -> AL; cmos_wr: AL = register, AH = value. Interrupts off around the index/data pair; the
 * index is written with bit 7 = 0 (NMI enabled). cmos_idle: index back on register D (as after the POST). */
cmos_rd:
    pushf
    cli
    outb %al, $0x70
    inb $0x71, %al
    popf
    ret

cmos_wr:
    pushf
    cli
    outb %al, $0x70
    movb %ah, %al
    outb %al, $0x71
    popf
    ret

/* cmos_sec: AL = RTC seconds, read only while register A shows no update in progress (UIP, bit 7 = 0; then the
 * update is at least 244 us away - both reads with interrupts off). CF = 1 if the tb_limit ran out meanwhile. */
cmos_sec:
    push %dx
1:  pushf
    cli
    movb $0x0A, %al
    outb %al, $0x70
    inb $0x71, %al
    testb $0x80, %al
    jnz 2f
    xorb %al, %al
    outb %al, $0x70
    inb $0x71, %al
    popf
    pop %dx
    clc
    ret
2:  popf
    call tb_over
    jnc 1b
    pop %dx
    ret

cmos_idle:
    push %ax
    movb $0x0D, %al
    outb %al, $0x70
    pop %ax
    ret

/* ----------------------------------------------------------------------------------------------------------- A20 */
/* AT: a word at 0000:0500h against FFFF:0510h (= 100500h with A20 on, 000500h with A20 off). A20 switched over the
 * 8042 output port (D1h, bit 1) and over port 92h (bit 1, bit 0 never set); each state is polled up to 20 ms. At the
 * end the output port, port 92h and the A20 state are as at the start (IRQ 1 masked meanwhile, see KBD; interrupts
 * off from the first switch until A20 is back, so no interrupt code in the HMA runs with A20 off). */
grp_a20:
    call irq1_mask
    call kbc_flush
    movb $0xD0, %al                 /* read the output port */
    call kbc_cmd
    call kbc_read
    movb %al, a20_out
    inb $0x92, %al
    movb %al, a20_92
    call a20_mirror
    movb %al, a20_start
    cli                             /* interrupts off until A20 is as at the start (DOS or a driver in the HMA) */
    movb a20_out, %al               /* A20.1: both off */
    andb $0xFD, %al
    call kbc_outport
    inb $0x92, %al
    andb $0xFC, %al
    outb %al, $0x92
    movb $1, %bl
    call a20_wait
    movb %al, a20_res
    movb a20_out, %al               /* A20.2: on over the 8042 */
    orb $0x02, %al
    call kbc_outport
    movb $0, %bl
    call a20_wait
    movb %al, a20_res + 1
    movb a20_out, %al               /* A20.3: off over the 8042 */
    andb $0xFD, %al
    call kbc_outport
    movb $1, %bl
    call a20_wait
    movb %al, a20_res + 2
    inb $0x92, %al                  /* A20.4: on over port 92h */
    andb $0xFC, %al
    orb $0x02, %al
    outb %al, $0x92
    movb $0, %bl
    call a20_wait
    movb %al, a20_res + 3
    inb $0x92, %al                  /* A20.5: off over port 92h */
    andb $0xFC, %al
    outb %al, $0x92
    movb $1, %bl
    call a20_wait
    movb %al, a20_res + 4
    movb a20_out, %al               /* restore */
    call kbc_outport
    movb a20_92, %al
    andb $0xFE, %al
    outb %al, $0x92
    movb $0xD0, %al
    call kbc_cmd
    call kbc_read
    movb %al, a20_out_now
    inb $0x92, %al
    movb %al, a20_92_now
    movb a20_start, %bl
    call a20_wait
    movb %al, a20_res + 5
    sti
    call kbc_flush
    call irq1_restore

    movw $0x0100, %ax               /* A20.1-5: want mirrored, separate, mirrored, separate, mirrored */
    movb a20_res, %al
    movw $s_a201, %si
    call a20_report
    movw $0x0000, %ax
    movb a20_res + 1, %al
    movw $s_a202, %si
    call a20_report
    movw $0x0100, %ax
    movb a20_res + 2, %al
    movw $s_a203, %si
    call a20_report
    movw $0x0000, %ax
    movb a20_res + 3, %al
    movw $s_a204, %si
    call a20_report
    movw $0x0100, %ax
    movb a20_res + 4, %al
    movw $s_a205, %si
    call a20_report
    movb a20_out_now, %ah           /* A20.6: output port and port 92h (without bit 0) as at the start */
    movb a20_92_now, %al
    andb $0xFE, %al
    movb a20_out, %dh
    movb a20_92, %dl
    andb $0xFE, %dl
    movw $s_a206, %si
    movw $(F_HEX4 << 8) | F_HEX4, %bx
    call check_eq
    movb a20_start, %ah             /* A20.7: the A20 state as at the start */
    movb a20_res + 5, %al
    movw $s_a207, %si
    jmp a20_report

/* a20_report: AL = state found (1 = mirrored), AH = state wanted, SI = text */
a20_report:
    movw $s_separate, %dx
    orb %ah, %ah
    jz 1f
    movw $s_mirrored, %dx
1:  movw $s_separate, %cx
    orb %al, %al
    jz 2f
    movw $s_mirrored, %cx
2:  movw %cx, %ax
    movw $(F_STR << 8) | F_STR, %bx
    jmp check_eq

/* a20_wait: BL = wanted state; polls a20_mirror up to 20 ms until it shows that state -> AL = the last state */
a20_wait:
    push %dx
    movw $TB_20MS, %ax
    xorw %dx, %dx
    call tb_limit
1:  call a20_mirror
    cmpb %bl, %al
    je 2f
    push %ax
    call tb_over
    pop %ax
    jnc 1b
2:  pop %dx
    ret

/* a20_mirror: AX = 1 if a word written to FFFF:0510h shows up at 0000:0500h (A20 off), else 0. Both words are
 * restored (interrupts off meanwhile). */
a20_mirror:
    push %bx
    push %cx
    push %dx
    push %ds
    push %es
    pushf
    cli
    xorw %ax, %ax
    movw %ax, %ds
    movw $0xFFFF, %ax
    movw %ax, %es
    movw 0x500, %bx
    movw %es:0x510, %cx
    movw $0x1234, 0x500
    movw $0xEDCB, %es:0x510
    movw 0x500, %dx
    movw %cx, %es:0x510
    movw %bx, 0x500
    popf
    pop %es
    pop %ds
    xorw %ax, %ax
    cmpw $0xEDCB, %dx
    jne 1f
    incw %ax
1:  pop %dx
    pop %cx
    pop %bx
    ret

/* ---------------------------------------------------------------------------------------------------------- BIOS */
/* INT 10h (mode, cursor), INT 13h (drive 0 parameters, boot sector), INT 16h (buffer empty, AH=05h store and read
 * back), INT 1Ah (tick count; AT: RTC time). */
grp_bios:
    movb $0x0F, %ah                 /* BIOS.1: video mode 03h */
    int $0x10
    movb %bh, bios_page
    xorb %ah, %ah
    movw $0x03, %dx
    movw $s_bios1, %si
    movw $(F_HEX2 << 8) | F_HEX2, %bx
    call check_eq
    movb $0x03, %ah                 /* BIOS.2: cursor set/read, then restored */
    movb bios_page, %bh
    int $0x10
    movw %dx, bios_cur
    movb $0x02, %ah
    movb bios_page, %bh
    movw $0x050A, %dx
    int $0x10
    movb $0x03, %ah
    movb bios_page, %bh
    int $0x10
    movw %dx, bios_tmp
    movb $0x02, %ah
    movb bios_page, %bh
    movw bios_cur, %dx
    int $0x10
    movw bios_tmp, %ax
    movw $0x050A, %dx
    movw $s_bios2, %si
    movw $(F_HEX4 << 8) | F_HEX4, %bx
    call check_eq

    push %es                        /* BIOS.3: INT 13h AH=08h drive 0 (/C: 80h): sectors per track */
    movb $0x08, %ah
    movb test_drive, %dl
    int $0x13
    pop %es
    movw $0, %ax
    jc 1f
    movb %cl, %al
    andb $0x3F, %al
1:  movw $s_range_8_36, %dx
    movw $s_bios3, %si
    movw $(F_STR << 8) | F_DEC, %bx
    movw $8, %cx                    /* CX..DI = the range: floppy 8..36, /C 1..63 */
    movw $36, %di
    cmpb $0, opt_c
    je 4f
    movw $s_range_1_63, %dx
    movw $s_bios3c, %si
    movw $1, %cx
    movw $63, %di
4:  cmpw %cx, %ax
    jb 2f
    cmpw %di, %ax
    ja 2f
    clc
    jmp 3f
2:  stc
3:  call report

    movw $prog_end, %ax             /* BIOS.4: sector 0 into a buffer that does not cross a 64 KB (DMA) boundary */
    call lin
    movw $prog_end, %bx
    cmpw $0xFE00, %ax
    jbe 1f
    addw $0x200, %bx
1:  movw %bx, bios_buf
    movw $0, 510(%bx)
    movw $3, bios_tmp               /* tries (a floppy read may need a reset first) */
2:  movw $0x0201, %ax
    movw $0x0001, %cx
    xorb %dh, %dh
    movb test_drive, %dl            /* drive 0 (/C: 80h, the MBR) */
    movw bios_buf, %bx
    int $0x13
    jnc 3f
    xorb %ah, %ah
    movb test_drive, %dl
    int $0x13
    decw bios_tmp
    jnz 2b
    xorw %ax, %ax
    jmp 4f
3:  movw bios_buf, %bx
    movw 510(%bx), %ax
4:  movw $0xAA55, %dx
    movw $s_bios4, %si
    cmpb $0, opt_c
    je 5f
    movw $s_bios4c, %si
5:
    movw $(F_HEX4 << 8) | F_HEX4, %bx
    call check_eq

    movb $0x01, %ah                 /* BIOS.5: keyboard buffer empty */
    int $0x16
    movw $s_empty, %ax
    jz 1f
    movw $s_not_empty, %ax
1:  movw $s_empty, %dx
    movw $s_bios5, %si
    movw $(F_STR << 8) | F_STR, %bx
    call check_eq
    movb $0x05, %ah                 /* BIOS.6: AH=05h stores a key, AH=00h reads it */
    movw $0x1E61, %cx
    int $0x16
    movb $0x01, %ah
    int $0x16
    jnz 2f
    xorw %ax, %ax                   /* not stored */
    jmp 3f
2:  xorb %ah, %ah
    int $0x16
3:  movw $0x1E61, %dx
    movw $s_bios6, %si
    movw $(F_HEX4 << 8) | F_HEX4, %bx
    call check_eq

    call int1a_ticks               /* BIOS.7: INT 1Ah AH=00h tick count rises (within 200 ms) */
    movw %dx, bios_tmp
    call tick_wait
    call int1a_ticks
    movw %dx, %ax
    subw bios_tmp, %ax
    movw $s_at_least_1, %dx
    movw $s_bios7, %si
    movw $(F_STR << 8) | F_DEC, %bx
    cmpw $1, %ax
    jb 1f
    cmpw $100, %ax
    ja 1f
    clc
    jmp 2f
1:  stc
2:  call report

    movw $3, bios_tmp               /* BIOS.8/9: INT 1Ah AH=02h valid BCD time (the CMOS RTC) */
2:  movb $0x02, %ah
    clc
    int $0x1A
    jnc 3f
    decw bios_tmp
    jnz 2b
    movw $0xFFFF, %cx               /* CF = 1 three times: invalid */
    movw %cx, %dx
3:  movw %cx, bios_rtc
    movb %dh, bios_sec
    movw $0x0101, bios_tmp          /* result flags: hours/minutes, seconds (1 = bad) */
    movb %ch, %al
    movb $0x23, %ah
    call bcd_ok
    jc 4f
    movb %cl, %al
    movb $0x59, %ah
    call bcd_ok
    jc 4f
    movb $0, bios_tmp
4:  movb bios_sec, %al
    movb $0x59, %ah
    call bcd_ok
    jc 5f
    movb $0, bios_tmp + 1
5:  movw bios_rtc, %ax
    movw $s_bcd_hm, %dx
    movw $s_bios8, %si
    movw $(F_STR << 8) | F_HEX4, %bx
    shrb $1, bios_tmp
    call report
    xorw %ax, %ax
    movb bios_sec, %al
    movw $s_bcd_s, %dx
    movw $s_bios9, %si
    movw $(F_STR << 8) | F_HEX2, %bx
    shrb $1, bios_tmp + 1
    jmp report

/* int1a_ticks: INT 1Ah AH=00h -> CX:DX ticks; a midnight flag it returns (AL != 0, cleared by the call) is put
 * back into 40:70h for DOS */
int1a_ticks:
    xorb %ah, %ah
    int $0x1A
    orb %al, %al
    jz 1f
    push %es
    push %bx
    movw $0x40, %bx
    movw %bx, %es
    movb %al, %es:0x70
    pop %bx
    pop %es
1:  ret

/* bcd_ok: AL = BCD byte, AH = its highest value -> CF = 1 if invalid (above AH or low digit above 9) */
bcd_ok:
    cmpb %ah, %al
    ja 1f
    push %ax
    andb $0x0F, %al
    cmpb $0x0A, %al
    pop %ax
    cmc
    ret
1:  stc
    ret

/* tick_wait: waits up to 200 ms (interrupts on) for the BIOS tick count 40:6Ch to change -> AX = the change, 0 if
 * none */
tick_wait:
    push %bx
    push %dx
    push %es
    movw $0x40, %ax
    movw %ax, %es
    sti
    movw %es:0x6C, %bx
    movw $(TB_200MS & 0xFFFF), %ax
    movw $(TB_200MS >> 16), %dx
    call tb_limit
1:  movw %es:0x6C, %ax
    subw %bx, %ax
    jnz 2f
    call tb_over
    jnc 1b
    xorw %ax, %ax
2:  pop %es
    pop %dx
    pop %bx
    ret

/* ----------------------------------------------------------------------------------------------------------- I15 */
/* AT: INT 15h AH=88h, 87h (block move of 1 KB to 100000h and back; the old content there is saved and restored),
 * 86h (50 000 us, measured against the PIT tick edges), C0h (model byte) and 89h (into the protected mode and back
 * through a CPU reset with CMOS 0Fh = 05h and 40:67h, see i15_pm). */
grp_i15:
    movb $0x88, %ah                 /* I15.1 */
    clc
    int $0x15
    jnc 2f
    xorw %ax, %ax
2:  movw $6144, %dx
    movw $s_i151, %si
    movw $(F_DEC << 8) | F_DEC, %bx
    call check_eq
    call i15_move_test              /* I15.2 */
    movw $1024, %dx
    movw $s_i152, %si
    movw $(F_DEC << 8) | F_DEC, %bx
    call check_eq
    call i15_wait_test              /* I15.3 */
    movw $s_range_40_200, %dx
    movw $s_i153, %si
    movw $(F_STR << 8) | F_DEC, %bx
    cmpw $40, %ax
    jb 1f
    cmpw $200, %ax
    ja 1f
    clc
    jmp 2f
1:  stc
2:  call report
    push %es                        /* I15.4: C0h model byte */
    movb $0xC0, %ah
    stc
    int $0x15
    jc 1f
    orb %ah, %ah
    jnz 1f
    movb %es:2(%bx), %al
    xorb %ah, %ah
    jmp 2f
1:  xorw %ax, %ax
2:  pop %es
    movw $0xFC, %dx
    movw $s_i154, %si
    movw $(F_HEX2 << 8) | F_HEX2, %bx
    call check_eq
    jmp i15_pm                      /* I15.5-9 */

/* i15_move_test: AX = bytes equal after 1 KB to 100000h and back (1024 = all; 0 if a move failed) */
i15_move_test:
    push %cs                        /* ES = CS for STOSB/CMPSB */
    pop %es
    xorw %ax, %ax                   /* save 100000h -> BUF0 */
    movw $0x10, %dx
    push %ax
    push %dx
    movw $BUF0, %ax
    call lin
    movw %ax, %bx
    movw %dx, %cx
    pop %dx
    pop %ax
    call xmove
    jc 8f
    movw $BUF1, %di                 /* pattern -> BUF1, BUF2 cleared */
    movw $1024, %cx
1:  movb %cl, %al
    xorb %ch, %al
    xorb $0xA5, %al
    stosb
    loop 1b
    movw $BUF2, %di
    movw $1024, %cx
    xorb %al, %al
    rep stosb
    movw $BUF1, %ax                 /* BUF1 -> 100000h */
    call lin
    xorw %bx, %bx
    movw $0x10, %cx
    call xmove
    jc 7f
    movw $BUF2, %ax                 /* 100000h -> BUF2 */
    call lin
    movw %ax, %bx
    movw %dx, %cx
    xorw %ax, %ax
    movw $0x10, %dx
    call xmove
    jc 7f
    movw $BUF1, %si
    movw $BUF2, %di
    movw $1024, %cx
    repe cmpsb
    movw $1024, %ax
    je 2f
    movw $1023, %ax                 /* index of the first difference */
    subw %cx, %ax
2:  push %ax
    jmp 6f
7:  xorw %ax, %ax
    push %ax
6:  movw $BUF0, %ax                 /* BUF0 -> 100000h (the old content back) */
    call lin
    xorw %bx, %bx
    movw $0x10, %cx
    call xmove
    pop %ax
    ret
8:  xorw %ax, %ax
    ret

/* xmove: INT 15h AH=87h, 1 KB from the linear address DX:AX (DL = bits 16-23) to CX:BX (CL = bits 16-23) -> CF */
xmove:
    push %si
    push %es
    movw $gdt87 + 0x10, %si
    movw $0xFFFF, (%si)
    movw %ax, 2(%si)
    movb %dl, 4(%si)
    movb $0x93, 5(%si)
    movw $0, 6(%si)
    movw $0xFFFF, 8(%si)
    movw %bx, 10(%si)
    movb %cl, 12(%si)
    movb $0x93, 13(%si)
    movw $0, 14(%si)
    push %cs
    pop %es
    movw $gdt87, %si
    movw $512, %cx
    movb $0x87, %ah
    int $0x15
    pop %es
    pop %si
    ret

/* i15_wait_test: AX = duration of INT 15h AH=86h with 50 000 us in ms (0 if CF = 1 or no tick). Started right
 * after a tick edge E0 of the BIOS count 40:6Ch; after the return the next edge Ek is awaited and the time R from
 * the return to it measured on the time base: duration = k * 65536 - R PIT clocks (one tick = 65536 clocks). */
i15_wait_test:
    push %es
    movw $0x40, %ax
    movw %ax, %es
    sti
    movw %es:0x6C, %bx
    movw $(TB_100MS & 0xFFFF), %ax
    movw $(TB_100MS >> 16), %dx
    call tb_limit
1:  cmpw %es:0x6C, %bx
    jne 2f
    call tb_over
    jnc 1b
    jmp 8f
2:  movw %es:0x6C, %ax              /* just after E0 */
    movw %ax, w_t0
    xorw %cx, %cx
    movw $50000, %dx
    movb $0x86, %ah
    int $0x15
    jc 8f
    movw %es:0x6C, %ax
    movw %ax, w_t1
    movw $(TB_100MS & 0xFFFF), %ax
    movw $(TB_100MS >> 16), %dx
    call tb_limit
3:  movw %es:0x6C, %ax
    cmpw w_t1, %ax
    jne 4f
    call tb_over
    jnc 3b
    jmp 8f
4:  movw %es:0x6C, %bx              /* Ek */
    subw w_t0, %bx                  /* k */
    call tb_poll                    /* DX:AX = R */
    xorw %cx, %cx
    subw %ax, %cx
    sbbw %dx, %bx                   /* BX:CX = k * 65536 - R */
    movw %cx, %ax
    movw %bx, %dx
    cmpw $1193, %dx
    jae 7f
    movw $1193, %cx
    divw %cx
    jmp 9f
7:  movw $65535, %ax                /* 78 s or more (or negative): out of range */
    jmp 9f
8:  xorw %ax, %ax
9:  pop %es
    ret

/* i15_pm: INT 15h AH=89h with our GDT (DS/ES = our segment as 18h/20h, SS 28h, CS 30h, IDT with limit 0); in the
 * protected mode CS is stored (I15.5), then the CPU is reset through the 8042 (FEh). The BIOS sees CMOS 0Fh = 05h
 * and resumes at 40:67h (pm_resume) with an EOI. If no reset comes within 100 ms, a FAIL line is written straight
 * into the bottom text line and INT 3 with the IDT limit 0 shuts the CPU down (#GP, #DF, shutdown) - the same resume,
 * reported as such, the text line restored; if the shutdown does not reset the CPU either, the line stays visible.
 * Back in real mode: SS:SP, both 8259s (89h re-based them to BH/BL = 20h/28h: back to 08h/70h with the old masks),
 * 40:67h, CMOS 0Fh, the 8042 output port (A20) and port 92h as before. I15.6 the way back, I15.7 CMOS 0Fh cleared by
 * the BIOS, I15.8 IRQ 0 runs again, I15.9 the real-mode IVT unchanged (compared with a copy in BUF0). Interrupts are
 * off from before the switch until everything is restored. */
i15_pm:
    movw $0xFFFF, pm_cs
    movb $0, pm_back
    movb $0, pm_fallback
    call ivt_save
    push %es                        /* the bottom text line: offset (active page) and its old content (BUF1) */
    movw $0x40, %ax
    movw %ax, %es
    movw %es:0x4E, %ax
    addw $(24 * 160), %ax
    movw %ax, pm_vrow
    pop %es
    push %ds
    movw %ax, %si
    movw $0xB800, %ax
    movw %ax, %ds
    push %cs
    pop %es
    movw $BUF1, %di
    movw $80, %cx
    rep movsw
    pop %ds
    call irq1_mask
    call kbc_flush
    movb $0xD0, %al
    call kbc_cmd
    call kbc_read
    movb %al, pm_out
    inb $0x92, %al
    movb %al, pm_92
    cli
    inb $0x21, %al
    movb %al, pm_imr1
    inb $0xA1, %al
    movb %al, pm_imr2
    push %es
    movw $0x40, %ax
    movw %ax, %es
    movw %es:0x67, %ax
    movw %ax, pm_r67
    movw %es:0x69, %ax
    movw %ax, pm_r67 + 2
    movw $pm_resume, %es:0x67
    movw %cs, %es:0x69
    pop %es
    movb $0x0F, %al
    call cmos_rd
    movb %al, pm_0f
    movw $0x050F, %ax               /* CMOS 0Fh = 05h: resume with EOI */
    call cmos_wr
    call pm_gdt
    movw %ss, pm_ss
    movw %sp, pm_sp
    push %cs
    pop %es
    movw $gdt89, %si
    movw $0x2028, %bx
    movb $0x89, %ah
    int $0x15
    jc .Lpm_restore                 /* refused: still in real mode */
    movw %cs, %ax                   /* protected mode: DS = 18h has our base, so the variables are where they were */
    movw %ax, pm_cs
    movb $0xFE, %al
    call kbc_cmd                    /* pulse the reset line */
    movw $(TB_100MS & 0xFFFF), %ax
    movw $(TB_100MS >> 16), %dx
    call tb_limit
1:  call tb_over
    jnc 1b
    movb $1, pm_fallback            /* no reset: a FAIL line straight into the bottom text line (selector 40h) - */
    movw $0x40, %ax                 /* it stays visible if the shutdown does not reset the CPU either */
    movw %ax, %es
    movw $s_pm_hang, %si
    xorw %di, %di
    movb $0x4F, %ah
    cld
3:  lodsb
    orb %al, %al
    jz 4f
    stosw
    jmp 3b
4:  int $3                          /* IDT limit 0: #GP, #DF, shutdown */
2:  jmp 2b

pm_resume:                          /* real mode after the CPU reset, interrupts off */
    cli
    movw %cs:pm_ss, %ss
    movw %cs:pm_sp, %sp
    push %cs
    pop %ds
    push %cs
    pop %es
    cld
    movb $1, pm_back
.Lpm_restore:
    cli
    movb $0x11, %al                 /* master: ICW1-4, base 08h */
    outb %al, $0x20
    movb $0x08, %al
    outb %al, $0x21
    movb $0x04, %al
    outb %al, $0x21
    movb $0x01, %al
    outb %al, $0x21
    movb $0x11, %al                 /* slave: base 70h, ID 2 */
    outb %al, $0xA0
    movb $0x70, %al
    outb %al, $0xA1
    movb $0x02, %al
    outb %al, $0xA1
    movb $0x01, %al
    outb %al, $0xA1
    movb pm_imr1, %al
    outb %al, $0x21
    movb pm_imr2, %al
    outb %al, $0xA1
    push %es
    movw $0x40, %ax
    movw %ax, %es
    movw pm_r67, %ax
    movw %ax, %es:0x67
    movw pm_r67 + 2, %ax
    movw %ax, %es:0x69
    pop %es
    movb $0x0F, %al
    call cmos_rd
    movb %al, pm_0f_after
    movb $0x0F, %al
    movb pm_0f, %ah
    call cmos_wr
    call cmos_idle
    sti
    push %es                        /* the bottom text line as before (the fallback message) */
    movw $0xB800, %ax
    movw %ax, %es
    movw pm_vrow, %di
    movw $BUF1, %si
    movw $80, %cx
    rep movsw
    pop %es
    movb pm_out, %al                /* A20 and port 92h as before (89h switched A20 on) */
    call kbc_outport
    movb pm_92, %al
    andb $0xFE, %al
    outb %al, $0x92
    call kbc_flush
    call irq1_restore

    movw pm_cs, %ax                 /* I15.5 */
    movw $0x30, %dx
    movw $s_i155, %si
    movw $(F_HEX4 << 8) | F_HEX4, %bx
    call check_eq
    movw $s_pm_none, %ax            /* I15.6 */
    cmpb $0, pm_back
    je 1f
    movw $s_pm_fe, %ax
    cmpb $0, pm_fallback
    je 1f
    movw $s_pm_shutdown, %ax
1:  movw $s_pm_fe, %dx
    movw $s_i156, %si
    movw $(F_STR << 8) | F_STR, %bx
    call check_eq
    xorw %ax, %ax                   /* I15.7 */
    movb pm_0f_after, %al
    xorw %dx, %dx
    movw $s_i157, %si
    movw $(F_HEX2 << 8) | F_HEX2, %bx
    call check_eq
    call tick_wait                  /* I15.8 */
    movw $s_at_least_1, %dx
    movw $s_i158, %si
    movw $(F_STR << 8) | F_DEC, %bx
    cmpw $1, %ax
    jb 1f
    cmpw $100, %ax
    ja 1f
    clc
    jmp 2f
1:  stc
2:  call report
    call ivt_cmp                    /* I15.9 */
    movw $512, %dx
    movw $s_i159, %si
    movw $(F_DEC << 8) | F_DEC, %bx
    jmp check_eq

/* pm_gdt: the GDT for AH=89h in gdt89: 08h the GDT itself, 10h the IDT (base 0, limit 0), 18h/20h data (our
 * segment, 64 KB), 28h stack (SS), 30h code (our segment), 38h filled in by the BIOS, 40h the bottom text line
 * (pm_vrow in B800h) */
pm_gdt:
    push %cs
    pop %es
    movw $gdt89, %di
    movw $36, %cx
    xorw %ax, %ax
    rep stosw
    movw $gdt89, %ax
    call lin
    movw $0x0047, %cx
    movb $0x93, %bl
    movw $gdt89 + 0x08, %di
    call set_desc
    xorw %ax, %ax
    call lin
    movw $0xFFFF, %cx
    movw $gdt89 + 0x18, %di
    call set_desc
    movw $gdt89 + 0x20, %di
    call set_desc
    movb $0x9B, %bl
    movw $gdt89 + 0x30, %di
    call set_desc
    movw %ss, %ax
    xorw %bx, %bx
    call seg_lin
    movb $0x93, %bl
    movw $gdt89 + 0x28, %di
    call set_desc
    movw $0xB800, %ax               /* 40h: the bottom text line (for the message if the CPU reset fails) */
    movw pm_vrow, %bx
    call seg_lin
    movb $0x93, %bl
    movw $159, %cx
    movw $gdt89 + 0x40, %di
    jmp set_desc

/* set_desc: descriptor at DI = base DX:AX (DL = bits 16-23), limit CX, access rights BL; keeps all registers */
set_desc:
    movw %cx, (%di)
    movw %ax, 2(%di)
    movb %dl, 4(%di)
    movb %bl, 5(%di)
    movw $0, 6(%di)
    ret

/* seg_lin: AX = segment, BX = offset -> DX:AX = linear address; lin: AX = offset in our segment -> DX:AX */
seg_lin:
    push %cx
    movw %ax, %dx
    movb $4, %cl
    shlw %cl, %ax
    movb $12, %cl
    shrw %cl, %dx
    addw %bx, %ax
    adcw $0, %dx
    pop %cx
    ret

lin:
    push %bx
    movw %ax, %bx
    movw %cs, %ax
    call seg_lin
    pop %bx
    ret

/* ivt_save: the real-mode IVT (0000:0000-03FFh) -> BUF0; ivt_cmp: AX = words equal to that copy from the start
 * (512 = all); both set ES = CS */
ivt_save:
    push %ds
    push %cs
    pop %es
    xorw %si, %si
    movw %si, %ds
    movw $BUF0, %di
    movw $512, %cx
    rep movsw
    pop %ds
    ret

ivt_cmp:
    push %ds
    push %cs
    pop %es
    xorw %si, %si
    movw %si, %ds
    movw $BUF0, %di
    movw $512, %cx
    repe cmpsw
    pop %ds
    movw $512, %ax
    je 1f
    movw $511, %ax                  /* index of the first difference */
    subw %cx, %ax
1:  ret

/* ===================================================================================================== time base */
/* PIT channel 2 in mode 0 with count 0 (gate on, speaker data off) counts down freely by 1 per clock (1.193182
 * MHz) on every 8253/8254 - unlike mode 3, which counts by 2 on real chips. tb_mark starts a measurement, tb_poll
 * adds the clocks since the previous poll (polls must be less than 55 ms apart) and returns the total in DX:AX,
 * CF = 1 if the count stood still for STALL_POLLS polls (hang guard). */
tb_arm:
    push %ax
    push %cx
    inb $0x61, %al
    andb $0xFC, %al
    outb %al, $0x61
    movb $0xB0, %al
    outb %al, $0x43
    xorb %al, %al
    outb %al, $0x42
    outb %al, $0x42
    inb $0x61, %al
    orb $0x01, %al
    outb %al, $0x61
    call tb_read                    /* until the count is loaded and moving (or the PIT stalls) */
    movw %ax, tb_prev
    movw $STALL_POLLS, %cx
1:  call tb_read
    cmpw tb_prev, %ax
    jne 2f
    loop 1b
2:  pop %cx
    pop %ax
    movb $1, tb_armed
    ret

/* tb_disarm (only after tb_arm): channel 2 back to mode 3 with the BIOS beep count 0533h (896 Hz) - the state the IBM
 * BIOS and ours (POST beep) leave after the beep; the 8253 cannot be read back -, then port 61h bits 0/1 (gate 2,
 * speaker data) as at the start */
tb_disarm:
    cmpb $0, tb_armed
    je 1f
    movb $0xB6, %al
    movw $0x0533, %dx
    call ch2_start
    inb $0x61, %al
    andb $0xFC, %al
    movb port61_saved, %ah
    andb $0x03, %ah
    orb %ah, %al
    outb %al, $0x61
1:  ret

tb_read:
    movb $0x80, %al
    outb %al, $0x43
    inb $0x42, %al
    movb %al, %ah
    inb $0x42, %al
    xchgb %al, %ah
    ret

tb_mark:
    push %ax
    call tb_read
    movw %ax, tb_prev
    movw $0, tb_lo
    movw $0, tb_hi
    movw $0, tb_stall
    pop %ax
    ret

tb_poll:
    call tb_read
    movw tb_prev, %dx
    movw %ax, tb_prev
    subw %ax, %dx
    jnz 1f
    incw tb_stall
    jmp 2f
1:  movw $0, tb_stall
    addw %dx, tb_lo
    adcw $0, tb_hi
2:  movw tb_lo, %ax
    movw tb_hi, %dx
    cmpw $STALL_POLLS, tb_stall
    cmc
    ret

/* tb_wait_short: waits AX clocks of the time base from the last tb_mark (or until the PIT stalls); keeps IF */
tb_wait_short:
    push %bx
    push %dx
    movw %ax, %bx
1:  call tb_poll
    jc 2f
    orw %dx, %dx
    jnz 2f
    cmpw %bx, %ax
    jb 1b
2:  pop %dx
    pop %bx
    ret

/* tb_limit: tb_mark with a limit of DX:AX clocks for tb_over; tb_over: tb_poll -> DX:AX = clocks since tb_limit,
 * CF = 1 if the limit is reached or the PIT stalled. Both keep all other registers. */
tb_limit:
    movw %ax, tb_lim_lo
    movw %dx, tb_lim_hi
    jmp tb_mark

tb_over:
    call tb_poll
    jc 2f
    cmpw tb_lim_hi, %dx
    ja 1f
    jb 3f
    cmpw tb_lim_lo, %ax
    jae 1f
3:  clc
    ret
1:  stc
2:  ret

/* ===================================================================================================== system */
print_header:
    movw $s_header, %si
    call puts
    movb det_cpu, %al
    call cpu_name
    movw %ax, %si
    call puts
    movw $s_hdr_group, %si
    call puts
    movw $s_all, %si
    cmpb $0, sel_group
    je 1f
    movw $sel_group, %si
1:  call puts
    cmpb $0, opt_expectfail
    je 2f
    movw $s_hdr_expectfail, %si
    call puts
2:  cmpb $0, opt_c
    je 3f
    movw $s_hdr_c, %si
    call puts
3:  jmp crlf

/* parse_args: the command tail (PSP 80h) -> sel_group, opt_e9, opt_expectfail, opt_c (+ test_drive);
 * CF = 1 on a bad argument (arg_bad = the first one). A bad argument does not stop the scan, so a later /E9 still counts. */
parse_args:
    movb $0, pa_bad
    movw $0x81, %si
    xorw %cx, %cx
    movb 0x80, %cl
    movw %si, %di                   /* upper-case the tail in place */
    push %cx
1:  jcxz 2f
    movb (%di), %al
    cmpb $0x61, %al
    jb 3f
    cmpb $0x7A, %al
    ja 3f
    subb $0x20, %al
    movb %al, (%di)
3:  incw %di
    decw %cx
    jmp 1b
2:  pop %cx
    addw %si, %cx                   /* CX = end of the tail */
.Lpa_next:
    cmpw %cx, %si
    jae .Lpa_end
    movb (%si), %al
    cmpb $0x20, %al
    je .Lpa_skip
    cmpb $0x09, %al
    je .Lpa_skip
    cmpb $0x0D, %al
    je .Lpa_end
    movw %si, %bx                   /* start of the argument (for the message) */
    movw $o_group, %di
    call prefix
    jnc .Lpa_group
    movw $o_e9, %di
    call word_is
    jnc .Lpa_e9
    movw $o_expectfail, %di
    call word_is
    jnc .Lpa_expectfail
    movw $o_c, %di
    call word_is
    jnc .Lpa_c
    jmp .Lpa_bad
.Lpa_e9:
    movb $1, opt_e9
    jmp .Lpa_next
.Lpa_expectfail:
    movb $1, opt_expectfail
    jmp .Lpa_next
.Lpa_c:
    movb $1, opt_c
    movb $0x80, test_drive
    jmp .Lpa_next
.Lpa_group:
    movw $sel_group, %di
    movw $7, %dx
1:  cmpw %cx, %si
    jae 2f
    movb (%si), %al
    cmpb $0x20, %al
    jbe 2f
    decw %dx
    js .Lpa_bad
    movb %al, (%di)
    incw %si
    incw %di
    jmp 1b
2:  movb $0, (%di)
    cmpb $0, sel_group
    je .Lpa_bad
    jmp .Lpa_next
.Lpa_skip:
    incw %si
    jmp .Lpa_next
.Lpa_end:
    cmpb $1, pa_bad                 /* CF = 1 if a bad argument was seen */
    cmc
    ret
.Lpa_bad:
    movw %bx, %si                   /* back to the start of the bad argument */
    cmpb $0, pa_bad
    jne 3f
    movb $1, pa_bad
    movw $arg_bad, %di              /* copy the first bad argument (up to 15 characters) */
    movw $15, %dx
1:  cmpw %cx, %si
    jae 2f
    movb (%si), %al
    cmpb $0x20, %al
    jbe 2f
    movb %al, (%di)
    incw %si
    incw %di
    decw %dx
    jnz 1b
2:  movb $0, (%di)
3:  cmpw %cx, %si                   /* skip the rest of it */
    jae .Lpa_next
    cmpb $0x20, (%si)
    jbe .Lpa_next
    incw %si
    jmp 3b

/* prefix: SI (tail, end CX) starts with the asciz DI? -> CF = 0 and SI behind it; else CF = 1, SI kept */
prefix:
    push %si
1:  movb (%di), %al
    orb %al, %al
    jz 2f
    cmpw %cx, %si
    jae 3f
    cmpb (%si), %al
    jne 3f
    incw %si
    incw %di
    jmp 1b
2:  add $2, %sp
    clc
    ret
3:  pop %si
    stc
    ret

/* word_is: SI (tail, end CX) is the asciz DI followed by a blank/CR/the end? -> CF = 0, SI behind it */
word_is:
    push %si
    call prefix
    jc 1f
    cmpw %cx, %si
    jae 2f
    cmpb $0x20, (%si)
    jbe 2f
1:  pop %si
    stc
    ret
2:  add $2, %sp
    clc
    ret

/* streq: asciz SI = asciz DI? -> ZF */
streq:
1:  movb (%si), %al
    cmpb (%di), %al
    jne 2f
    orb %al, %al
    jz 2f
    incw %si
    incw %di
    jmp 1b
2:  ret

/* ======================================================================================================== output */
/* check_eq: AX = got, DX = want (F_STR: string pointers, equal pointers = equal), SI = "<id> <text>", BL/BH =
 * formats of got/want -> report */
check_eq:
    cmpw %dx, %ax
    je 1f
    stc
    jmp report
1:  clc
/* report: CF = 1 fail; SI = "<id> <text>"; AX = got, DX = want, BL/BH their formats. Keeps all registers. With
 * /EXPECTFAIL the result of BDA.3 is inverted (counter-check: a correct machine then shows exactly one FAIL). */
report:
    pushf
    cmpb $0, opt_expectfail
    je 1f
    cmpw $s_bda3, %si
    jne 1f
    popf
    cmc
    jmp 2f
1:  popf
2:  push %ax
    push %bx
    push %cx
    push %dx
    push %si
    push %di
    jc 1f
    push %si
    movw $s_pass, %si
    call puts
    pop %si
    call puts
    call crlf
    jmp 2f
1:  incw fails
    push %si
    movw $s_fail, %si
    call puts
    pop %si
    call puts
    movw $s_want, %si
    call puts
    push %ax
    movw %dx, %ax
    movb %bh, %cl
    call put_fmt
    movw $s_got, %si
    call puts
    pop %ax
    movb %bl, %cl
    call put_fmt
    call crlf
2:  pop %di
    pop %si
    pop %dx
    pop %cx
    pop %bx
    pop %ax
    ret

/* put_fmt: AX in format CL */
put_fmt:
    cmpb $F_HEX4, %cl
    jne 1f
    call put_hex4
    jmp 4f
1:  cmpb $F_HEX2, %cl
    jne 2f
    call put_hex2
4:  push %dx
    movb $0x68, %dl                 /* 'h' */
    call putc
    pop %dx
    ret
2:  cmpb $F_DEC, %cl
    jne 3f
    jmp put_dec
3:  movw %ax, %si
    jmp puts

put_hex4:
    push %ax
    movb %ah, %al
    call put_hex2
    pop %ax
put_hex2:
    push %ax
    push %cx
    push %dx
    movb %al, %ah
    movb $4, %cl
    shrb %cl, %al
    call put_nib
    movb %ah, %al
    call put_nib
    pop %dx
    pop %cx
    pop %ax
    ret
put_nib:
    push %ax
    andb $0x0F, %al
    addb $0x30, %al
    cmpb $0x39, %al
    jbe 1f
    addb $7, %al
1:  movb %al, %dl
    call putc
    pop %ax
    ret
/* put_dec: AX unsigned decimal */
put_dec:
    push %ax
    push %bx
    push %cx
    push %dx
    movw $10, %bx
    xorw %cx, %cx
1:  xorw %dx, %dx
    divw %bx
    push %dx
    incw %cx
    orw %ax, %ax
    jnz 1b
2:  pop %dx
    addb $0x30, %dl
    call putc
    loop 2b
    pop %dx
    pop %cx
    pop %bx
    pop %ax
    ret

/* putc: DL; puts: asciz SI; crlf. All through INT 21h AH=40h (handle 1: redirectable) while out_tty is set, and to
 * port E9h as well with /E9 (opt_e9). Keep all registers. */
putc:
    push %si
    movb %dl, out_char
    movb $0, out_char + 1
    movw $out_char, %si
    call puts
    pop %si
    ret

puts:
    push %ax
    push %bx
    push %cx
    push %dx
    push %di
    movw %si, %di
1:  cmpb $0, (%di)
    je 2f
    incw %di
    jmp 1b
2:  movw %di, %cx
    subw %si, %cx
    jcxz 3f
    cmpb $0, out_tty
    je 5f
    movw %si, %dx
    movw $1, %bx
    movb $0x40, %ah
    int $0x21
5:  cmpb $0, opt_e9
    je 3f
    movw %si, %di
4:  movb (%di), %al
    orb %al, %al
    jz 3f
    outb %al, $0xE9
    incw %di
    jmp 4b
3:  pop %di
    pop %dx
    pop %cx
    pop %bx
    pop %ax
    ret

crlf:
    push %si
    movw $s_crlf, %si
    call puts
    pop %si
    ret

/* ======================================================================================================== texts */
s_header:   .asciz "PCTEST - RP2AT-UART (AT, CGA text), CPU "
s_hdr_group: .asciz ", group "
s_hdr_expectfail: .asciz ", /EXPECTFAIL: BDA.3 inverted"
s_hdr_c:    .asciz ", /C: boot disk C:"
s_all:      .asciz "all"
s_8088:     .asciz "8088"
s_v20:      .asciz "V20"
s_286:      .asciz "286"
s_none:     .asciz "none"
o_group:    .asciz "/G:"
o_e9:       .asciz "/E9"
o_expectfail: .asciz "/EXPECTFAIL"
o_c:        .asciz "/C"
s_pass:     .asciz "PASS "
s_fail:     .asciz "FAIL "
s_want:     .asciz ": want "
s_got:      .asciz " got "
s_done:     .asciz "PCTEST DONE FAIL="
s_exit_open: .asciz "[exit "
s_exit_close: .asciz "]\r\n"
s_crlf:     .asciz "\r\n"
s_args:     .asciz "ARGS command line"
s_usage:    .asciz "[/G:group] [/E9] [/EXPECTFAIL] [/C]"
s_bad_group: .asciz "ARGS group"
s_groups:   .asciz "CPU BDA PIT PIC KBD CMOS A20 BIOS I15"
s_range_1_7fff: .asciz "1..7FFFh"
s_range_1000_7fff: .asciz "1000..7FFFh"
s_range_6_40: .asciz "6..40"
s_range_1_1193: .asciz "1..1193"
s_at_least_2: .asciz "at least 2"
s_tb100:    .asciz "IRQ 0 within 100 ms"
s_rom_or_dos: .asciz "F000h or DOS (0060h..PSP-1)"
s_range_8_36: .asciz "8..36"
s_range_1_63: .asciz "1..63"
s_range_40_200: .asciz "40..200 ms"
s_at_least_1: .asciz "at least 1"
s_le_1100:  .asciz "within 1100 ms"
s_kbd_byte: .asciz "a byte within 100 ms"
s_mirrored: .asciz "mirrored"
s_separate: .asciz "separate"
s_empty:    .asciz "empty"
s_not_empty: .asciz "not empty"
s_bcd_hm:   .asciz "BCD hours <= 23h, minutes <= 59h"
s_bcd_s:    .asciz "BCD <= 59h"
s_pm_fe:    .asciz "reset by 8042 FEh, resumed at 40:67h"
s_pm_shutdown: .asciz "reset only by shutdown"
s_pm_none:  .asciz "no protected mode (CF = 1)"
s_pm_hang:  .asciz "FAIL I15.6 no CPU reset by 8042 FEh in 100 ms, shutdown next (stays if PC hangs)"

s_cpu1:     .asciz "CPU.1 flag bits 12-15 (after POPF 0000h/F000h)"
s_cpu2:     .asciz "CPU.2 PUSH SP (SP - pushed value)"
s_cpu3:     .asciz "CPU.3 AAD 16 on 0102h (operand is the base)"
s_cpu4:     .asciz "CPU.4 CPU type"
s_bda1:     .asciz "BDA.1 INT 11h = equipment word 40:10h"
s_bda2:     .asciz "BDA.2 equipment bits (floppy, no FPU, CGA 80x25, no serial)"
s_bda3:     .asciz "BDA.3 memory size 40:13h (KB)"
s_bda4:     .asciz "BDA.4 INT 12h (KB)"
s_bda5:     .asciz "BDA.5 vector 08h segment"
s_bda6:     .asciz "BDA.6 vector 09h segment"
s_bda7:     .asciz "BDA.7 vector 13h segment"
s_bda8:     .asciz "BDA.8 vector 1Ah segment (ROM)"
s_pit1:     .asciz "PIT.1 channel 0 counts down"
s_pit2:     .asciz "PIT.2 latch holds the count (2 ms)"
s_pit3:    .asciz "PIT.3 channel 2 OUT low after mode 0 control word (61h bit 5)"
s_pit4:     .asciz "PIT.4 channel 2 gate low (61h bit 0) holds the count"
s_pit5:    .asciz "PIT.5 channel 2 gate high: OUT high within 10 ms (61h bit 5)"
s_pit6:     .asciz "PIT.6 channel 2 mode 3: OUT toggles (changes in 10 ms, count 1193)"
s_pit7:     .asciz "PIT.7 channel 2 mode 2: count reloads, never above 1193"
s_pit8:     .asciz "PIT.8 channel 2 mode 2: reloads in 5 ms"
s_pic1:     .asciz "PIC.1 master IMR write/read (A5h, 5Ah)"
s_pic2:     .asciz "PIC.2 master IMR restored"
s_pic3:     .asciz "PIC.3 IRQ 0 within 100 ms after STI"
s_pic4:     .asciz "PIC.4 IRQ 0 repeats after EOI (3 within 300 ms)"
s_pic5:     .asciz "PIC.5 ISR bit 0 in the handler / after EOI"
s_pic6:     .asciz "PIC.6 slave IMR write/read (A5h, 5Ah)"
s_pic7:     .asciz "PIC.7 slave IMR restored"
s_pic8:     .asciz "PIC.8 IRQ 8 (RTC periodic) as INT 70h, 2 within 100 ms"
s_pic9:     .asciz "PIC.9 RTC register C PF in the INT 70h handler"
s_kbd2:     .asciz "KBD.2 8042 self-test AAh"
s_kbd3:     .asciz "KBD.3 8042 command byte read (20h), written back (60h), read again"
s_kbd4:     .asciz "KBD.4 keyboard echo EEh"
s_kbd5:     .asciz "KBD.5 keyboard identify F2h: acknowledge"
s_kbd6:     .asciz "KBD.6 keyboard identify F2h: ID bytes (translated: AB41h, else AB83h)"
s_cmos1:    .asciz "CMOS.1 byte 3Fh write/read (A5h, 5Ah)"
s_cmos2:    .asciz "CMOS.2 byte 3Fh restored"
s_cmos3:    .asciz "CMOS.3 checksum 2Eh/2Fh over 10h-2Dh"
s_cmos4:    .asciz "CMOS.4 extended memory 17h/18h = INT 15h AH=88h (KB)"
s_cmos5:    .asciz "CMOS.5 RTC second changes (ms, PIT)"
s_a201:     .asciz "A20.1 A20 off: 0000:0500h mirrored at FFFF:0510h"
s_a202:     .asciz "A20.2 8042 output port bit 1 (D1h): A20 on"
s_a203:     .asciz "A20.3 8042 output port bit 1 cleared: A20 off"
s_a204:     .asciz "A20.4 port 92h bit 1: A20 on"
s_a205:     .asciz "A20.5 port 92h bit 1 cleared: A20 off"
s_a206:     .asciz "A20.6 8042 output port and port 92h restored"
s_a207:     .asciz "A20.7 A20 state restored"
s_bios1:    .asciz "BIOS.1 INT 10h AH=0Fh video mode"
s_bios2:    .asciz "BIOS.2 INT 10h AH=02h/03h cursor set/read (row 5, column 10)"
s_bios3:    .asciz "BIOS.3 INT 13h AH=08h drive 0: sectors per track"
s_bios4:    .asciz "BIOS.4 INT 13h AH=02h drive 0 sector 0: boot signature"
s_bios3c:   .asciz "BIOS.3 INT 13h AH=08h drive 80h: sectors per track"
s_bios4c:   .asciz "BIOS.4 INT 13h AH=02h drive 80h sector 0: MBR signature"
s_bios5:    .asciz "BIOS.5 INT 16h AH=01h keyboard buffer"
s_bios6:    .asciz "BIOS.6 INT 16h AH=05h key stored, AH=00h read"
s_bios7:    .asciz "BIOS.7 INT 1Ah AH=00h tick count rises (200 ms)"
s_bios8:    .asciz "BIOS.8 INT 1Ah AH=02h RTC hours/minutes (CX)"
s_bios9:    .asciz "BIOS.9 INT 1Ah AH=02h RTC seconds (DH)"
s_i151:     .asciz "I15.1 INT 15h AH=88h extended memory (KB)"
s_i152:     .asciz "I15.2 INT 15h AH=87h 1 KB to 100000h and back (equal bytes)"
s_i153:     .asciz "I15.3 INT 15h AH=86h 50000 us (PIT)"
s_i154:     .asciz "I15.4 INT 15h AH=C0h model byte"
s_i155:     .asciz "I15.5 INT 15h AH=89h protected mode: CS selector"
s_i156:     .asciz "I15.6 back to real mode (CMOS 0Fh = 05h, 40:67h)"
s_i157:     .asciz "I15.7 CMOS 0Fh cleared by the BIOS after the resume"
s_i158:     .asciz "I15.8 IRQ 0 runs again: tick count rises (200 ms)"
s_i159:     .asciz "I15.9 real-mode IVT unchanged (equal words of 512)"

    .p2align 1
/* ===================================================================================================== variables */
    .p2align 1
fails:      .word 0
cpu_flags:  .word 0
cpu_pushsp: .word 0
tb_prev:    .word 0
tb_lo:      .word 0
tb_hi:      .word 0
tb_stall:   .word 0
c0_prev:    .word 0
c0_el:      .word 0
c0_stall:   .word 0
m2_prev:    .word 0
m2_max:     .word 0
m2_reloads: .word 0
irq0_count: .word 0
irq8_count: .word 0
wait_target: .word 0
wait_lo:    .word 0
wait_hi:    .word 0
old08:      .word 0, 0
old70:      .word 0, 0
tb_lim_lo:  .word 0
tb_lim_hi:  .word 0
kb_cmd1:    .word 0
kb_cmd2:    .word 0
kb_self:    .word 0
kb_echo:    .word 0
kb_ack:     .word 0
kb_id:      .word 0
bios_cur:   .word 0
bios_tmp:   .word 0
bios_buf:   .word 0
bios_rtc:   .word 0
w_t0:       .word 0
w_t1:       .word 0
pm_cs:      .word 0
pm_ss:      .word 0
pm_sp:      .word 0
pm_vrow:    .word 0
pm_r67:     .word 0, 0
cpu_aad:    .byte 0
det_cpu:    .byte 0
opt_e9:     .byte 0
opt_expectfail: .byte 0
opt_c:      .byte 0
test_drive: .byte 0                 /* BIOS.3/BIOS.4: 0, or 80h with /C */
out_tty:    .byte 1
pa_bad:     .byte 0
group_ran:  .byte 0
port61_saved: .byte 0
tb_armed:   .byte 0
imr_saved:  .byte 0
imr2_saved: .byte 0
imr_read:   .byte 0
rtc_a_saved: .byte 0
rtc_b_saved: .byte 0
rtc_c_seen: .byte 0
isr_in:     .byte 0
isr_after:  .byte 0
kb_imr:     .byte 0
cm_saved:   .byte 0
cm_read:    .byte 0
a20_out:    .byte 0
a20_92:     .byte 0
a20_start:  .byte 0
a20_out_now: .byte 0
a20_92_now: .byte 0
a20_res:    .space 6
bios_page:  .byte 0
bios_sec:   .byte 0
pm_back:    .byte 0
pm_fallback: .byte 0
pm_out:     .byte 0
pm_92:      .byte 0
pm_imr1:    .byte 0
pm_imr2:    .byte 0
pm_0f:      .byte 0
pm_0f_after: .byte 0
out_char:   .byte 0, 0
sel_group:  .space 8
arg_bad:    .space 16
    .p2align 1
gdt87:      .space 48               /* INT 15h AH=87h: descriptors 10h (source) and 18h (target), the rest 0 */
gdt89:      .space 72               /* INT 15h AH=89h, see pm_gdt */

/* buffers behind the program (not part of the file): BUF0 the saved 1 KB at 100000h, BUF1 the pattern, BUF2 the copy
 * read back (I15.2); BIOS.4 reads the boot sector to prog_end (or prog_end + 200h, see there) */
    .p2align 4
prog_end:
    .set BUF0, prog_end
    .set BUF1, prog_end + 0x400
    .set BUF2, prog_end + 0x800
