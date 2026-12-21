/* cpubench.S - CPUBENCH.COM, a small CPU speed benchmark of the test floppy (usage: test/dos/README.md).
 * GNU as (AT&T syntax, .code16), linked at 100h and copied out as a flat binary by CMakeLists.txt (like pctest.S).
 *
 * Usage: CPUBENCH [/E9]
 * Waits for an edge of the BIOS tick counter (40:6Ch), then runs a fixed loop (per pass: MOV/ADD/XOR on registers, a
 * read and a write in a 4 KB buffer, one LOOP) until 91 ticks (about 5 s) have passed, and prints
 * "CPUBENCH <n> loops/s" (n = passes / 5, decimal, 32 bit). The output goes through INT 21h AH=40h and, with /E9, to
 * port E9h as well (the test channel of the host runner). No "[exit]" line - PCTEST ends the run after it.
 * Only 8086 instructions; everything lives in .text (only .text is copied into the .COM file). The 4 KB buffer and
 * the digits lie behind the program (prog_end), inside the 64 KB of the .COM segment. */
    .code16
    .arch i8086
    .text
    .globl _start

    .set TICKS, 91                  /* 91 * 54.9254 ms = 4.998 s */
    .set INNER, 256                 /* passes between two tick checks */

_start:
    cld
    call parse_args
    sti
    movw $0x40, %ax
    movw %ax, %es
    movw %es:0x6C, %ax              /* wait for a tick edge */
1:  movw %es:0x6C, %bx
    cmpw %ax, %bx
    je 1b
    movw %bx, t_start
    xorw %bp, %bp                   /* BP = outer counter (low), cnt_hi = high word */
    movw $0, cnt_hi
    movw $1, %si
    movw $0x5A5A, %di
outer:
    movw $INNER, %cx
inner:
    movw $0x1234, %ax
    addw %si, %ax
    xorw %di, %ax
    movw %ax, %bx
    andw $0x0FFE, %bx               /* even offset into the 4 KB buffer */
    movw prog_end(%bx), %dx
    addw %dx, %ax
    movw %ax, prog_end(%bx)
    addw $3, %si
    xorw %ax, %di
    loop inner
    incw %bp
    jnz 2f
    incw cnt_hi
2:  movw %es:0x6C, %ax
    subw t_start, %ax
    cmpw $TICKS, %ax
    jb outer
    /* passes = (cnt_hi:BP) * 256 -> DX:AX; n = passes / 5 */
    movw cnt_hi, %ax
    movb %al, %dh
    movw %bp, %ax
    movb %ah, %dl
    movb %al, %ah
    movb $0, %al
    movw $5, %cx
    call div32
    /* decimal digits backwards from out_end */
    movw $out_end, %di
    movw $10, %cx
3:  call div32
    addb $'0', %bl
    decw %di
    movb %bl, (%di)
    movw %dx, %bx
    orw %ax, %bx
    jnz 3b
    movw %di, num_ptr
    movw $out_end, %bx
    subw %di, %bx
    movw %bx, num_len
    movw $s_head, %si
    movw $s_head_len, %cx
    call emit
    movw num_ptr, %si
    movw num_len, %cx
    call emit
    movw $s_tail, %si
    movw $s_tail_len, %cx
    call emit
    movw $0x4C00, %ax
    int $0x21

/* div32: DX:AX / CX -> DX:AX quotient, BL remainder (low byte; CX <= 255). */
div32:
    push %ax
    movw %dx, %ax
    xorw %dx, %dx
    divw %cx
    movw %ax, %bx                   /* high quotient word */
    pop %ax
    divw %cx                        /* DX = remainder of the high step : AX */
    xchgw %bx, %dx                  /* DX = high quotient, BX = remainder */
    ret

/* emit: CX bytes at SI through INT 21h AH=40h (stdout) and, with /E9, to port E9h. Keeps all registers. */
emit:
    push %ax
    push %bx
    push %cx
    push %dx
    push %si
    movw %si, %dx
    movw %cx, %ax
    pushw %ax
    movw $1, %bx
    movb $0x40, %ah
    int $0x21
    popw %cx
    cmpb $0, opt_e9
    je 5f
4:  lodsb
    outb %al, $0xE9
    loop 4b
5:  pop %si
    pop %dx
    pop %cx
    pop %bx
    pop %ax
    ret

/* parse_args: sets opt_e9 if the command tail (PSP 80h) holds "/E9" (any case). */
parse_args:
    movw $0x81, %si
    movb 0x80, %cl
    xorb %ch, %ch
    jcxz 9f
6:  lodsb
    cmpb $'/', %al
    jne 8f
    cmpw $3, %cx
    jb 9f
    movb (%si), %al
    andb $0xDF, %al
    cmpb $'E', %al
    jne 8f
    cmpb $'9', 1(%si)
    jne 8f
    movb $1, opt_e9
    ret
8:  loop 6b
9:  ret

s_head:     .ascii "CPUBENCH "
    .set s_head_len, . - s_head
s_tail:     .ascii " loops/s\r\n"
    .set s_tail_len, . - s_tail
opt_e9:     .byte 0
t_start:    .word 0
cnt_hi:     .word 0
num_ptr:    .word 0
num_len:    .word 0
prog_end:
    .set out_end, prog_end + 4096 + 16
