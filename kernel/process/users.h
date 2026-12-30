/*
 * kernel/process/users.h - User accounts: passwords, homes and logging in.
 *
 * With no accounts the machine is root's and asks for nothing. Once root
 * has a password it asks for one at boot and after logout. The table
 * (lib/crypto/accounts.h) is kept on the FAT disk, in a file only root can read;
 * without such a disk it lasts until the machine stops.
 *
 * What a user may do is decided elsewhere: files in kernel/fs/vfs.c, threads
 * in sched_kill(), and the shell's own commands in kernel/ui/shell.c. All of
 * them go by sched_current_uid().
 *
 * users_find(), users_name() and the two about a password are for any thread; the rest for the
 * shell's.
 */
#ifndef AUREON_KERNEL_USERS_H
#define AUREON_KERNEL_USERS_H

#include "lib/crypto/accounts.h"

#include <stdbool.h>
#include <stdint.h>

#define USERS_PASSWORD_MAX 63

/* Waits for a key. */
typedef char (*users_key_fn)(void);

/* Read the accounts from the disk, if it holds any. */
void users_load(void);

/* Write them to the disk again: it was formatted. */
void users_keep(void);

/* Whether the machine asks who is there: root has a password. */
bool users_exist(void);

/* The id of a user. */
bool users_find(const char *name, uint32_t *uid);

/* The name of id `uid`: "root" for 0, "?" for an unknown one. */
void users_name(uint32_t uid, char name[ACCOUNT_NAME_MAX + 1]);

/* Whether the calling thread's user has a password; whether this is it, a
 * second later if it is not. */
bool users_have_password(void);
bool users_check_password(const char *password);

/* The calling thread's user's home directory, and a directory of that
 * user's own in memory, for the shell's pipes. */
#define USERS_HOME_SIZE 32 /* "/disk/home/" and a name */
void users_home(char out[USERS_HOME_SIZE]);
void users_run_directory(char out[USERS_HOME_SIZE]);

/*
 * Become user `name` (NULL: ask who), asking for the password until it is
 * right, unless root asks. The caller's thread then runs as that user; the
 * previous one's other threads were ended first, unless it was root.
 */
void users_login(const char *name, users_key_fn read_key);

/* The shell's commands, which report what they did. */
void users_command_passwd(const char *name, users_key_fn read_key); /* NULL: one's own */
void users_command_add(const char *name, users_key_fn read_key);
void users_command_remove(const char *name);
void users_command_list(void);

#endif /* AUREON_KERNEL_USERS_H */
