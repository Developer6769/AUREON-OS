/*
 * kernel/process/users.c - User accounts. See users.h.
 */
#include "kernel/process/users.h"

#include "arch/x86_64/spinlock.h"
#include "drivers/timer/pit.h"
#include "kernel/fs/vfs.h"
#include "kernel/random.h"
#include "kernel/sched/sched.h"
#include "kernel/ui/console.h"
#include "lib/crypto/sha256.h"
#include "lib/string.h"
#include "mm/kheap.h"

#include <stddef.h>

#define ACCOUNTS_DIRECTORY VFS_DISK_PATH "/etc"
#define ACCOUNTS_PATH      ACCOUNTS_DIRECTORY "/accounts"
#define HASH_ITERATIONS    50000u /* kept with each password, so it can grow */

static struct accounts accounts; /* changed by the shell's thread only */
static struct spinlock accounts_lock = SPINLOCK_INIT("users: lock taken twice on one CPU");
static bool damaged; /* the disk's table cannot be read: nobody gets in */

/* ---- The table ------------------------------------------------------------- */

void users_load(void)
{
    void *text;
    size_t size;
    if (vfs_disk_type()[0] == '\0') {
        return;
    }
    /* From a read-only disk too: without them the machine is open to anyone. */
    const enum vfs_error error = vfs_read_all(ACCOUNTS_PATH, &text, &size);
    if (error == VFS_NOT_FOUND) {
        return;
    }
    damaged = error != VFS_OK || !accounts_parse(&accounts, text, size);
    kfree(text);
    if (damaged) {
        memset(&accounts, 0, sizeof accounts);
        console_write("[users] " ACCOUNTS_PATH " is damaged, so nobody can log in; start without "
                      "this disk to repair it\n");
    }
}

/* Write the table to the disk, as root whoever asks. False (after a message)
 * if it is not kept. */
static bool save(const char *command)
{
    if (!vfs_disk_keeps_files()) {
        console_write(command);
        console_write(": kept until the machine stops: no disk to write at " VFS_DISK_PATH "\n");
        return false;
    }
    char *text = kmalloc(ACCOUNTS_TEXT_MAX);
    if (text == NULL) {
        console_write(command);
        console_write(": not kept on the disk: out of memory\n");
        return false;
    }
    const uint32_t uid = sched_current_uid();
    sched_set_current_uid(0);
    enum vfs_error error = vfs_mkdir(ACCOUNTS_DIRECTORY);
    if (error == VFS_OK || error == VFS_EXISTS) {
        /* For root alone before there is anything in it. FAT has no bits: there
         * the path says so. */
        struct vfs_stat stat;
        error = vfs_stat(ACCOUNTS_PATH, &stat);
        if (error == VFS_NOT_FOUND) {
            error = vfs_write(ACCOUNTS_PATH, "", 0, false);
        }
        if (error == VFS_OK) {
            error = vfs_chmod(ACCOUNTS_PATH, 0600);
        }
        if (error == VFS_OK || error == VFS_NO_OWNERS) {
            error = vfs_write(ACCOUNTS_PATH, text, accounts_format(&accounts, text), false);
        }
    }
    sched_set_current_uid(uid);
    kfree(text);
    if (error != VFS_OK) {
        console_write(command);
        console_write(": not kept on the disk: ");
        console_write(vfs_error_name(error));
        console_putc('\n');
    }
    return error == VFS_OK;
}

void users_keep(void)
{
    if (users_exist()) {
        (void)save("users");
    }
}

bool users_exist(void)
{
    return accounts.count != 0 || damaged;
}

bool users_find(const char *name, uint32_t *uid)
{
    const bool enabled = spin_lock_irqsave(&accounts_lock);
    const struct account *account = accounts_find(&accounts, name);
    if (account != NULL) {
        *uid = account->uid;
    }
    spin_unlock_irqrestore(&accounts_lock, enabled);
    return account != NULL;
}

void users_name(uint32_t uid, char name[ACCOUNT_NAME_MAX + 1])
{
    memset(name, 0, ACCOUNT_NAME_MAX + 1);
    memcpy(name, uid == 0 ? "root" : "?", uid == 0 ? 4 : 1);
    const bool enabled = spin_lock_irqsave(&accounts_lock);
    for (size_t i = 0; i < accounts.count; i++) {
        if (accounts.list[i].uid == uid) {
            memcpy(name, accounts.list[i].name, ACCOUNT_NAME_MAX + 1);
        }
    }
    spin_unlock_irqrestore(&accounts_lock, enabled);
}

/* ---- Directories ----------------------------------------------------------- */

static void directory_of(const char *parent, char out[USERS_HOME_SIZE])
{
    char name[ACCOUNT_NAME_MAX + 1];
    const uint32_t uid = sched_current_uid();
    users_name(uid, name);
    size_t n = strlen(parent);
    memcpy(out, parent, n + 1);
    if (uid != 0) { /* root's is the parent itself */
        out[n++] = '/';
        memcpy(out + n, name, strlen(name) + 1);
    }
}

void users_home(char out[USERS_HOME_SIZE])
{
    const bool on_disk = vfs_disk_keeps_files() && sched_current_uid() != 0;
    directory_of(on_disk ? VFS_DISK_PATH "/home" : "/home", out);
}

void users_run_directory(char out[USERS_HOME_SIZE])
{
    directory_of("/run", out);
}

/* Make `path` for `uid` alone. Called as root. */
static void make_private(const char *path, uint32_t uid)
{
    const enum vfs_error error = vfs_mkdir(path);
    if (error == VFS_OK) {
        (void)vfs_chmod(path, 0700); /* on the disk the path says so */
        (void)vfs_chown(path, uid);
    } else if (error != VFS_EXISTS) {
        console_write("login: ");
        console_write(path);
        console_write(": ");
        console_write(vfs_error_name(error));
        console_putc('\n');
    }
}

static void become(uint32_t uid)
{
    const uint32_t previous = sched_current_uid();
    if (previous != 0) {
        /* A program left behind could read the next one's keys. */
        sched_set_current_uid(0);
        sched_end_user(previous);
    }
    if (uid == 0) {
        return;
    }
    char home[USERS_HOME_SIZE], run[USERS_HOME_SIZE];
    sched_set_current_uid(uid);
    users_home(home);
    users_run_directory(run);
    sched_set_current_uid(0);
    if (vfs_disk_keeps_files()) {
        (void)vfs_mkdir(VFS_DISK_PATH "/home");
    }
    make_private(home, uid);
    make_private(run, uid);
    sched_set_current_uid(uid);
}

/* ---- Passwords ------------------------------------------------------------- */

/* A line typed after `prompt`, shown only if `echo`. False for Ctrl+C. */
static bool read_line(const char *prompt, bool echo, char *out, size_t size, users_key_fn read_key)
{
    size_t n = 0;
    console_write(prompt);
    for (;;) {
        const char key = read_key();
        if (key == '\n' || key == '\r' || key == 3) {
            console_putc('\n');
            out[n] = '\0';
            return key != 3;
        }
        if ((key == '\b' || key == 0x7f) && n > 0) {
            n--;
            if (echo) {
                console_write("\b \b");
            }
        } else if (key >= ' ' && key <= '~' && n + 1 < size) {
            out[n++] = key;
            if (echo) {
                console_putc(key);
            }
        }
    }
}

static bool right_password(const char *name, const char *password)
{
    /* An unknown name takes as long as a known one. */
    struct account a = {.iterations = HASH_ITERATIONS};
    const bool enabled = spin_lock_irqsave(&accounts_lock);
    const struct account *account = accounts_find(&accounts, name);
    const bool known = account != NULL;
    if (known) {
        a = *account;
    }
    spin_unlock_irqrestore(&accounts_lock, enabled);
    uint8_t hash[SHA256_DIGEST_SIZE];
    sha256_pbkdf2(password, a.salt, sizeof a.salt, a.iterations, hash);
    uint8_t different = 0;
    for (size_t i = 0; i < sizeof hash; i++) {
        different |= hash[i] ^ a.hash[i];
    }
    return known && different == 0;
}

bool users_have_password(void)
{
    char name[ACCOUNT_NAME_MAX + 1];
    uint32_t uid;
    users_name(sched_current_uid(), name);
    return users_find(name, &uid);
}

bool users_check_password(const char *password)
{
    char name[ACCOUNT_NAME_MAX + 1];
    users_name(sched_current_uid(), name);
    const bool right = right_password(name, password);
    if (!right) {
        sched_sleep(1000000000u / pit_tick_length_ns()); /* a second a guess */
    }
    return right;
}

/* Ask for a new password twice, and hash it into *made. */
static bool new_password(const char *command, struct account *made, users_key_fn read_key)
{
    char first[USERS_PASSWORD_MAX + 1], second[USERS_PASSWORD_MAX + 1];
    const char *problem = NULL;
    if (!read_line("new password: ", false, first, sizeof first, read_key) || first[0] == '\0') {
        problem = ": nothing changed\n";
    } else if (!read_line("again: ", false, second, sizeof second, read_key) ||
               strcmp(first, second) != 0) {
        problem = ": not the same twice; nothing changed\n";
    } else {
        random_bytes(made->salt, sizeof made->salt);
        made->iterations = HASH_ITERATIONS;
        sha256_pbkdf2(first, made->salt, sizeof made->salt, made->iterations, made->hash);
    }
    memset(first, 0, sizeof first);
    memset(second, 0, sizeof second);
    if (problem != NULL) {
        console_write(command);
        console_write(problem);
    }
    return problem == NULL;
}

void users_login(const char *name, users_key_fn read_key)
{
    uint32_t uid;
    if (name != NULL && sched_current_uid() == 0 && users_find(name, &uid)) {
        become(uid);
        return;
    }
    become(0); /* the previous user's programs end before a password is typed */
    /* Nobody is in yet: the thread is root's, but runs only this. */
    for (;;) {
        char typed[ACCOUNT_NAME_MAX + 1], password[USERS_PASSWORD_MAX + 1];
        if (name == NULL) {
            if (!read_line("login: ", true, typed, sizeof typed, read_key) || typed[0] == '\0') {
                continue;
            }
        }
        const char *who = name != NULL ? name : typed;
        const bool typed_all = read_line("password: ", false, password, sizeof password, read_key);
        const bool right = typed_all && right_password(who, password);
        memset(password, 0, sizeof password);
        if (right && users_find(who, &uid)) {
            become(uid);
            return;
        }
        name = NULL;
        if (typed_all) {
            sched_sleep(1000000000u / pit_tick_length_ns()); /* a second a guess */
            console_write("login: wrong name or password\n");
        }
    }
}

/* ---- Commands -------------------------------------------------------------- */

static void say(const char *command, const char *text, const char *name)
{
    console_write(command);
    console_write(": ");
    console_write(text);
    console_write(name);
    console_putc('\n');
}

void users_command_passwd(const char *name, users_key_fn read_key)
{
    char own[ACCOUNT_NAME_MAX + 1];
    const uint32_t uid = sched_current_uid();
    users_name(uid, own);
    if (name == NULL) {
        name = own;
    }
    if (uid != 0 && strcmp(name, own) != 0) {
        say("passwd", "only root may change the password of ", name);
        return;
    }
    const bool first = accounts.count == 0;
    if (first ? strcmp(name, "root") != 0 : accounts_find(&accounts, name) == NULL) {
        say("passwd", "no user ", name);
        return;
    }
    if (uid != 0) {
        char password[USERS_PASSWORD_MAX + 1];
        const bool right =
            read_line("current password: ", false, password, sizeof password, read_key) &&
            right_password(name, password);
        memset(password, 0, sizeof password);
        if (!right) {
            say("passwd", "wrong password", "");
            return;
        }
    }
    struct account made;
    if (!new_password("passwd", &made, read_key)) {
        return;
    }
    const bool enabled = spin_lock_irqsave(&accounts_lock);
    struct account *account =
        first ? accounts_add(&accounts, name) : accounts_find(&accounts, name);
    account->iterations = made.iterations;
    memcpy(account->salt, made.salt, sizeof made.salt);
    memcpy(account->hash, made.hash, sizeof made.hash);
    spin_unlock_irqrestore(&accounts_lock, enabled);
    say("passwd", "new password for ", name);
    (void)save("passwd");
}

void users_command_add(const char *name, users_key_fn read_key)
{
    if (accounts.count == 0) {
        say("adduser", "give root a password first: passwd", "");
        return;
    }
    if (!account_valid_name(name)) {
        say("adduser", "a name is 1 to 15 of a-z, 0-9, - and _, starting with a letter", "");
        return;
    }
    if (accounts_find(&accounts, name) != NULL || accounts.count == ACCOUNTS_MAX) {
        say("adduser", accounts.count == ACCOUNTS_MAX ? "no room for " : "there is already a ",
            name);
        return;
    }
    struct account made;
    if (!new_password("adduser", &made, read_key)) {
        return;
    }
    const bool enabled = spin_lock_irqsave(&accounts_lock);
    struct account *account = accounts_add(&accounts, name);
    if (account != NULL) {
        account->iterations = made.iterations;
        memcpy(account->salt, made.salt, sizeof made.salt);
        memcpy(account->hash, made.hash, sizeof made.hash);
    }
    spin_unlock_irqrestore(&accounts_lock, enabled);
    say("adduser", account != NULL ? "added " : "no user id left for ", name);
    if (account != NULL) {
        (void)save("adduser");
    }
}

void users_command_remove(const char *name)
{
    struct account *account = accounts_find(&accounts, name);
    if (account == NULL || account->uid == 0) {
        say("deluser", account == NULL ? "no user " : "cannot remove ", name);
        return;
    }
    const bool enabled = spin_lock_irqsave(&accounts_lock);
    accounts_remove(&accounts, account);
    spin_unlock_irqrestore(&accounts_lock, enabled);
    say("deluser", "removed; the files are root's now on FAT, nobody's elsewhere: ", name);
    (void)save("deluser");
}

void users_command_list(void)
{
    for (size_t i = 0; i < accounts.count; i++) {
        console_write(accounts.list[i].name);
        console_putc('\n');
    }
    if (accounts.count == 0) {
        console_write("root (no password: the machine is open to anyone)\n");
    }
}
