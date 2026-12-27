/*
 * kernel/ui/edit.h - A full-screen text editor for files in the shell's
 * filesystem.
 *
 * The text fills the screen above a status bar that names the file and
 * shows the cursor's line and column. Arrows, Home, End, PageUp and
 * PageDown move; Backspace and Delete erase; Tab inserts spaces. Ctrl+S
 * saves, Ctrl+Q or Esc quits (twice, if there are unsaved changes). The
 * editing itself is lib/text/text_editor.c.
 */
#ifndef AUREON_KERNEL_EDIT_H
#define AUREON_KERNEL_EDIT_H

/*
 * Edit the file at canonical path `path` (see kernel/fs/vfs.h): its text if it
 * exists, otherwise an empty text, saved to a new file there. `read_key`
 * waits for the next key. The screen is cleared when the editor exits.
 */
void edit_file(const char *path, char (*read_key)(void));

#endif /* AUREON_KERNEL_EDIT_H */
