# VFS design: from paths to inodes

Written from the code at `ba9943c`. It describes the VFS as it is, then
the steps towards inodes, open-file descriptions, mounts and permissions.
Each step is a commit of its own, keeps every filesystem and program
working, and comes with tests.

## 1. The VFS today

`kernel/fs/vfs.c` (about 800 lines) dispatches **by path prefix**:

| Prefix | Filesystem | Code | Writes |
|---|---|---|---|
| `/` | RAM filesystem | `lib/fs/ramfs.c` | yes |
| `/disk` | FAT12/16/32, or ext2 | `lib/fs/fat.c`, `lib/fs/ext2.c` | yes |
| `/proc` | generated text files | `kernel/fs/procfs.c` | no |
| `/dev` | `null`, `zero`, `random`, `console` | `kernel/fs/devfs.c` | some |

- Every operation takes a path and is done whole under one mutex,
  `tree_mutex`: `vfs_stat`, `vfs_list`, `vfs_read` (at an offset),
  `vfs_write`/`vfs_write_at`, `vfs_mkdir`, `vfs_remove`. A read re-walks
  the path every time.
- There are no inodes, no mount table (the four prefixes are fixed in
  code), no operation tables (an `if` per prefix in every function), and
  no reference counts: a file removed while open is simply not found at
  its next read.
- A program's open file (`struct process_file`, `kernel/process/process.h`) holds
  a mode, an offset and the **path**, or a pipe end or a TCP socket. The
  process has 8 such slots plus its standard input and output.
- `dup` and handing standard input and output to a child **copy** the
  slot. So the copy has its own offset: reading through one descriptor
  does not move the other, and a child writing to an inherited file starts
  where the parent's offset stood when it was spawned, overwriting what the
  parent writes after. POSIX shares one offset among descriptors made by
  `dup` and inheritance (an open-file description).
- Owners and permission bits are checked by path in every call
  (`permit()` in `kernel/fs/vfs.c`), not on inodes. Before that, every program could read, write and remove
  everything (see [SECURITY.md](../SECURITY.md)).

## 2. Target

```
descriptor table (per process)  ->  open-file description  ->  inode  ->  filesystem
fd 0..7, stdin, stdout              offset, mode, refcount     refcount    ops table
                                     (shared by dup, children)  (shared by opens)
mount table: "/" ramfs, "/disk" fat|ext2, "/proc" procfs, "/dev" devfs
```

- **Open-file description:** mode, offset, a reference count, a lock for
  the offset, and what it is open on (now a path; later an inode).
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
2. **Operation tables, behind the same `vfs_*` calls.** Each filesystem
   gets an ops table; `vfs.c`'s per-prefix `if`s become one dispatch. No
   change seen from outside; all filesystem tests stay as they are.
3. **Mount table.** The four prefixes become entries; `mount`/`umount`
   of `/disk` go through it.
4. **Inodes.** Lookups return referenced inodes; descriptions hold an
   inode instead of a path. Rename and remove of an open file keep it
   readable until closed (for RAMFS first, which can keep a removed
   file's data; FAT and ext2 by their own numbering).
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
