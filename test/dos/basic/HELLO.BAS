10 REM HELLO.BAS - a first GW-BASIC program for the rp2at-uart boot floppy
20 REM Part of RP2AT-UART, MIT licence (LICENSE\RP2ATU.TXT)
30 REM Try: change the colours (COLOR foreground, background) and RUN again.
40 COLOR 14, 1: CLS
50 PRINT "Hello, World!"
60 PRINT
70 INPUT "What is your name"; N$
80 COLOR 10: PRINT "Nice to meet you, "; N$; "!"
90 COLOR 7: PRINT
100 PRINT "Next: LOAD "; CHR$(34); "KLOTZ"; CHR$(34); " and RUN plays a falling-blocks game."
110 COLOR 7, 0
120 END
