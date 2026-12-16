/*
 * user/note.c - Keep notes: "note some text" adds a line to
 * /home/notes.txt; then (or with no text) the notes are shown.
 */
#include "aureon.h"

#define NOTES "/home/notes.txt"

static char line[1024];
static char notes[8192];

int main(int argc, char **argv)
{
    size_t n = 0;
    for (int i = 1; i < argc; i++) {
        for (const char *c = argv[i]; *c != '\0' && n + 2 < sizeof line; c++) {
            line[n++] = *c;
        }
        if (i + 1 < argc && n + 2 < sizeof line) {
            line[n++] = ' ';
        }
    }
    if (n > 0) {
        line[n++] = '\n';
        const long written = append_file(NOTES, line, n);
        if (written < 0) {
            print("note: cannot save: ");
            print(error_name(written));
            print("\n");
            return 1;
        }
    }
    const long size = read_file(NOTES, notes, sizeof notes);
    if (size == ERR_NOT_FOUND) {
        print("no notes yet: note some text\n");
        return 0;
    }
    if (size < 0) {
        print("note: cannot read the notes: ");
        print(error_name(size));
        print("\n");
        return 1;
    }
    write(notes, (size_t)size);
    return 0;
}
