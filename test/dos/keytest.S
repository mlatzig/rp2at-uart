/* keytest.S - KEYTEST.COM, the keyboard check of RP2AT-UART phase T (test/dos/README.md "KEYTEST.COM"). GNU as
 * (AT&T syntax, .code16), linked at 100h and copied out as a flat binary by CMakeLists.txt (like rtcshow.S).
 *
 * Usage: KEYTEST [/E9] [/Q] [/X]
 * One line per key, read with INT 16h AH=10h (extended keyboard read) and, right after it, AH=12h (extended shift
 * status), so the status bits are those of the moment the key was fetched:
 *   KEY 4B00 0002 .      AX of AH=10h (scan code, character), AX of AH=12h (AL = 40:17h, AH = 40:18h | the right
 *                        Ctrl/Alt bits), the character (".", if AL is not 20h-7Eh)
 * Status bits (AL): 01 right Shift, 02 left Shift, 04 Ctrl, 08 Alt, 10 Scroll, 20 Num, 40 Caps, 80 Ins.
 * Esc twice in a row ends the program (ERRORLEVEL 0). /E9: every line to port E9h as well (E9h first). /Q: no screen
 * output (the lines only to port E9h with /E9; fast, so a burst of keys is read before the shift status moves on).
 * /X: at the end "[exit 0]" on port E9h only (it ends the host runner / the test build). Only 8086 instructions; everything lives in .text (cmake/pctest_sections.cmake). */
    .code16
    .arch i8086
    .text
    .globl _start

_start:
    cld
    call parse_args
    movw $s_head, %si
    call emit_z
1:  movb $0x10, %ah                 /* wait for a key */
    int $0x16
    movw %ax, key_ax
    movb $0x12, %ah                 /* the shift status as it is now */
    int $0x16
    movw %ax, key_st
    movw $s_key, %si
    call emit_z
    movw key_ax, %ax
    call emit_hex4
    movw $s_blank, %si
    call emit_z
    movw key_st, %ax
    call emit_hex4
    movw $s_blank, %si
    call emit_z
    movb key_ax, %al                /* the character, "." if not printable */
    cmpb $0x20, %al
    jb 2f
    cmpb $0x7E, %al
    jbe 3f
2:  movb $'.', %al
3:  movb %al, two_txt
    movb $0, two_txt + 1
    movw $two_txt, %si
    call emit_z
    movw $s_crlf, %si
    call emit_z
    cmpw $0x011B, key_ax            /* Esc Esc ends */
    jne 4f
    cmpb $1, last_esc
    je done
    movb $1, last_esc
    jmp 5f
4:  movb $0, last_esc
5:  jmp 1b
done:
    cmpb $0, opt_x
    je 6f
    movb $0, out_tty
    movb $1, opt_e9
    movw $s_exit, %si
    call emit_z
6:  movw $0x4C00, %ax
    int $0x21

/* emit_hex4: AX as four hex digits. Keeps all registers. */
emit_hex4:
    push %ax
    push %cx
    push %si
    movw %ax, %cx
    movb %ch, %al
    call hex_byte
    movb %cl, %al
    call hex_byte
    pop %si
    pop %cx
    pop %ax
    ret

/* hex_byte: AL as two hex digits through emit_z. Keeps all registers but AX. */
hex_byte:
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
    movb $0, two_txt + 2
    movw $two_txt, %si
    call emit_z
    pop %si
    pop %cx
    ret

/* hex_nib: AL low nibble -> ASCII hex digit in AL (AH kept) */
hex_nib:
    andb $0x0F, %al
    addb $'0', %al
    cmpb $'9', %al
    jbe 1f
    addb $7, %al
1:  ret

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

/* parse_args: the command tail (PSP 80h): "/E9" sets opt_e9, "/Q" clears out_tty, "/X" sets opt_x (any case) */
parse_args:
    movw $0x81, %si
    movb 0x80, %cl
    xorb %ch, %ch
1:  jcxz 9f
    lodsb
    decw %cx
    cmpb $'/', %al
    jne 1b
    jcxz 9f
    movb (%si), %al
    andb $0xDF, %al
    cmpb $'X', %al
    jne 2f
    movb $1, opt_x
    jmp 1b
2:  cmpb $'Q', %al
    jne 3f
    movb $0, out_tty
    jmp 1b
3:  cmpb $'E', %al
    jne 1b
    cmpw $2, %cx
    jb 1b
    cmpb $'9', 1(%si)
    jne 1b
    movb $1, opt_e9
    jmp 1b
9:  ret

s_head:     .asciz "KEYTEST - press keys, Esc Esc ends\r\n"
s_key:      .asciz "KEY "
s_blank:    .asciz " "
s_crlf:     .asciz "\r\n"
s_exit:     .asciz "[exit 0]\r\n"
two_txt:    .asciz "XXX"
opt_e9:     .byte 0
opt_x:      .byte 0
out_tty:    .byte 1
last_esc:   .byte 0
key_ax:     .word 0
key_st:     .word 0
