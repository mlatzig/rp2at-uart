@ECHO OFF
REM Starts GW-BASIC in A:\BASIC, so LOAD "KLOTZ" finds the programs there; back in A:\ afterwards.
CD \BASIC
GWBASIC.EXE %1 %2 %3 %4
CD \
