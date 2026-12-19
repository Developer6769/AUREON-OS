/*
 * user/init.c - The first program: starts /bin/sh, and again if it ends
 * by a fault or a kill; ends itself when the shell exits normally (exit),
 * which hands the machine back to the kernel shell.
 */
#include "aureon.h"

int main(void)
{
    static char *const argv[] = {"sh", NULL};
    static char *const envp[] = {"PATH=/bin:/sbin", "HOME=/home", NULL};
    print("init: starting /bin/sh\n");
    for (int starts = 1;; starts++) {
        const long id = spawn_env("/bin/sh", argv, envp);
        if (id < 0) {
            print_error("init", "/bin/sh", id);
            return 1;
        }
        const long status = wait_program(id);
        if (status >= 0 && status < 128) {
            print("init: sh exited with status ");
            print_number((unsigned long)status);
            print("\n");
            return (int)status;
        }
        print("init: sh ended abnormally (status ");
        print_number((unsigned long)status);
        print("); starting it again\n");
        if (starts == 5) {
            print("init: giving up after 5 starts\n");
            return 1;
        }
    }
}
