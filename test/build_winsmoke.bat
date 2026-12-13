@echo off
rem ===== window-size memory acceptance probe (MANUAL: it pops windows) =====
rem Builds two exes under obj\test\:
rem   winsmoke_target.exe  a plain window in ANOTHER process (the probe cannot
rem                        target its own process - that is the product rule)
rem   winsmoke.exe         saves that window's size, moves/resizes it, restores,
rem                        then compares the DWM visual rect edge by edge
rem
rem Why manual: it really creates windows and moves the mouse cursor, so it is not
rem part of build_nav/build_test. It runs inside the test sandbox banner (top-left)
rem and can be aborted with Esc; windows/size choices are the ones the sandbox
rem header defines. Run from the repo root:  obj\test\winsmoke.exe
rem
rem What it pins that unit tests cannot: the "measure the visual (DWM) rect, write
rem the window rect" delta conversion - if that is off, every restore shrinks the
rem window by the invisible border.
setlocal
call "%~dp0..\build_env.bat"
if errorlevel 1 exit /b 1

if not exist "obj\test" mkdir obj\test

cl /nologo /O2 /W4 /MT /utf-8 /DUNICODE /D_UNICODE /TP ^
   /Foobj\ /Feobj\test\winsmoke_target.exe test\winsmoke_target.c ^
   /link user32.lib gdi32.lib /SUBSYSTEM:CONSOLE
if errorlevel 1 exit /b 1

cl /nologo /O2 /W4 /MT /utf-8 /DUNICODE /D_UNICODE /TP /Isrc ^
   /Foobj\ /Feobj\test\winsmoke.exe test\winsmoke.c ^
   src\winsize.c src\winsize_pick.c src\winsize_store.c ^
   /link user32.lib gdi32.lib dwmapi.lib /SUBSYSTEM:CONSOLE
if errorlevel 1 exit /b 1

echo [OK] obj/test/winsmoke_target.exe, obj/test/winsmoke.exe
echo Run from the repo root:  obj\test\winsmoke.exe
