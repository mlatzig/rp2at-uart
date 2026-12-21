/* rtcshow.S - RTCSHOW.COM, the date/time check of the battery clock (usage: test/dos/README.md "RTCSHOW.COM").
 * GNU as (AT&T syntax, .code16), linked at 100h and copied out as a flat binary by CMakeLists.txt (like pctest.S).
 *
 * Usage: RTCSHOW [/E9] [/X]
 * One line with what DOS (INT 21h AH=2Ah date, AH=2Ch time) and the BIOS (INT 1Ah AH=04h date, AH=02h time: the CMOS
 * clock) say:
 *   RTCSHOW DOS 2026-11-20 14:03:07 BIOS 2026-11-20 14:03:07
 *   RTCSHOW DOS 2026-11-20 14:03:07 BIOS error             (INT 1Ah returned CF = 1)
 * through INT 21h AH=40h (handle 1); with /E9 to port E9h as well (E9h first). /X: at the end
 * "[exit N]" on port E9h only (N = ERRORLEVEL) - it ends the host runner / the test build. ERRORLEVEL 0, 1 after
 * "BIOS error". Only 8086 instructions (AAM is one); everything lives in .text (cmake/pctest_sections.cmake). */
    .code16
    .arch i8086
    .text
    .globl _start

_start:
    cld
    call parse_args
    movw $s_head, %si
    call emit_z
    movb $0x2A, %ah                 /* DOS date: CX year, DH month, DL day */
    int $0x21
    movw %cx, %ax
    call emit_dec
    movw $s_dash, %si
    call emit_z
    movb %dh, %al
    call emit_dec2
    movw $s_dash, %si
    call emit_z
    movb %dl, %al
    call emit_dec2
    movw $s_blank, %si
    call emit_z
    movb $0x2C, %ah                 /* DOS time: CH hour, CL minute, DH second */
    int $0x21
    movb %ch, %al
    call emit_dec2
    movw $s_colon, %si
    call emit_z
    movb %cl, %al
    call emit_dec2
    movw $s_colon, %si
    call emit_z
    movb %dh, %al
    call emit_dec2
    movw $s_bios, %si
    call emit_z
    movb $0x04, %ah                 /* BIOS date (BCD): CH century, CL year, DH month, DL day */
    int $0x1A
    jc .Lbad
    movb %ch, %al
    call emit_bcd
    movb %cl, %al
    call emit_bcd
    movw $s_dash, %si
    call emit_z
    movb %dh, %al
    call emit_bcd
    movw $s_dash, %si
    call emit_z
    movb %dl, %al
    call emit_bcd
    movw $s_blank, %si
    call emit_z
    movb $0x02, %ah                 /* BIOS time (BCD): CH hour, CL minute, DH second */
    int $0x1A
    jc .Lbad
    movb %ch, %al
    call emit_bcd
    movw $s_colon, %si
    call emit_z
    movb %cl, %al
    call emit_bcd
    movw $s_colon, %si
    call emit_z
    movb %dh, %al
    call emit_bcd
    movw $s_crlf, %si
    call emit_z
    xorb %al, %al
    jmp finish
.Lbad:
    movw $s_error, %si
    call emit_z
    movb $1, %al
/* finish: AL = ERRORLEVEL; with /X "[exit N]" to port E9h only */
finish:
    cmpb $0, opt_x
    je 1f
    push %ax
    movb $0, out_tty
    movb $1, opt_e9
    movw $s_exit_open, %si
    call emit_z
    xorb %ah, %ah
    call emit_dec
    movw $s_exit_close, %si
    call emit_z
    pop %ax
1:  movb $0x4C, %ah
    int $0x21

/* emit_dec2: AL (0..99) as two decimal digits. Keeps all registers. */
emit_dec2:
    push %ax
    push %si
    aam                             /* AH = AL / 10, AL = AL % 10 */
    addw $0x3030, %ax
    movb %ah, two_txt
    movb %al, two_txt + 1
    movw $two_txt, %si
    call emit_z
    pop %si
    pop %ax
    ret

/* emit_bcd: AL as two hex digits (a BCD byte prints as its decimal value). Keeps all registers. */
emit_bcd:
    push %ax
    push %cx
    push %si
    movb %al, %ah
    movb $4, %cl
    shrb %cl, %al
    call hex_nib
    movb %al, two_txt
    movb %ah, %al
    call hex_nib
    movb %al, two_txt + 1
    movw $two_txt, %si
    call emit_z
    pop %si
    pop %cx
    pop %ax
    ret

/* hex_nib: AL low nibble -> ASCII hex digit in AL */
hex_nib:
    andb $0x0F, %al
    addb $'0', %al
    cmpb $'9', %al
    jbe 1f
    addb $7, %al
1:  ret

/* emit_dec: AX as unsigned decimal. Keeps all registers. */
emit_dec:
    push %ax
    push %cx
    push %dx
    push %di
    push %si
    movw $num_end, %di
    movw $10, %cx
1:  xorw %dx, %dx
    divw %cx
    addb $'0', %dl
    decw %di
    movb %dl, (%di)
    orw %ax, %ax
    jnz 1b
    movw %di, %si
    call emit_z
    pop %si
    pop %di
    pop %dx
    pop %cx
    pop %ax
    ret

/* emit_z: the zero-terminated text at SI, with /E9 to port E9h first, then through INT 21h AH=40h (stdout, while
 * out_tty is set). Keeps all registers. */
emit_z:
    push %ax
    push %bx
    push %cx
    push %dx
    push %si
    movw %si, %dx
    xorw %cx, %cx
1:  cmpb $0, (%si)
    je 2f
    incw %si
    incw %cx
    jmp 1b
2:  movw %dx, %si
    cmpb $0, opt_e9
    je 4f
    jcxz 4f
    push %cx
3:  lodsb
    outb %al, $0xE9
    loop 3b
    pop %cx
4:  cmpb $0, out_tty
    je 5f
    jcxz 5f
    movw $1, %bx
    movb $0x40, %ah
    int $0x21
5:  pop %si
    pop %dx
    pop %cx
    pop %bx
    pop %ax
    ret

/* parse_args: the command tail (PSP 80h): "/E9" sets opt_e9, "/X" sets opt_x (any case) */
parse_args:
    movw $0x81, %si
    movb 0x80, %cl
    xorb %ch, %ch
1:  jcxz 4f
    lodsb
    decw %cx
    cmpb $'/', %al
    jne 1b
    jcxz 4f
    movb (%si), %al
    andb $0xDF, %al
    cmpb $'X', %al
    jne 2f
    movb $1, opt_x
    jmp 1b
2:  cmpb $'E', %al
    jne 1b
    cmpw $2, %cx
    jb 1b
    cmpb $'9', 1(%si)
    jne 1b
    movb $1, opt_e9
    jmp 1b
4:  ret

s_head:     .asciz "RTCSHOW DOS "
s_bios:     .asciz " BIOS "
s_dash:     .asciz "-"
s_colon:    .asciz ":"
s_blank:    .asciz " "
s_crlf:     .asciz "\r\n"
s_error:    .asciz "error\r\n"
s_exit_open: .asciz "[exit "
s_exit_close: .asciz "]\r\n"
two_txt:    .asciz "XX"
opt_e9:     .byte 0
opt_x:      .byte 0
out_tty:    .byte 1
num_buf:    .ascii "     "
num_end:    .byte 0
