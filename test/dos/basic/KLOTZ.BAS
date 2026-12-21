10 REM ================================================================
20 REM KLOTZ - an original falling-blocks game for the rp2at-uart boot floppy
30 REM Part of RP2AT-UART, MIT licence (LICENSE\RP2ATU.TXT)
40 REM
50 REM Keys: Left/Right move, Up turn, Down faster, Space drop,
60 REM       P pause, Esc or Q quit.
70 REM The field has 12 columns and 20 rows; every cell is two characters
80 REM wide. The pieces (3 and 4 cells) are read from the DATA lines at
90 REM the end - add your own there. Rows cleared together score more,
100 REM every 10 rows the pieces fall faster.
110 REM
120 REM GW-BASIC is an interpreter and the PC is slow, so the program
130 REM redraws only the cells that change and keeps every test short.
140 REM The clock is the BIOS tick counter at 0040:006C (18.2 ticks a
150 REM second): integer arithmetic, no midnight wrap, any GW-BASIC build.
160 REM INKEY$ of this build does not return the arrow keys: key trapping.
170 REM ================================================================
180 DEFINT A-Z
190 KEY OFF: SCREEN 0: WIDTH 80: COLOR 7, 0: CLS
200 REM ---- the field ----
210 REM F(c, r): columns 2-13 and rows 0-23 are the field (rows 0-3 are
220 REM hidden above the frame); columns 0-1, 14-18 and rows 24-27 are
230 REM walls, so a test for a free cell needs no range check. A cell holds
240 REM its colour, 0 = empty. RC(r) counts the filled cells of row r.
250 DIM F(18, 27), RC(23), FR(23)
260 FOR RW = 0 TO 27: FOR C = 0 TO 18: F(C, RW) = 1: NEXT C, RW
270 REM ---- read the pieces and build their four rotations ----
280 READ NP: REM number of pieces
290 DIM SZ(NP - 1), NC(NP - 1), PC(NP - 1), PX(NP - 1, 3, 3), PY(NP - 1, 3, 3)
300 FOR P = 0 TO NP - 1: READ N$, PC(P), SZ(P), NC(P)
310 FOR I = 0 TO 3: IF I < NC(P) THEN READ PX(P, 0, I), PY(P, 0, I)
320 REM a 3-cell piece repeats its last cell, so every test looks at 4
330 IF I = NC(P) THEN PX(P, 0, I) = PX(P, 0, I - 1): PY(P, 0, I) = PY(P, 0, I - 1)
340 NEXT I
350 FOR R = 1 TO 3: FOR I = 0 TO 3
360 REM clockwise turn inside the SZ x SZ box: (x,y) -> (SZ-1-y, x)
370 PX(P, R, I) = SZ(P) - 1 - PY(P, R - 1, I): PY(P, R, I) = PX(P, R - 1, I)
380 NEXT I, R, P
390 B$ = CHR$(219) + CHR$(219): REM a filled cell
400 E$ = " " + CHR$(250): REM an empty cell (small dot)
410 ER$ = "": FOR I = 1 TO 12: ER$ = ER$ + E$: NEXT I: REM an empty row
420 DEF SEG = &H40: REM PEEK(&H6C) = low byte of the BIOS tick counter
430 RANDOMIZE PEEK(&H6C) + 256 * (PEEK(&H6D) AND 127)
440 REM arrow keys: the traps queue their scancodes in KQ$
450 ON KEY(11) GOSUB 1240: ON KEY(12) GOSUB 1210: ON KEY(13) GOSUB 1220: ON KEY(14) GOSUB 1230
460 KEY(11) ON: KEY(12) ON: KEY(13) ON: KEY(14) ON
1000 REM ---- new game ----
1010 FOR RW = 0 TO 23: RC(RW) = 0: FOR C = 2 TO 13: F(C, RW) = 0: NEXT C, RW
1020 S! = 0: LN = 0: LV = 1: GV = 0: QT = 0: KQ$ = ""
1030 DL = 14: REM ticks per step: 14 = 0.77 s at level 1
1040 GOSUB 5000: REM screen layout
1050 NN = INT(RND * NP): GOSUB 6000: REM first piece
1100 REM ---- main loop: one key, then gravity by the tick counter ----
1105 IF GV THEN 8000: REM game over first: no key moves the last piece
1110 IF KQ$ = "" THEN K$ = INKEY$ ELSE K$ = CHR$(0) + LEFT$(KQ$, 1): KQ$ = MID$(KQ$, 2)
1120 IF K$ <> "" THEN GOSUB 1300: IF QT THEN 9500
1130 IF GV THEN 8000: REM the key may have ended the game: no gravity step after it
1140 TK = PEEK(&H6C): REM ticks since the last step, modulo 256
1150 IF ((TK - T0 + 256) AND 255) >= DL THEN T0 = TK: GOSUB 1400
1160 GOTO 1105
1200 REM ---- arrow key traps (at most 8 keys wait); the letters are the
1205 REM scancodes other BASICs return after CHR$(0) in INKEY$ ----
1210 IF LEN(KQ$) < 8 THEN KQ$ = KQ$ + "K": REM Left
1215 RETURN
1220 IF LEN(KQ$) < 8 THEN KQ$ = KQ$ + "M": REM Right
1225 RETURN
1230 IF LEN(KQ$) < 8 THEN KQ$ = KQ$ + "P": REM Down
1235 RETURN
1240 IF LEN(KQ$) < 8 THEN KQ$ = KQ$ + "H": REM Up
1245 RETURN
1300 REM ---- one key; extended keys arrive as CHR$(0) + scancode ----
1310 K = ASC(RIGHT$(K$, 1)): IF LEN(K$) = 2 THEN K = K + 256
1320 IF K = 331 THEN TX = X - 1: TY = Y: TR = R: GOSUB 2500: RETURN
1330 IF K = 333 THEN TX = X + 1: TY = Y: TR = R: GOSUB 2500: RETURN
1340 IF K = 328 THEN GOSUB 2700: RETURN
1350 IF K = 336 THEN GOSUB 1400: T0 = PEEK(&H6C): RETURN
1360 IF K = 32 THEN GOSUB 1500: RETURN
1370 IF K = 27 OR K = 81 OR K = 113 THEN QT = 1: RETURN
1380 IF K = 80 OR K = 112 THEN GOSUB 1600
1390 RETURN
1400 REM ---- one step down; the piece lands when it cannot fall ----
1410 TX = X: TY = Y + 1: TR = R: GOSUB 2500
1420 IF OK = 0 THEN GOSUB 7000
1430 RETURN
1500 REM ---- Space: drop to the bottom, 1 point per row fallen ----
1510 TX = X: TY = Y: TR = R
1520 TY = TY + 1: GOSUB 2000: IF OK THEN 1520
1530 TY = TY - 1: D = TY - Y: IF D > 0 THEN GOSUB 2520: S! = S! + D
1540 GOSUB 7000: RETURN
1600 REM ---- P: pause until any key ----
1610 COLOR 14, 0: LOCATE 24, 25: PRINT "Paused - press any key";
1620 IF INKEY$ = "" AND KQ$ = "" THEN 1620
1630 KQ$ = "": LOCATE 24, 25: PRINT SPACE$(22); : T0 = PEEK(&H6C): RETURN
2000 REM ---- does piece P fit at TX,TY in rotation TR? -> OK = -1 or 0 ----
2010 OK = (F(TX + PX(P, TR, 0), TY + PY(P, TR, 0)) OR F(TX + PX(P, TR, 1), TY + PY(P, TR, 1)) OR F(TX + PX(P, TR, 2), TY + PY(P, TR, 2)) OR F(TX + PX(P, TR, 3), TY + PY(P, TR, 3))) = 0
2020 RETURN
2100 REM ---- draw piece P (rotation R) at X,Y in colour C; C = 0 erases ----
2110 IF C THEN COLOR C, 0: Z$ = B$ ELSE COLOR 8, 0: Z$ = E$
2120 FOR I = 0 TO NC(P) - 1
2130 CY = Y + PY(P, R, I): IF CY >= 4 THEN LOCATE CY - 1, 17 + 2 * (X + PX(P, R, I)): PRINT Z$;
2140 NEXT I: RETURN
2500 REM ---- move the piece to TX,TY,TR if it fits there ----
2510 GOSUB 2000: IF OK = 0 THEN RETURN
2520 C = 0: GOSUB 2100: REM erase at the old place, draw at the new one
2530 X = TX: Y = TY: R = TR: C = PC(P): GOSUB 2100: RETURN
2700 REM ---- Up: turn clockwise; near a wall try 0, -1, +1, -2, +2 columns ----
2710 TR = (R + 1) MOD 4: TY = Y: OK = 0
2720 FOR KI = 0 TO 4: TX = X + ((KI + 1) \ 2) * (1 - 2 * (KI MOD 2))
2730 IF TX >= 0 THEN GOSUB 2000: IF OK THEN KI = 4
2740 NEXT KI
2750 IF OK THEN GOSUB 2520
2760 RETURN
3000 REM ---- redraw the field rows R1 to R2 (start, after cleared rows) ----
3010 REM cells of one colour are collected in Z$ and printed together
3015 IF R1 < 4 THEN R1 = 4
3020 FOR RW = R1 TO R2: LOCATE RW - 1, 21
3030 IF RC(RW) = 0 THEN COLOR 8, 0: PRINT ER$; : GOTO 3080
3040 LC = F(2, RW): Z$ = ""
3050 FOR C = 2 TO 13: V = F(C, RW): IF V <> LC THEN GOSUB 3100: LC = V
3060 IF V THEN Z$ = Z$ + B$ ELSE Z$ = Z$ + E$
3070 NEXT C: GOSUB 3100
3080 NEXT RW: RETURN
3100 IF LC THEN COLOR LC, 0 ELSE COLOR 8, 0
3110 PRINT Z$; : Z$ = "": RETURN
3500 REM ---- the next piece in the NEXT box ----
3510 COLOR 7, 0: FOR RW = 7 TO 10: LOCATE RW, 57: PRINT SPACE$(12); : NEXT RW
3520 COLOR PC(NN), 0: FOR I = 0 TO NC(NN) - 1
3530 LOCATE 7 + PY(NN, 0, I), 63 - SZ(NN) + 2 * PX(NN, 0, I): PRINT B$;
3540 NEXT I: RETURN
4000 REM ---- score, rows and level ----
4010 COLOR 15, 0: LOCATE 14, 62: PRINT USING "#########"; S!;
4020 LOCATE 15, 62: PRINT USING "#########"; LN;
4030 LOCATE 16, 62: PRINT USING "#########"; LV; : RETURN
5000 REM ---- screen layout: field frame, title, preview, score, keys ----
5010 COLOR 7, 0: CLS: LOCATE , , 0
5020 COLOR 3, 0: BT = 2: BB = 23: BL = 20: BR = 45: GOSUB 5500
5030 R1 = 4: R2 = 23: GOSUB 3000: REM the empty field
5040 COLOR 3, 0: BT = 2: BB = 4: BL = 50: BR = 75: GOSUB 5500
5050 COLOR 14, 0: LOCATE 3, 60: PRINT "KLOTZ";
5060 COLOR 3, 0: BT = 6: BB = 11: GOSUB 5500
5070 COLOR 15, 0: LOCATE 6, 59: PRINT " NEXT ";
5080 COLOR 3, 0: BT = 13: BB = 17: GOSUB 5500
5090 COLOR 7, 0: LOCATE 14, 53: PRINT "Score"; : LOCATE 15, 53: PRINT "Rows";
5100 LOCATE 16, 53: PRINT "Level"; : GOSUB 4000
5110 COLOR 7, 0: LOCATE 19, 51: PRINT "Clear rows together";
5120 LOCATE 20, 51: PRINT "for more points.";
5130 LOCATE 21, 51: PRINT "Faster every 10 rows.";
5140 COLOR 11, 0: LOCATE 3, 2: PRINT "Keys";
5150 COLOR 7, 0: LOCATE 5, 2: PRINT "Left/Right move";
5160 LOCATE 6, 2: PRINT "Up         turn"; : LOCATE 7, 2: PRINT "Down       faster";
5170 LOCATE 8, 2: PRINT "Space      drop"; : LOCATE 9, 2: PRINT "P          pause";
5180 LOCATE 10, 2: PRINT "Esc or Q   quit";
5190 RETURN
5500 REM ---- double-line frame from row BT, column BL to row BB, column BR ----
5510 LOCATE BT, BL: PRINT CHR$(201); STRING$(BR - BL - 1, 205); CHR$(187);
5520 FOR RW = BT + 1 TO BB - 1: LOCATE RW, BL: PRINT CHR$(186); : LOCATE RW, BR: PRINT CHR$(186); : NEXT RW
5530 LOCATE BB, BL: PRINT CHR$(200); STRING$(BR - BL - 1, 205); CHR$(188); : RETURN
6000 REM ---- the previewed piece becomes the current one; GV = 1 if blocked ----
6010 P = NN: NN = INT(RND * NP): R = 0
6020 X = 2 + (12 - SZ(P)) \ 2: Y = 3
6030 TX = X: TY = Y: TR = R: GOSUB 2000
6040 IF OK = 0 THEN GV = 1: RETURN
6050 C = PC(P): GOSUB 2100: GOSUB 3500: T0 = PEEK(&H6C): RETURN
7000 REM ---- the piece lands: store it, clear full rows, next piece ----
7010 FOR I = 0 TO NC(P) - 1: CY = Y + PY(P, R, I): F(X + PX(P, R, I), CY) = PC(P)
7020 RC(CY) = RC(CY) + 1: IF CY < 4 THEN GV = 1: REM above the field: game over
7030 NEXT I
7040 N = 0: MX = 0: REM full rows among the rows of the piece, MX = lowest
7050 FOR RW = Y TO Y + 3: IF RW <= 23 THEN IF RC(RW) = 12 THEN FR(RW) = 1: N = N + 1: MX = RW
7060 NEXT RW
7100 IF N = 0 THEN 7300
7110 COLOR 15, 0: REM flash the full rows white for a moment
7120 FOR RW = Y TO MX: IF FR(RW) THEN LOCATE RW - 1, 21: PRINT STRING$(24, 219);
7130 NEXT RW
7140 TK = PEEK(&H6C): WHILE ((PEEK(&H6C) - TK + 256) AND 255) < 4: WEND
7150 REM move the other rows down, from the lowest full row up; the filled
7155 REM rows always lie on top of each other, so the first empty row ends it
7160 W = MX: RW = MX
7170 IF RC(RW) = 0 THEN 7210
7180 IF FR(RW) THEN FR(RW) = 0: GOTO 7200
7190 IF W <> RW THEN RC(W) = RC(RW): FOR C = 2 TO 13: F(C, W) = F(C, RW): NEXT C
7195 W = W - 1
7200 RW = RW - 1: IF RW >= 0 THEN 7170
7210 REM the N rows above W are empty now
7220 FOR RW = W - N + 1 TO W: RC(RW) = 0: FOR C = 2 TO 13: F(C, RW) = 0: NEXT C, RW
7230 REM score: 1 row 10, 2 rows 30, 3 rows 60, 4 rows 100 - times the level
7240 S! = S! + 10 * (N * (N + 1) \ 2) * LV: LN = LN + N
7250 IF 1 + LN \ 10 > LV THEN LV = 1 + LN \ 10: DL = 15 - LV: IF DL < 2 THEN DL = 2
7260 R1 = W - N + 1: R2 = MX: GOSUB 3000: REM redraw the rows that changed
7300 GOSUB 4000: IF GV = 0 THEN GOSUB 6000
7310 RETURN
8000 REM ---- game over: score, play again? ----
8010 COLOR 15, 4: BT = 9: BB = 15: BL = 22: BR = 43: GOSUB 5500
8020 FOR RW = 10 TO 14: LOCATE RW, 23: PRINT SPACE$(20); : NEXT RW
8030 LOCATE 10, 28: PRINT "GAME  OVER";
8040 LOCATE 12, 25: PRINT "Score"; : PRINT USING "#########"; S!;
8050 LOCATE 14, 24: PRINT "Play again? (Y/N)";
8060 WHILE INKEY$ <> "": WEND: KQ$ = "": REM forget keys pressed during the game
8070 K$ = INKEY$: IF K$ = "" THEN 8070
8080 IF K$ = "Y" OR K$ = "y" THEN 1000
8090 IF K$ = "N" OR K$ = "n" OR K$ = "Q" OR K$ = "q" OR K$ = CHR$(27) THEN 9500
8100 GOTO 8070
9500 REM ---- back to BASIC ----
9510 KEY(11) OFF: KEY(12) OFF: KEY(13) OFF: KEY(14) OFF
9520 COLOR 7, 0: CLS: LOCATE 1, 1, 1: KEY ON: DEF SEG
9530 PRINT "Thanks for playing KLOTZ. Score:"; S!
9540 END
9900 REM ---- the pieces ----
9910 REM First the number of pieces, then for every piece: name, colour,
9920 REM box size (2-4), number of cells (3 or 4) and the cells as x,y
9930 REM inside the box (0,0 = top left). Up turns the piece in its box.
9940 DATA 7
9950 DATA "Bar3", 10, 3, 3, 0,1, 1,1, 2,1
9960 DATA "Corner", 15, 2, 3, 0,0, 0,1, 1,1
9970 DATA "Block", 12, 2, 4, 0,0, 1,0, 0,1, 1,1
9980 DATA "Tee", 11, 3, 4, 0,1, 1,1, 2,1, 1,2
9990 DATA "Hook", 9, 3, 4, 1,0, 1,1, 1,2, 2,2
10000 DATA "Step", 13, 3, 4, 1,1, 2,1, 0,2, 1,2
10010 DATA "Bar4", 6, 4, 4, 0,1, 1,1, 2,1, 3,1
