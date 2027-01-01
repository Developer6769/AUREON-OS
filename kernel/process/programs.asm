; kernel/process/programs.asm - The user programs (user/*/*.c), built as ELF files and
; carried inside the kernel image, read-only. kernel/process/programs.c lists them;
; the shell installs them in /bin.

bits 64

section .rodata

%macro PROGRAM 1
global program_%1, program_%1_end
align 16
program_%1:
    incbin %strcat("user/", %str(%1), ".elf") ; under BUILD_DIR (-i)
program_%1_end:
%endmacro

PROGRAM hello
PROGRAM tree
PROGRAM worm
PROGRAM note
PROGRAM life
PROGRAM starfall
PROGRAM fault
PROGRAM spin
PROGRAM churn
PROGRAM spawn
PROGRAM sandbox
PROGRAM fuzz
PROGRAM httpd
PROGRAM udp
PROGRAM ping
PROGRAM nc
PROGRAM desk
PROGRAM paint
PROGRAM files
PROGRAM notepad
PROGRAM calculator
PROGRAM tasks
PROGRAM settings
PROGRAM calendar
PROGRAM sheets
PROGRAM writer
PROGRAM slides
PROGRAM chmod
PROGRAM whoami
PROGRAM copy
PROGRAM env
PROGRAM memtest
PROGRAM filetest
PROGRAM fputest
PROGRAM waitbench
PROGRAM fetch
PROGRAM top
PROGRAM ps
PROGRAM wc
PROGRAM grep
PROGRAM mkdir
PROGRAM rm
PROGRAM mv
PROGRAM cp
PROGRAM ls
PROGRAM cat
PROGRAM echo
PROGRAM init
PROGRAM sh

section .note.GNU-stack noalloc noexec nowrite progbits
