/*
 * user/apps/files.c - The files: folders to go through, and what is in them to
 * open, make and delete.
 *
 *   files [folder]
 */
#include "app.h"
#include "lib/fs/path.h"
#include "lib/text/key_codes.h"

#define ENTRIES_MAX 1024
#define BACK_MAX    32
#define SIDE_W      150

static struct entry {
    char name[NAME_SIZE]; /* without the '/' of a folder */
    int folder;
    unsigned long size;
} entries[ENTRIES_MAX];
static short order[ENTRIES_MAX]; /* folders first, each by name */
static int entry_count, chosen = -1;
static char folder[PATH_MAX_LENGTH + 1] = "/";
static char back[BACK_MAX][PATH_MAX_LENGTH + 1];
static int back_count;
static struct app_scroll scroll;
static struct app_field address;
static int typing; /* in the address */
static char message[80];
static char title[96] = "Files - ";

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

static int comes_before(const struct entry *a, const struct entry *b)
{
    if (a->folder != b->folder) {
        return a->folder;
    }
    const char *x = a->name, *y = b->name;
    while (*x != '\0' && lower(*x) == lower(*y)) {
        x++;
        y++;
    }
    return (unsigned char)lower(*x) < (unsigned char)lower(*y);
}

static int path_of(int i, char out[PATH_MAX_LENGTH + 1])
{
    return i >= 0 && i < entry_count &&
           path_resolve(folder, entries[order[i]].name, out, PATH_MAX_LENGTH + 1);
}

/* Read the folder; the entry called `name` is chosen, if it is there. */
static void read_folder(const char *name)
{
    entry_count = 0;
    chosen = -1;
    const long dir = open(folder, OPEN_DIRECTORY);
    if (dir < 0) {
        copy_string(message, error_name(dir), sizeof message);
        return;
    }
    while (entry_count < ENTRIES_MAX &&
           readdir(dir, entries[entry_count].name, sizeof entries[0].name) > 0) {
        struct entry *e = &entries[entry_count];
        const size_t length = strlen(e->name);
        e->folder = length > 0 && e->name[length - 1] == '/';
        if (e->folder) {
            e->name[length - 1] = '\0';
        }
        int at = entry_count;
        for (; at > 0 && comes_before(e, &entries[order[at - 1]]); at--) {
            order[at] = order[at - 1];
        }
        order[at] = (short)entry_count++;
    }
    close(dir);
    if (entry_count == ENTRIES_MAX) {
        copy_string(message, "There are more: these are 1024.", sizeof message);
    }
    for (int i = 0; i < entry_count; i++) {
        struct entry *e = &entries[order[i]];
        char path[PATH_MAX_LENGTH + 1];
        struct file_stat info;
        e->size = !e->folder && path_of(i, path) && stat(path, &info) == 0 ? info.size : 0;
        if (name != NULL && strcmp(e->name, name) == 0) {
            chosen = i;
        }
    }
}

static void show_folder(struct app *a, const char *path, const char *name)
{
    copy_string(folder, path, sizeof folder);
    message[0] = '\0';
    scroll.first = 0;
    typing = 0;
    read_folder(name);
    app_field_set(&address, folder);
    app_add(title + 8, title + sizeof title, folder);
    if (a != NULL) {
        window_ask(a->window, "title ", title);
    }
}

static void go(struct app *a, const char *path)
{
    if (strcmp(path, folder) == 0) {
        return;
    }
    if (back_count == BACK_MAX) {
        for (int i = 0; i + 1 < BACK_MAX; i++) {
            copy_string(back[i], back[i + 1], sizeof back[i]);
        }
        back_count--;
    }
    copy_string(back[back_count++], folder, sizeof back[0]);
    show_folder(a, path, NULL);
}

static void go_back(struct app *a)
{
    if (back_count > 0) {
        show_folder(a, back[--back_count], NULL);
    }
}

static void go_up(struct app *a)
{
    char up[PATH_MAX_LENGTH + 1], from[NAME_SIZE] = "";
    for (const char *c = folder; *c != '\0'; c++) {
        if (*c == '/' && c[1] != '\0') {
            copy_string(from, c + 1, sizeof from);
        }
    }
    if (path_resolve(folder, "..", up, sizeof up) && strcmp(up, folder) != 0) {
        go(a, up);
        read_folder(from); /* the folder it came from is chosen */
    }
}

static void open_chosen(struct app *a)
{
    char path[PATH_MAX_LENGTH + 1];
    if (!path_of(chosen, path)) {
        return;
    }
    if (entries[order[chosen]].folder) {
        go(a, path);
    } else {
        window_ask(a->window, "open ", path);
    }
}

static void delete_chosen(struct app *a)
{
    static const char *const answers[] = {"Delete", "Cancel"};
    char path[PATH_MAX_LENGTH + 1], text[96] = "It cannot be brought back: ";
    if (!path_of(chosen, path)) {
        return;
    }
    app_add(text + strlen(text), text + sizeof text, entries[order[chosen]].name);
    if (app_question(a, "Delete this?", text, NULL, answers, 2) == 0) {
        const long error = remove(path);
        const int at = chosen;
        read_folder(NULL);
        chosen = at < entry_count ? at : entry_count - 1;
        copy_string(message, error == 0 ? "Deleted." : error_name(error), sizeof message);
    }
}

static void make_new(struct app *a, int is_folder)
{
    static const char *const answers[] = {"Create", "Cancel"};
    static struct app_field name;
    char path[PATH_MAX_LENGTH + 1];
    app_field_set(&name, is_folder ? "New folder" : "New file.txt");
    if (app_question(a, is_folder ? "New folder" : "New file", "Its name:", &name, answers, 2) !=
        0) {
        return;
    }
    struct file_stat info;
    if (name.text[0] == '\0' || strchr(name.text, '/') != NULL ||
        !path_resolve(folder, name.text, path, sizeof path)) {
        copy_string(message, "That is no name for a file.", sizeof message);
        return;
    }
    if (stat(path, &info) == 0) { /* never over what is there */
        copy_string(message, "There is something of that name.", sizeof message);
        return;
    }
    const long error = is_folder ? mkdir(path) : write_file(path, "", 0);
    read_folder(name.text);
    copy_string(message, error >= 0 ? "" : error_name(error), sizeof message);
}

static void size_text(unsigned long size, char out[32])
{
    static const char *const units[] = {" B", " KB", " MB"};
    int unit = 0;
    while (size >= 10000 && unit < 2) {
        size = (size + 1023) / 1024;
        unit++;
    }
    app_add(app_number(out, size), out + 32, units[unit]);
}

static void show_sides(struct app *a)
{
    static const struct {
        const char *name, *path; /* NULL: home */
    } sides[] = {{"Home", NULL},
                 {"This system", "/"},
                 {"Disk", "/disk"},
                 {"Programs", "/bin"},
                 {"Temporary", "/tmp"}};
    canvas_fill(&a->canvas, 0, 48, SIDE_W, a->height - 48, a->colors->panel);
    for (size_t i = 0; i < sizeof sides / sizeof sides[0]; i++) {
        char home[PATH_MAX_LENGTH + 1];
        const char *path = sides[i].path != NULL ? sides[i].path : home_path("", home, sizeof home);
        const struct rectangle r = {8, 58 + 34 * (int)i, SIDE_W - 16, 32};
        const int over = app_over(a, r), here = strcmp(path, folder) == 0;
        if (here || over) {
            canvas_round(&a->canvas, r, 5, here ? a->colors->chosen : a->colors->hover, 255);
        }
        icon_draw(&a->canvas, ICON_FILES, r.x + 8, r.y + 7, 18, ' ', 0);
        app_text(a, app_plain, r.x + 34, r.y + 7, r.w - 40, sides[i].name, a->colors->text);
        if (over && a->pressed) {
            go(a, path);
        }
    }
}

static void list_keys(struct app *a, int rows)
{
    const int by = a->key == KEY_CODE_DOWN        ? 1
                   : a->key == KEY_CODE_UP        ? -1
                   : a->key == KEY_CODE_PAGE_DOWN ? rows
                   : a->key == KEY_CODE_PAGE_UP   ? -rows
                   : a->key == KEY_CODE_END       ? ENTRIES_MAX
                   : a->key == KEY_CODE_HOME      ? -ENTRIES_MAX
                                                  : 0;
    if (by != 0 && entry_count > 0) {
        chosen = chosen < 0 ? 0 : chosen + by;
        chosen = chosen < 0 ? 0 : chosen >= entry_count ? entry_count - 1 : chosen;
        scroll.first = chosen < scroll.first           ? chosen
                       : chosen >= scroll.first + rows ? chosen - rows + 1
                                                       : scroll.first;
        message[0] = '\0';
    } else if (a->key == '\n' || a->key == '\r') {
        open_chosen(a);
    } else if (a->key == '\b') {
        go_up(a);
    } else if (a->key == KEY_CODE_DELETE) {
        delete_chosen(a);
    } else if (a->key > ' ' && a->key < 127) { /* the next one with that letter */
        for (int i = 1; i <= entry_count; i++) {
            const int at = (chosen + i) % entry_count;
            if (lower(entries[order[at]].name[0]) == lower((char)a->key)) {
                chosen = at;
                scroll.first = at < scroll.first || at >= scroll.first + rows ? at : scroll.first;
                break;
            }
        }
    }
}

static void show_list(struct app *a)
{
    const struct rectangle list = {SIDE_W, 80, a->width - SIDE_W, a->height - 80 - 30};
    const int row = 28, rows = list.h / row > 0 ? list.h / row : 1;
    const int kind = a->width - 210, size = a->width - 100;
    app_text(a, app_small, SIDE_W + 44, 58, 100, "Name", a->colors->dim);
    app_text(a, app_small, kind, 58, 90, "Type", a->colors->dim);
    app_text(a, app_small, size, 58, 80, "Size", a->colors->dim);
    if (!typing) {
        list_keys(a, rows);
    }
    app_scroll(a, &scroll, list, entry_count, rows);
    int open_it = 0;
    for (int i = scroll.first; i < entry_count && i < scroll.first + rows; i++) {
        const struct entry *e = &entries[order[i]];
        const struct rectangle r = {SIDE_W + 8, list.y + (i - scroll.first) * row, list.w - 28,
                                    row};
        const int over = app_over(a, r);
        if (over && a->pressed) {
            open_it = a->twice && i == chosen;
            chosen = i;
            message[0] = '\0';
        }
        if (i == chosen || over) {
            canvas_round(&a->canvas, r, 4, i == chosen ? a->colors->chosen : a->colors->hover, 255);
        }
        const int program = !e->folder && strcmp(folder, "/bin") == 0;
        icon_draw(&a->canvas,
                  e->folder ? ICON_FILES
                  : program ? ICON_PROGRAM
                            : ICON_TEXT,
                  r.x + 10, r.y + 5, 18, e->name[0], 0);
        app_text(a, app_plain, SIDE_W + 44, r.y + 5, kind - SIDE_W - 54, e->name, a->colors->text);
        app_text(a, app_plain, kind, r.y + 5, 100,
                 e->folder ? "Folder"
                 : program ? "Program"
                           : "File",
                 a->colors->dim);
        if (!e->folder) {
            char text[32];
            size_text(e->size, text);
            app_text(a, app_plain, size, r.y + 5, 80, text, a->colors->dim);
        }
    }
    if (entry_count == 0) {
        app_text(a, app_plain, SIDE_W + 44, 90, 200, "This folder is empty.", a->colors->dim);
    }
    if (open_it) {
        open_chosen(a);
    }
}

static void page(struct app *a)
{
    canvas_fill(&a->canvas, 0, 0, a->width, 48, a->colors->panel);
    show_sides(a);
    show_list(a);
    if (app_button(a, (struct rectangle){8, 8, 54, 32}, "Back", APP_FLAT)) {
        go_back(a);
    }
    if (app_button(a, (struct rectangle){64, 8, 42, 32}, "Up", APP_FLAT)) {
        go_up(a);
    }
    const struct rectangle field = {112, 8, a->width - 112 - 262, 32};
    if (a->pressed) {
        typing = app_over(a, field);
        if (!typing) {
            app_field_set(&address, folder);
        }
    }
    const int was_typing = typing;
    if (app_field(a, field, &address, typing)) {
        char path[PATH_MAX_LENGTH + 1];
        struct file_stat info;
        if (path_resolve(folder, address.text, path, sizeof path) && stat(path, &info) == 0 &&
            info.directory) {
            go(a, path);
        } else {
            copy_string(message, "There is no such folder.", sizeof message);
        }
        app_field_set(&address, folder);
        typing = 0;
    }
    if (was_typing && a->key == 27) {
        app_field_set(&address, folder);
        typing = 0;
    }
    if (app_button(a, (struct rectangle){a->width - 256, 8, 94, 32}, "New folder", APP_FLAT)) {
        make_new(a, 1);
    }
    if (app_button(a, (struct rectangle){a->width - 160, 8, 74, 32}, "New file", APP_FLAT)) {
        make_new(a, 0);
    }
    if (app_button(a, (struct rectangle){a->width - 84, 8, 74, 32}, "Delete", APP_FLAT)) {
        delete_chosen(a);
    }
    char count[40];
    app_add(app_number(count, (unsigned long)entry_count), count + sizeof count,
            entry_count == 1 ? " item" : " items");
    app_text(a, app_small, SIDE_W + 16, a->height - 22, a->width - SIDE_W - 30,
             message[0] != '\0' ? message : count, a->colors->dim);
}

int main(int argc, char **argv)
{
    static char start[PATH_MAX_LENGTH + 1], here[PATH_MAX_LENGTH + 1] = "/";
    (void)getcwd(here, sizeof here);
    if (!path_resolve(here, argc > 1 ? argv[1] : ".", start, sizeof start)) {
        copy_string(start, "/", sizeof start);
    }
    show_folder(NULL, start, NULL);
    return app_run(title, page);
}
