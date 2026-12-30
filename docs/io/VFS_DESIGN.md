# VFS design: from paths to inodes

First written from the code at `ba9943c`, kept up to date since. It describes the VFS as it is, then
the steps towards inodes, open-file descriptions, mounts and permissions.
Each step is a commit of its own, keeps every filesystem and program
working, and comes with tests.

## 1. The VFS today

`kernel/fs/vfs.c` finds the file system a path is on in the **mount table**
(`kernel/fs/mount.c`: the innermost mount wins), checks the permissions, and
calls that file system's **operation table** (`struct vfs_ops`,
`kernel/fs/mount.h`):

| Mounted at | Filesystem | Operations | Code | Writes |
|---|---|---|---|---|
| `/` | RAM filesystem | `kernel/fs/vfs_ram.c` | `lib/fs/ramfs.c` | yes |
| `/disk` | FAT12/16/32, or ext2 | `kernel/fs/vfs_disk.c` | `lib/fs/fat.c`, `lib/fs/ext2.c` | yes |
| `/proc` | generated text files | `kernel/fs/vfs_made.c` | `kernel/fs/procfs.c` | no |
| `/dev` | `null`, `zero`, `random`, `console` | `kernel/fs/vfs_made.c` | `kernel/fs/devfs.c` | some |

To add a file system: fill in a `struct vfs_ops` (an operation that is NULL is
refused as read-only) and `mount_add()` it. What a user may take up is the file
system's to check; the permissions are not.

- The table has room for 8 mounts, and only the kernel fills it: `/`, `/proc`
  and `/dev` at boot, `/disk` by `mount`, `umount` and `format`. One disk, the
  first, can be mounted.
- Every operation is done whole under one mutex, `tree_mutex`, on a path
  (`vfs_stat`, `vfs_list`, `vfs_read`, `vfs_write`, `vfs_mkdir`,
  `vfs_remove`) or on an open file (`vfs_open`, `vfs_file_read`,
  `vfs_file_append`, `vfs_file_write_at`, `vfs_file_list`, `vfs_close`).
  Only the contents of `/proc` and `/dev` files are made and written with it
  free, since they may use the VFS or wait.
- There are no inodes shared by all filesystems: operations take a path.
- An open file (`struct vfs_file`, `kernel/fs/vfs.h`) stays the file that was
  opened. In memory it holds the RAMFS node, which outlives its name until
  the last close. On the disk it holds the path, and every open file on it
  is marked gone when that name is removed, or when the volume is
  unmounted or formatted: it is then "not found", and never the next file
  of the same name.
- A program's descriptor (`struct process_file`, `kernel/process/process.h`) holds
  a mode, an offset and the open file, or a pipe end or a TCP socket. The
  process has 8 such slots plus its standard input and output.
- Descriptors made by `dup` and by inheritance share one open-file
  description, and so one offset, as in POSIX.
- Owners and permission bits are checked by path (`permit()` in
  `kernel/fs/vfs.c`), for an open file once, when it is opened. Before that, every program could read, write and remove
  everything (see [SECURITY.md](../SECURITY.md)).

## 2. Target

```
descriptor table (per process)  ->  open-file description  ->  inode  ->  filesystem
fd 0..7, stdin, stdout              offset, mode, refcount     refcount    ops table
                                     (shared by dup, children)  (shared by opens)
mount table: "/" ramfs, "/disk" fat|ext2, "/proc" procfs, "/dev" devfs
```

- **Open-file description:** mode, offset, a reference count, a lock for
  the offset, and what it is open on (now a `struct vfs_file`; later an
  inode).
- **Descriptor table:** per process, pointers to descriptions.
- **Inode:** a reference-counted in-memory object for a file or
  directory: its filesystem, its number there, type, size, owner, mode.
  Opened files hold their inode, so rename and remove no longer lose them.
- **Filesystem operation table:** `lookup`, `read`, `write`, `readdir`,
  `create`, `mkdir`, `unlink`, `rename`, `stat`, per filesystem type.
- **Mount table:** a list of (path, filesystem instance), replacing the
  fixed prefixes.
- **Permissions:** owner, group and mode bits on inodes, checked against
  process credentials (which do not exist yet: [SECURITY.md](../SECURITY.md)).

## 3. Steps

1. **Open-file descriptions and dup semantics. Done** (`filetest` in
   `make test`; making `dup` copy instead of share fails it). Descriptions are
   allocated, reference-counted and shared by `dup` and by inheritance
   (a child's standard input and output). A pipe end or socket is released
   when its last description reference goes. A description's offset is
   changed under its own mutex, so two processes on two CPUs writing
   through one description do not overwrite each other. Programs see no
   change except the shared offset. Tests: offset shared by `dup` and by a
   child; closing one descriptor leaves the other working; a child
   writing to an inherited file appends after the parent's writes.
2. **Operation tables, behind the same `vfs_*` calls. Done.** Each filesystem
   gets an ops table; `vfs.c`'s per-prefix `if`s become one dispatch. No
   change seen from outside; all filesystem tests stay as they are.
3. **Mount table. Done** (`test_mount`). The four prefixes become entries; `mount`/`umount`
   of `/disk` go through it.
4. **Inodes.** Lookups return referenced inodes; descriptions hold an
   inode instead of a path. Rename and remove of an open file keep it
   readable until closed (for RAMFS first, which can keep a removed
   file's data; FAT and ext2 by their own numbering). **Done for RAMFS**
   (`filetest`, `test_ramfs`): opening is one step under the lock (check, create
   or empty, open), and a removed file stays readable and writable until
   closed. Left: the same on FAT and ext2, which must keep a removed file's
   clusters or blocks until the last close, also across a crash.
5. **Directory handles** become descriptions on directory inodes, with a
   position the filesystem understands (not "the n-th entry").
6. **Permissions groundwork (done, by path: `kernel/fs/vfs.h`):** owner, group and mode in `vfs_stat`, set to
   one default owner; checks added once processes have credentials.

Each step: build, unit tests (RAMFS, FAT, ext2 are host-tested), the
boot tests, and a regression test for the behaviour it changes.

## 4. Risks

| Risk | Answer |
|---|---|
| A description freed while another process still uses it | Atomic reference count; the last `close` (or exit) frees it |
| Pipe ends kept open by a forgotten reference, so readers never see the end | One pipe reference per description, released with it; the pipe tests in `make test` cover end of file and broken pipe |
| Concurrent offset updates from two CPUs | The description's mutex around read, write, seek and readdir |
| Sockets: one descriptor only today | Kept: `dup` and inheritance stay refused for them |
