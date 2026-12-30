/*
 * tests/unit/test_mount.c - Host tests for kernel/fs/mount.c.
 */
#include "kernel/fs/mount.h"

#include "unit_test.h"

#include <string.h>

/* Whether `path` is found on the mount at `on`, as `inside`. */
static bool found(const char *path, const char *on, const char *inside)
{
    const char *got;
    const struct vfs_mount *mount = mount_find(path, &got);
    return mount != NULL && strcmp(mount->path, on) == 0 && strcmp(got, inside) == 0;
}

static bool add(const char *path)
{
    const struct vfs_mount mount = {.path = path};
    return mount_add(&mount);
}

int main(void)
{
    const char *inside;
    CHECK_EQ(mount_find("/", &inside) == NULL, true);
    CHECK_EQ(mount_covers("/"), false);

    /* The order they are added in does not matter: the innermost one counts. */
    CHECK_EQ(add("/disk/more"), true);
    CHECK_EQ(mount_find("/disk", &inside) == NULL, true);
    CHECK_EQ(add("/"), true);
    CHECK_EQ(add("/disk"), true);
    CHECK_EQ(add("/disk"), false); /* taken */

    CHECK_EQ(found("/", "/", "/"), true);
    CHECK_EQ(found("/a/b", "/", "/a/b"), true);
    CHECK_EQ(found("/disk", "/disk", "/"), true);
    CHECK_EQ(found("/disk/a/b", "/disk", "/a/b"), true);
    CHECK_EQ(found("/disks/a", "/", "/disks/a"), true);
    CHECK_EQ(found("/disk/more", "/disk/more", "/"), true);
    CHECK_EQ(found("/disk/more/a", "/disk/more", "/a"), true);
    CHECK_EQ(found("/disk/moreover", "/disk", "/moreover"), true);

    CHECK_EQ(mount_at("/disk") != NULL, true);
    CHECK_EQ(mount_at("/disk/a") == NULL, true);
    CHECK_EQ(mount_covers("/"), true);
    CHECK_EQ(mount_covers("/disk"), true);
    CHECK_EQ(mount_covers("/disk/a"), false);
    CHECK_EQ(mount_covers("/dis"), false);

    /* Taking one away moves no other: open files point to them. */
    const struct vfs_mount *disk = mount_at("/disk");
    mount_remove("/disk/more");
    CHECK_EQ(mount_at("/disk") == disk, true);
    CHECK_EQ(found("/disk/more/a", "/disk", "/more/a"), true);
    mount_remove("/disk");
    CHECK_EQ(found("/disk/a", "/", "/disk/a"), true);

    /* Full, then room again. */
    static const char *const paths[MOUNT_MAX] = {"/1", "/2", "/3", "/4", "/5", "/6", "/7", "/8"};
    for (size_t i = 0; i < MOUNT_MAX; i++) {
        CHECK_EQ(add(paths[i]), i < MOUNT_MAX - 1); /* "/" has one */
    }
    mount_remove("/1");
    CHECK_EQ(add("/8"), true);

    UNIT_TEST_MAIN_END("test_mount");
}
