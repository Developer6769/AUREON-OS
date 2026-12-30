@echo off
rem Starts AUREON OS in a window of its own, in the QEMU virtual machine: it
rem sees only the disk image made here, never this PC's disks or files.
rem Anything given to this script is passed on to QEMU.
setlocal
cd /d "%~dp0"
title AUREON OS
if not defined QEMU_DIR set "QEMU_DIR=%ProgramFiles%\qemu"

if not exist "%QEMU_DIR%\qemu-system-x86_64.exe" (
    echo AUREON OS runs in QEMU, a free virtual machine, which is not installed.
    echo.
    echo To install it, open PowerShell and type:
    echo     winget install --id SoftwareFreedomConservancy.QEMU
    echo or download it from https://qemu.weilnetz.de/w64/
    echo Then start this file again.
    echo.
    pause
    exit /b 1
)
if not exist aureon-os.iso (
    echo aureon-os.iso is missing. Extract the whole zip file into a folder,
    echo then start this file from that folder.
    echo.
    pause
    exit /b 1
)
if not exist aureon-disk.img (
    "%QEMU_DIR%\qemu-img.exe" create -q -f raw aureon-disk.img 64M || goto failed
)

echo Starting AUREON OS. Type  help  or  desktop  in its window.
echo Click its window to use the mouse in it; Ctrl+Alt+G gives the mouse back.
echo To keep files, type  format disk  in it once; they are in aureon-disk.img.
"%QEMU_DIR%\qemu-system-x86_64.exe" -name "AUREON OS" -machine q35 -m 256M ^
    -cpu qemu64,+smep,+smap,+umip,+rdrand ^
    -drive "if=pflash,format=raw,readonly=on,file=%QEMU_DIR%\share\edk2-x86_64-code.fd" ^
    -cdrom aureon-os.iso ^
    -drive if=none,format=raw,id=disk0,file=aureon-disk.img ^
    -device ide-hd,drive=disk0,bus=ide.0 %* || goto failed
exit /b 0

:failed
echo.
echo QEMU could not start AUREON OS; its message is above.
pause
exit /b 1
