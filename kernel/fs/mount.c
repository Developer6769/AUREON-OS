/*
 * kernel/fs/mount.c - What is mounted where. See mount.h.
 */
#include "kernel/fs/mount.h"

#include "lib/fs/path.h"
#include "lib/string.h"

static struct vfs_mount mounts[MOUNT_MAX];

bool mount_add(const struct vfs_mount *mount)
{
    if (mount_at(mount->path) != NULL) {
        return false;
    }
    for (size_t i = 0; i < MOUNT_MAX; i++) {
        if (mounts[i].path == NULL) {
            mounts[i] = *mount;
            return true;
        }
    }
    return false;
}

void mount_remove(const char *path)
{
    for (size_t i = 0; i < MOUNT_MAX; i++) {
        if (mounts[i].path != NULL && strcmp(mounts[i].path, path) == 0) {
            mounts[i] = (struct vfs_mount){.path = NULL};
        }
    }
}

const struct vfs_mount *mount_at(const char *path)
{
    const char *inside;
    const struct vfs_mount *mount = mount_find(path, &inside);
    return mount != NULL && strcmp(mount->path, path) == 0 ? mount : NULL;
}

const struct vfs_mount *mount_find(const char *path, const char **inside)
{
    const struct vfs_mount *found = NULL;
    size_t longest = 0;
    for (size_t i = 0; i < MOUNT_MAX; i++) {
        if (mounts[i].path == NULL || !path_within(path, mounts[i].path)) {
            continue;
        }
        const size_t length = strlen(mounts[i].path);
        if (length > longest) {
            found = &mounts[i];
            longest = length;
        }
    }
    /* "/" is the one mount whose path ends in the slash that comes next. */
    *inside = longest <= 1 ? path : path[longest] == '\0' ? "/" : path + longest;
    return found;
}

bool mount_covers(const char *path)
{
    for (size_t i = 0; i < MOUNT_MAX; i++) {
        if (mounts[i].path != NULL && path_within(mounts[i].path, path)) {
            return true;
        }
    }
    return false;
}
