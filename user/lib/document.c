/*
 * user/lib/document.c - See document.h.
 */
#include "document.h"

void *document_take(size_t size)
{
    const long at = mmap(size + 16);
    if (at < 0) {
        return NULL;
    }
    *(size_t *)at = size + 16;
    return (char *)at + 16;
}

void document_give(void *p)
{
    if (p != NULL) {
        char *at = (char *)p - 16;
        munmap(at, *(size_t *)at);
    }
}

static const char *file_name(const struct document *d)
{
    const char *name = d->path;
    for (const char *c = d->path; *c != '\0'; c++) {
        name = *c == '/' ? c + 1 : name;
    }
    return d->path[0] == '\0' ? "Untitled" : name;
}

/* "* name - Notepad", when it changed. */
static void show_title(struct app *a, const struct document *d)
{
    static char shown[128];
    char title[128];
    const char *end = title + sizeof title;
    char *at = app_add(title, end, *d->modified ? "* " : "");
    at = app_add(at, end, file_name(d));
    at = app_add(at, end, " - ");
    app_add(at, end, d->program);
    if (strcmp(title, shown) != 0) {
        copy_string(shown, title, sizeof shown);
        window_ask(a->window, "title ", title);
    }
}

static void empty(struct document *d)
{
    (void)d->load("", 0);
    d->path[0] = d->message[0] = '\0';
}

static void load(struct document *d, const char *from)
{
    struct file_stat info;
    long error = stat(from, &info);
    if (error == 0 && info.directory) {
        error = ERR_IS_DIR;
    }
    if (error == 0 && info.size > DOCUMENT_MAX) {
        copy_string(d->message, "It is larger than 1 MB: not opened.", sizeof d->message);
        return;
    }
    char *data = error == 0 ? document_take(info.size + 1) : NULL;
    if (error == 0) {
        error = data == NULL ? ERR_NO_MEMORY : read_file(from, data, info.size);
    }
    const char *problem = error < 0 ? error_name(error) : NULL;
    for (long i = 0; i < error; i++) {
        problem = data[i] == '\0' ? "This is no text: not opened." : problem;
    }
    if (problem == NULL) {
        problem = d->load(data, (size_t)error);
        if (problem != NULL) {
            empty(d); /* never half of it, which could be saved over the file */
        } else {
            copy_string(d->path, from, sizeof d->path);
        }
    }
    document_give(data);
    copy_string(d->message, problem == NULL ? "" : problem, sizeof d->message);
}

static int ask_path(struct app *a, const struct document *d, const char *title, const char *button,
                    char out[PATH_MAX_LENGTH + 1])
{
    static struct app_field field;
    const char *const answers[] = {button, "Cancel"};
    char home[PATH_MAX_LENGTH + 1], fresh[24] = "/text";
    app_add(fresh + strlen(fresh), fresh + sizeof fresh, d->ending);
    app_field_set(&field, d->path[0] != '\0' ? d->path : home_path(fresh, home, sizeof home));
    return app_question(a, title, "The file:", &field, answers, 2) == 0 &&
           path_resolve(home_path("", home, sizeof home), field.text, out, PATH_MAX_LENGTH + 1);
}

/* "/a/b" becomes "/a/b.csv", so that Files opens it with the same application. */
static void add_ending(const struct document *d, char path[PATH_MAX_LENGTH + 1])
{
    const char *dot = NULL;
    for (const char *c = path; *c != '\0'; c++) {
        dot = *c == '/' ? NULL : *c == '.' ? c : dot;
    }
    if (d->adds_ending && dot == NULL && strlen(path) + strlen(d->ending) <= PATH_MAX_LENGTH) {
        app_add(path + strlen(path), path + PATH_MAX_LENGTH + 1, d->ending);
    }
}

/* 1 if it is saved now. */
static int save(struct app *a, struct document *d, int elsewhere)
{
    char to[PATH_MAX_LENGTH + 1];
    size_t size;
    copy_string(to, d->path, sizeof to);
    if (elsewhere || d->path[0] == '\0') {
        static const char *const answers[] = {"Replace", "Cancel"};
        struct file_stat info;
        if (!ask_path(a, d, "Save as", "Save", to)) {
            return 0;
        }
        add_ending(d, to);
        if (strcmp(to, d->path) != 0 && stat(to, &info) == 0 &&
            app_question(a, "Replace the file?", "There is one of that name already.", NULL,
                         answers, 2) != 0) {
            return 0;
        }
    }
    const char *data = d->bytes(&size);
    const long error = data == NULL          ? ERR_NO_MEMORY
                       : size > DOCUMENT_MAX ? ERR_ARGUMENTS /* it would not open again */
                                             : write_file(to, data, size);
    if (error < 0) {
        copy_string(d->message, "Not saved: ", sizeof d->message);
        app_add(d->message + strlen(d->message), d->message + sizeof d->message,
                error == ERR_ARGUMENTS ? "more than 1 MB" : error_name(error));
        return 0;
    }
    copy_string(d->path, to, sizeof d->path);
    *d->modified = false;
    copy_string(d->message, "Saved.", sizeof d->message);
    return 1;
}

/* Whether the text may go: it is saved, or the user says so. */
static int may_go(struct app *a, struct document *d)
{
    static const char *const answers[] = {"Save", "Don't save", "Cancel"};
    if (!*d->modified) {
        return 1;
    }
    const int answer = app_question(a, "Save the changes?", file_name(d), NULL, answers, 3);
    return answer == 0 ? save(a, d, 0) : answer == 1;
}

void document_start(struct document *d, int argc, char **argv)
{
    static char here[PATH_MAX_LENGTH + 1] = "/", from[PATH_MAX_LENGTH + 1];
    empty(d);
    if (argc > 1) {
        (void)getcwd(here, sizeof here);
        if (path_resolve(here, argv[1], from, sizeof from)) {
            load(d, from);
        }
    }
}

int document_stays(struct app *a, struct document *d)
{
    if (!a->closing || may_go(a, d)) {
        return 0;
    }
    app_stay(a);
    return 1;
}

enum { NEW, OPEN, SAVE, SAVE_AS, COMMANDS };

int document_bar(struct app *a)
{
    static const struct {
        const char *label;
        int key; /* with Ctrl */
    } commands[COMMANDS] = {
        {"New", 'N' - '@'}, {"Open", 'O' - '@'}, {"Save", 'S' - '@'}, {"Save as", 0}};
    int wanted = -1;
    for (int i = 0; i < COMMANDS; i++) {
        const struct rectangle r = {8 + 78 * i, 5, 74, 32};
        if (app_button(a, r, commands[i].label, APP_FLAT) ||
            (commands[i].key != 0 && a->key == commands[i].key)) {
            wanted = i;
        }
    }
    return wanted;
}

void document_do(struct app *a, struct document *d, int wanted)
{
    char from[PATH_MAX_LENGTH + 1];
    if (wanted == NEW && may_go(a, d)) {
        empty(d);
    } else if (wanted == OPEN && may_go(a, d) && ask_path(a, d, "Open", "Open", from)) {
        load(d, from);
    } else if (wanted == SAVE || wanted == SAVE_AS) {
        (void)save(a, d, wanted == SAVE_AS);
    }
    show_title(a, d);
}
