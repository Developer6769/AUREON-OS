/*
 * user/system/sh.c - The shell in user space.
 *
 *   sh                    read commands from standard input
 *   sh file [words]       run the file's lines; $1 to $9 are the words
 *   sh -c "line"          run one line
 *
 * A line is commands joined by '|', each with words, 'quoted' or "quoted"
 * text, $NAME, ${NAME} and $? (the last exit status), and redirections
 * < file, > file and >> file; '&' at the end runs it in the background, ';'
 * separates commands, and after "&&" or "||" one runs only if the last did well,
 * or did not. In a word without quotes * ? and [a-z] stand for the files that
 * match, and ~ for the home directory. NAME=value alone sets a variable; every
 * variable is in the environment of the programs it starts. `help` lists what is
 * built in. Programs are found in /bin, then /sbin, unless the name has a '/'.
 *
 * Lines are typed with lib/text/line_editor.c: arrows, history, Tab. In a window of
 * desk, Ctrl+C ends the program that runs; elsewhere it ends this shell.
 */
#include "aureon.h"
#include "lib/text/glob.h"
#include "lib/text/line_editor.h"
#include "window.h"

#define LINE_MAX     256
#define WORDS_MAX    31 /* what a program can be given */
#define TEXT_MAX     4096
#define STAGES_MAX   8
#define VARS_MAX     32
#define VAR_TEXT_MAX 160
#define JOBS_MAX     8

static char vars[VARS_MAX][VAR_TEXT_MAX]; /* "NAME=value", or empty */
static long last_status;
static long jobs[JOBS_MAX]; /* background ids not yet waited for */
static char **words_given;  /* $0 to $9 */
static int words_count;
static struct window_memory *window; /* of the terminal; NULL: it has none */

/* ---- Variables ----------------------------------------------------------- */

static char *find_var(const char *name, size_t length)
{
    for (int i = 0; i < VARS_MAX; i++) {
        if (vars[i][0] != '\0' && strncmp(vars[i], name, length) == 0 && vars[i][length] == '=') {
            return vars[i];
        }
    }
    return NULL;
}

static const char *get_var(const char *name, size_t length)
{
    const char *v = find_var(name, length);
    return v != NULL ? v + length + 1 : NULL;
}

/* Set from "NAME=value"; 0, or -1 if there is no room or it is too long. */
static int set_var(const char *assignment)
{
    const char *eq = strchr(assignment, '=');
    if (eq == NULL || eq == assignment || strlen(assignment) >= VAR_TEXT_MAX) {
        return -1;
    }
    char *slot = find_var(assignment, (size_t)(eq - assignment));
    for (int i = 0; slot == NULL && i < VARS_MAX; i++) {
        if (vars[i][0] == '\0') {
            slot = vars[i];
        }
    }
    if (slot == NULL) {
        return -1;
    }
    copy_string(slot, assignment, VAR_TEXT_MAX);
    return 0;
}

static void unset_var(const char *name)
{
    char *v = find_var(name, strlen(name));
    if (v != NULL) {
        v[0] = '\0';
    }
}

static int is_name_char(char c, int first)
{
    return c == '_' || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (!first && c >= '0' && c <= '9');
}

/* ---- Splitting a line ---------------------------------------------------- */

enum token { T_WORD, T_PIPE, T_IN, T_OUT, T_APPEND, T_BACKGROUND, T_END };

struct lexer {
    const char *p;
    char text[TEXT_MAX]; /* the words, expanded, one after another */
    size_t used;
    int wild; /* the last word is a pattern for files' names */
};

/* Append the value of the variable at *p (after the '$'). */
static int expand(struct lexer *l, const char **p)
{
    const char *s = *p;
    char number[21];
    const char *value = NULL;
    if (*s == '?') {
        size_t at = sizeof number - 1;
        unsigned long v = (unsigned long)last_status;
        number[at] = '\0';
        do {
            number[--at] = (char)('0' + v % 10);
            v /= 10;
        } while (v != 0);
        value = number + at;
        s++;
    } else if (*s >= '0' && *s <= '9') {
        value = *s - '0' < words_count ? words_given[*s - '0'] : NULL;
        s++;
    } else {
        const int braces = *s == '{';
        const char *name = s + braces;
        size_t length = 0;
        while (is_name_char(name[length], length == 0)) {
            length++;
        }
        if (length == 0 || (braces && name[length] != '}')) {
            return -1;
        }
        value = get_var(name, length);
        s = name + length + braces;
    }
    for (; value != NULL && *value != '\0'; value++) {
        if (l->used + 1 >= sizeof l->text) {
            return -1;
        }
        l->text[l->used++] = *value;
    }
    *p = s;
    return 0;
}

/* The next token; a word's text starts at *word. -1 on bad syntax. */
static int next_token(struct lexer *l, char **word)
{
    while (*l->p == ' ' || *l->p == '\t') {
        l->p++;
    }
    const char c = *l->p;
    if (c == '\0' || c == '#') {
        return T_END;
    }
    if (c == '|' || c == '<' || c == '&') {
        l->p++;
        return c == '|' ? T_PIPE : c == '<' ? T_IN : T_BACKGROUND;
    }
    if (c == '>') {
        l->p++;
        if (*l->p == '>') {
            l->p++;
            return T_APPEND;
        }
        return T_OUT;
    }
    *word = l->text + l->used;
    char quote = 0;
    int quoted = 0;
    l->wild = 0;
    if (*l->p == '~' && (l->p[1] == '\0' || strchr("/ \t|<>&", l->p[1]) != NULL)) {
        const char *home = get_var("HOME", 4);
        for (home = home != NULL ? home : "/home"; *home != '\0' && l->used + 1 < TEXT_MAX;) {
            l->text[l->used++] = *home++;
        }
        l->p++;
    }
    for (;;) {
        const char d = *l->p;
        if (d == '\0' && quote != 0) {
            return -1; /* an unclosed quote */
        }
        if (d == '\0' || (quote == 0 && strchr(" \t|<>&#", d) != NULL)) {
            break;
        }
        l->p++;
        if (quote == 0 && (d == '\'' || d == '"')) {
            quote = d;
            quoted = 1;
            continue;
        }
        if (d == quote) {
            quote = 0;
            continue;
        }
        if (d == '$' && quote != '\'') {
            if (expand(l, &l->p) < 0) {
                return -1;
            }
            continue;
        }
        if (l->used + 1 >= sizeof l->text) {
            return -1;
        }
        l->text[l->used++] = d;
        l->wild = l->wild || d == '*' || d == '?' || d == '[';
    }
    l->wild = l->wild && !quoted;
    if (l->used >= sizeof l->text) {
        return -1;
    }
    l->text[l->used++] = '\0';
    return T_WORD;
}

/* In front of the last '/' of `path`, with it: how many letters. */
static size_t folder_length(const char *path)
{
    size_t length = 0;
    for (size_t i = 0; path[i] != '\0'; i++) {
        length = path[i] == '/' ? i + 1 : length;
    }
    return length;
}

/* The names in the folder that `path` starts with ("" is this one); -1. */
static long open_folder(const char *path)
{
    char folder[LINE_MAX];
    const size_t length = folder_length(path);
    copy_string(folder, path, length + 1 < sizeof folder ? length + 1 : sizeof folder);
    return open(length == 0 ? "." : folder, OPEN_DIRECTORY);
}

static int before(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return (unsigned char)*a < (unsigned char)*b;
}

/* The files that `pattern` stands for, in order, into argv; how many, or -1 if there
 * is no room. shortcut: wildcards only in the last part of a path, as in the kernel's
 * shell, until someone wants a wildcard before a slash. */
static int find_files(struct lexer *l, const char *pattern, char **argv, int room)
{
    char name[NAME_SIZE];
    const size_t folder = folder_length(pattern);
    const char *last = pattern + folder;
    const long fd = open_folder(pattern);
    int count = 0;
    while (fd >= 0 && readdir(fd, name, sizeof name) > 0) {
        const size_t length = strlen(name);
        if (length > 0 && name[length - 1] == '/') {
            name[length - 1] = '\0';
        }
        if ((name[0] == '.' && last[0] != '.') || !glob_match(last, name)) {
            continue;
        }
        if (count == room || l->used + folder + strlen(name) + 1 > sizeof l->text) {
            count = -1;
            break;
        }
        char *text = l->text + l->used;
        copy_string(text, pattern, folder + 1);
        copy_string(text + folder, name, sizeof l->text - l->used - folder);
        l->used += folder + strlen(name) + 1;
        int at = count++;
        for (; at > 0 && before(text, argv[at - 1]); at--) {
            argv[at] = argv[at - 1];
        }
        argv[at] = text;
    }
    if (fd >= 0) {
        close(fd);
    }
    return count;
}

struct stage {
    char *argv[WORDS_MAX + 1];
    int argc;
    char *in, *out;
    int append;
};

/* ---- Running ------------------------------------------------------------- */

/* The environment for a child: every variable. */
static char *const *environment(void)
{
    static char *envp[VARS_MAX + 1];
    int n = 0;
    for (int i = 0; i < VARS_MAX; i++) {
        if (vars[i][0] != '\0') {
            envp[n++] = vars[i];
        }
    }
    envp[n] = NULL;
    return envp;
}

/* Where program `name` is: as given with a '/', else in /bin or /sbin. */
static int find_program(const char *name, char *path, size_t size)
{
    struct file_stat st;
    if (strchr(name, '/') != NULL) {
        copy_string(path, name, size);
        return stat(path, &st) == 0 && st.directory == 0;
    }
    static const char *const dirs[] = {"/bin/", "/sbin/"};
    for (int i = 0; i < 2; i++) {
        copy_string(path, dirs[i], size);
        const size_t n = strlen(path);
        copy_string(path + n, name, size - n);
        if (stat(path, &st) == 0 && st.directory == 0) {
            return 1;
        }
    }
    return 0;
}

static void remember_job(long id)
{
    for (int i = 0; i < JOBS_MAX; i++) {
        if (jobs[i] == 0) {
            jobs[i] = id;
            return;
        }
    }
}

static void forget_job(long id)
{
    for (int i = 0; i < JOBS_MAX; i++) {
        if (jobs[i] == id) {
            jobs[i] = 0;
        }
    }
}

static int stopped; /* with Ctrl+C, while the last line ran */

static long wait_child(long id)
{
    long status;
    unsigned int seen = 0;
    if (window == NULL) {
        status = wait_program(id);
    } else { /* desk counts Ctrl+C for the shell that waits last */
        seen = *(volatile unsigned int *)&window->interrupts;
        window->waiting = id;
        while ((status = wait_some(id, 50)) == ERR_BUSY) {
            const unsigned int now = *(volatile unsigned int *)&window->interrupts;
            if (now != seen && window->waiting == id) {
                kill(id);
                stopped = 1;
            }
            seen = now;
        }
        window->waiting = 0;
    }
    forget_job(id);
    return status;
}

/* Say which background programs have ended. */
static void look_at_jobs(void)
{
    for (int i = 0; i < JOBS_MAX; i++) {
        const long status = jobs[i] != 0 ? wait_some(jobs[i], 1) : ERR_BUSY;
        if (status != ERR_BUSY) {
            print("[");
            print_number((unsigned long)jobs[i]);
            print(status == 0 ? "] done\n" : "] ended, status ");
            if (status != 0) {
                print_number((unsigned long)(status < 0 ? 127 : status));
                print("\n");
            }
            jobs[i] = 0;
        }
    }
}

static struct line_editor editor;
static int run_file(const char *path);
static const char *const builtins[] = {"cd",      "clear", "exit", "export", "help",
                                       "history", "jobs",  "kill", "pwd",    "set",
                                       "source",  "unset", "wait"};
#define BUILTINS ((int)(sizeof builtins / sizeof builtins[0]))

static int builtin(struct stage *s)
{
    const char *cmd = s->argv[0];
    if (strcmp(cmd, "cd") == 0) {
        static char previous[LINE_MAX] = "/";
        char home[LINE_MAX], here[LINE_MAX];
        const char *to = s->argc > 1 ? s->argv[1] : home_path("", home, sizeof home);
        if (strcmp(to, "-") == 0) {
            copy_string(home, previous, sizeof home);
            to = home;
        }
        const long at = getcwd(here, sizeof here);
        const long r = chdir(to);
        if (r >= 0 && at >= 0) {
            copy_string(previous, here, sizeof previous);
        }
        if (r < 0) {
            print_error("cd", to, r);
        }
        last_status = r < 0;
        return 1;
    }
    if (strcmp(cmd, "pwd") == 0) {
        char where[256];
        if (getcwd(where, sizeof where) >= 0) {
            print(where);
            print("\n");
        }
        last_status = 0;
        return 1;
    }
    if (strcmp(cmd, "exit") == 0) {
        exit(s->argc > 1 ? (int)parse_number(s->argv[1]) : (int)last_status);
    }
    if (strcmp(cmd, "help") == 0) {
        print("cd [folder|-]  go there, home or back   pwd      where this is\n"
              "history        the last lines          clear    the screen\n"
              "NAME=value     set a variable          set      list them\n"
              "export unset   NAME ...                source   run a file here\n"
              "jobs           in the background       wait [id], kill id\n"
              "exit [n]\n"
              "a | b   < in   > out   >> out   a; b   a && b   a || b   a &\n"
              "*.txt ? [a-z]  files   ~  home   $NAME $?   'text' \"text $NAME\"\n"
              "Up, Down: earlier lines. Tab: finish a name. ls /bin: the programs.\n");
        last_status = 0;
        return 1;
    }
    if (strcmp(cmd, "history") == 0) {
        for (size_t age = line_editor_history_count(&editor); age > 0; age--) {
            print(line_editor_history(&editor, age));
            print("\n");
        }
        last_status = 0;
        return 1;
    }
    if (strcmp(cmd, "clear") == 0) {
        if (window != NULL) {
            print("\x1b[2J\x1b[H");
        } else {
            clear_screen();
        }
        last_status = 0;
        return 1;
    }
    if (strcmp(cmd, "source") == 0) {
        last_status = s->argc > 1 ? run_file(s->argv[1]) : 2;
        return 1;
    }
    if (strcmp(cmd, "set") == 0) {
        for (int i = 0; i < VARS_MAX; i++) {
            if (vars[i][0] != '\0') {
                print(vars[i]);
                print("\n");
            }
        }
        last_status = 0;
        return 1;
    }
    if (strcmp(cmd, "unset") == 0 || strcmp(cmd, "export") == 0) {
        last_status = 0;
        for (int i = 1; i < s->argc; i++) {
            if (cmd[0] == 'u') {
                unset_var(s->argv[i]);
            } else if (strchr(s->argv[i], '=') != NULL && set_var(s->argv[i]) < 0) {
                print("sh: cannot set ");
                print(s->argv[i]);
                print("\n");
                last_status = 1;
            }
        }
        return 1;
    }
    if (strcmp(cmd, "jobs") == 0) {
        look_at_jobs();
        for (int i = 0; i < JOBS_MAX; i++) {
            if (jobs[i] != 0) {
                print("[");
                print_number((unsigned long)jobs[i]);
                print("] running\n");
            }
        }
        last_status = 0;
        return 1;
    }
    if (strcmp(cmd, "wait") == 0) {
        last_status = 0;
        if (s->argc > 1) {
            const long r = wait_child(parse_number(s->argv[1]));
            last_status = r < 0 ? 127 : r;
        } else {
            for (int i = 0; i < JOBS_MAX; i++) {
                if (jobs[i] != 0) {
                    last_status = wait_child(jobs[i]);
                }
            }
        }
        return 1;
    }
    if (strcmp(cmd, "kill") == 0) {
        const long id = s->argc > 1 ? parse_number(s->argv[1]) : -1;
        const long r = id > 0 ? kill(id) : ERR_ARGUMENTS;
        if (r < 0) {
            print_error("kill", s->argc > 1 ? s->argv[1] : "(no id)", r);
        }
        last_status = r < 0;
        return 1;
    }
    return 0;
}

static void close_if(long fd)
{
    if (fd >= 0) {
        close(fd);
    }
}

/* Run the stages joined by pipes; wait for them unless in the background. */
static void run(struct stage *stages, int count, int background)
{
    if (count == 1 && stages[0].in == NULL && stages[0].out == NULL && builtin(&stages[0])) {
        return;
    }
    long ids[STAGES_MAX];
    long previous_read = -1;
    int started = 0, lent = 0;
    for (int i = 0; i < count; i++) {
        struct stage *s = &stages[i];
        long fds[2] = {-1, -1};
        if (i + 1 < count && pipe(fds) < 0) {
            print("sh: cannot make a pipe\n");
            break;
        }
        long in = previous_read, out = fds[1];
        long in_file = -1, out_file = -1;
        if (s->in != NULL) {
            in = in_file = open(s->in, OPEN_READ);
            if (in < 0) {
                print_error("sh", s->in, in);
            }
        }
        if (s->out != NULL) {
            out = out_file = open(s->out, s->append ? OPEN_APPEND : OPEN_WRITE);
            if (out < 0) {
                print_error("sh", s->out, out);
            }
        }
        char path[128];
        long id = -1;
        if ((s->in == NULL || in >= 0) && (s->out == NULL || out >= 0)) {
            if (!find_program(s->argv[0], path, sizeof path)) {
                print("sh: ");
                print(s->argv[0]);
                print(": not found\n");
                id = -1;
            } else {
                /* A program alone in front may draw in the terminal's window. */
                const struct spawn_share share = {{environment(), in, out}, window};
                lent = window != NULL && count == 1 && !background && in < 0 && out < 0;
                id =
                    lent ? spawn_shared(path, s->argv, &share) : spawn_io(path, s->argv, &share.io);
                if (id < 0) {
                    print_error("sh", s->argv[0], id);
                }
            }
        }
        /* Only the children keep the pipe ends: the reader then sees the
         * end when its writer exits. */
        close_if(previous_read);
        close_if(fds[1]);
        close_if(in_file);
        close_if(out_file);
        previous_read = fds[0];
        if (id > 0) {
            ids[started++] = id;
        } else {
            last_status = 127;
        }
    }
    close_if(previous_read);
    if (background) {
        for (int i = 0; i < started; i++) {
            remember_job(ids[i]);
            print("[");
            print_number((unsigned long)ids[i]);
            print("]\n");
        }
        last_status = 0;
        return;
    }
    for (int i = 0; i < started; i++) {
        const long status = wait_child(ids[i]);
        for (int k = i + 1; k < started && stopped; k++) {
            kill(ids[k]); /* the whole line */
        }
        if (i == started - 1 && started == count) {
            last_status = status < 0 ? 127 : status;
        }
    }
    if (lent && window->opened != 0) {
        window_close(window); /* it may have crashed */
    }
    if (stopped) {
        print("^C\n");
        last_status = 130;
    }
}

/* Parse and run one command (no ';', "&&" or "||"). */
static void run_line(const char *line)
{
    static struct lexer l;
    l.p = line;
    l.used = 0;
    struct stage stages[STAGES_MAX];
    int count = 1, background = 0;
    for (int i = 0; i < STAGES_MAX; i++) {
        stages[i].argc = 0;
        stages[i].in = stages[i].out = NULL;
        stages[i].append = 0;
    }
    for (;;) {
        char *word = NULL;
        const int t = next_token(&l, &word);
        struct stage *s = &stages[count - 1];
        if (t == T_END) {
            break;
        }
        if (t < 0 || background) {
            print(t < 0 ? "sh: syntax error\n" : "sh: '&' goes at the end\n");
            last_status = 2;
            return;
        }
        if (t == T_WORD) {
            if (s->argc == WORDS_MAX) {
                print("sh: too many words\n");
                last_status = 2;
                return;
            }
            s->argv[s->argc] = word;
            if (l.wild) {
                const int found = find_files(&l, word, s->argv + s->argc, WORDS_MAX - s->argc);
                if (found < 0) {
                    print("sh: too many files match\n");
                    last_status = 2;
                    return;
                }
                if (found == 0) {
                    s->argv[s->argc] = word; /* it stays as it is */
                }
                s->argc += found == 0 ? 0 : found - 1;
            }
            s->argc++;
        } else if (t == T_PIPE) {
            if (s->argc == 0 || count == STAGES_MAX) {
                print("sh: syntax error near '|'\n");
                last_status = 2;
                return;
            }
            count++;
        } else if (t == T_BACKGROUND) {
            background = 1;
        } else {
            char *file = NULL;
            if (next_token(&l, &file) != T_WORD) {
                print("sh: a redirection needs a file name\n");
                last_status = 2;
                return;
            }
            if (t == T_IN) {
                s->in = file;
            } else {
                s->out = file;
                s->append = t == T_APPEND;
            }
        }
    }
    if (stages[count - 1].argc == 0) {
        if (count > 1) {
            print("sh: syntax error near '|'\n");
            last_status = 2;
        }
        return;
    }
    for (int i = 0; i < count; i++) {
        stages[i].argv[stages[i].argc] = NULL;
    }
    /* NAME=value alone sets a variable. */
    struct stage *first = &stages[0];
    if (count == 1 && first->argc == 1 && strchr(first->argv[0], '=') != NULL &&
        is_name_char(first->argv[0][0], 1)) {
        last_status = set_var(first->argv[0]) < 0;
        return;
    }
    run(stages, count, background);
}

/* Several commands with ';', "&&" or "||" between them (outside quotes). */
static void run_lines(char *line)
{
    char quote = 0;
    char *start = line;
    int skip = 0;
    stopped = 0;
    for (char *p = line;; p++) {
        if ((*p == '\'' || *p == '"') && (quote == 0 || quote == *p)) {
            quote = quote == 0 ? *p : 0;
        }
        const int comment =
            *p == '#' && quote == 0 && (p == line || strchr(" \t;&|", p[-1]) != NULL);
        const char c = comment ? '\0' : quote != 0 && *p != '\0' ? ' ' : *p;
        const int two = (c == '&' || c == '|') && p[1] == c;
        if (c != '\0' && c != ';' && !two) {
            continue;
        }
        *p = '\0';
        if (!skip) {
            run_line(start);
        }
        if (c == '\0' || stopped) {
            return;
        }
        /* What is skipped leaves the status, so that a && b || c works. */
        skip = c == '&' ? last_status != 0 : c == '|' ? last_status == 0 : 0;
        p += two;
        start = p + 1;
    }
}

/* ---- Reading lines ------------------------------------------------------- */

/* A line of a file into `line`, cut at `size`; 0 at its end. */
static int read_file_line(long fd, char *line, size_t size)
{
    size_t n = 0;
    char c;
    long got;
    while ((got = read(fd, &c, 1)) == 1 && c != '\n') {
        if (c != '\r') {
            if (n + 1 >= size) {
                print("sh: a line is too long\n");
                return 0;
            }
            line[n++] = c;
        }
    }
    line[n] = '\0';
    return got == 1 || n > 0;
}

/* Its lines, one after the other; the last one's status. */
static int run_file(const char *path)
{
    static int nested;
    char line[LINE_MAX];
    const long fd = nested < 4 ? open(path, OPEN_READ) : ERR_NO_FD;
    if (fd < 0) {
        print_error("sh", path, fd);
        return 127;
    }
    nested++;
    last_status = 0;
    stopped = 0;
    while (!stopped && read_file_line(fd, line, sizeof line)) {
        run_lines(line);
    }
    nested--;
    close(fd);
    return (int)last_status;
}

/* What the editor writes, together: each write wakes the terminal. */
static char shown[1024];
static size_t shown_length;

static void show(void)
{
    if (shown_length > 0) {
        write(shown, shown_length);
        shown_length = 0;
    }
}

static void put_char(void *context, char c)
{
    (void)context;
    if (shown_length == sizeof shown) {
        show();
    }
    shown[shown_length++] = c;
}

static void put_text(const char *text)
{
    while (*text != '\0') {
        put_char(NULL, *text++);
    }
}

/* Only desk's terminals know colors here: the console has its own. */
static void color_prompt(void *context, bool prompt)
{
    (void)context;
    if (window != NULL) {
        put_text(prompt ? "\x1b[92m" : "\x1b[0m");
    }
}

/* The names that a line can start with: what is built in, and the programs. */
#define COMMANDS_MAX 96
static const char *commands[COMMANDS_MAX];

static size_t find_commands(void)
{
    static char text[2048];
    size_t count = 0, used = 0;
    for (; count < (size_t)BUILTINS; count++) {
        commands[count] = builtins[count];
    }
    const long fd = open("/bin", OPEN_DIRECTORY);
    while (fd >= 0 && count < COMMANDS_MAX && used + NAME_SIZE <= sizeof text &&
           readdir(fd, text + used, NAME_SIZE) > 0) {
        commands[count++] = text + used;
        used += strlen(text + used) + 1;
    }
    if (fd >= 0) {
        close(fd);
    }
    return count;
}

/* Tab: the paths that start with `word`. */
static size_t complete_path(void *context, const char *word, const char **candidates, size_t max)
{
    static char text[TEXT_MAX];
    char name[NAME_SIZE];
    const size_t folder = folder_length(word), typed = strlen(word) - folder;
    const long fd = open_folder(word);
    size_t count = 0, used = 0;
    (void)context;
    while (fd >= 0 && count < max && readdir(fd, name, sizeof name) > 0) {
        const size_t length = folder + strlen(name) + 1;
        /* One with a space would need quotes around it. */
        if (strncmp(name, word + folder, typed) != 0 || strchr(name, ' ') != NULL ||
            (typed == 0 && name[0] == '.')) {
            continue;
        }
        if (used + length > sizeof text) {
            break;
        }
        copy_string(text + used, word, folder + 1);
        copy_string(text + used + folder, name, sizeof text - used - folder);
        candidates[count++] = text + used;
        used += length;
    }
    if (fd >= 0) {
        close(fd);
    }
    return count;
}

/* A line into the editor; 0 at the end of standard input. */
static int read_line(void)
{
    static char prompt[LINE_MAX + 8], keys[64];
    static long key_count, key_at; /* read, and not looked at yet */
    char here[LINE_MAX];
    if (getcwd(here, sizeof here) < 0) {
        copy_string(here, "?", sizeof here);
    }
    copy_string(prompt, "sh:", sizeof prompt);
    copy_string(prompt + 3, here, sizeof prompt - 3);
    copy_string(prompt + strlen(prompt), "$ ", sizeof prompt - strlen(prompt));
    if (window != NULL) {
        window->waiting = 0; /* Ctrl+C is this shell's own key now */
    }
    color_prompt(NULL, true);
    put_text(prompt);
    color_prompt(NULL, false);
    line_editor_start(&editor, prompt);
    for (;;) {
        if (key_at == key_count) {
            show();
            key_at = 0;
            key_count = read_in(keys, sizeof keys);
            if (key_count <= 0) {
                key_count = 0;
                return editor.length > 0; /* the last line had no end */
            }
        }
        char c = keys[key_at++];
        c = c == '\r' ? '\n' : c == 0x7f ? '\b' : c;
        if (c == '\t' && editor.length == 0) {
            continue; /* a file's line may start with one */
        }
        const enum line_editor_result result = line_editor_key(&editor, (uint8_t)c);
        if (result != LINE_EDITOR_EDITING) {
            show();
            if (result == LINE_EDITOR_DONE) {
                return 1;
            }
            last_status = 130;
            editor.line[0] = '\0';
            return 1;
        }
    }
}

int main(int argc, char **argv)
{
    static char line[LINE_MAX];
    for (char **e = environ; e != NULL && *e != NULL; e++) {
        set_var(*e);
    }
    words_given = argv;
    words_count = argc;
    unsigned long length;
    const long memory = shared(&length);
    if (memory >= 0 && length >= sizeof *window) {
        window = (struct window_memory *)memory;
    }
    if (argc == 3 && strcmp(argv[1], "-c") == 0) {
        copy_string(line, argv[2], sizeof line);
        run_lines(line);
        return (int)last_status;
    }
    if (argc > 1) {
        words_given = argv + 1;
        words_count = argc - 1;
        return run_file(argv[1]);
    }
    line_editor_init(&editor, put_char, NULL);
    line_editor_set_words(&editor, commands, find_commands());
    line_editor_set_completer(&editor, complete_path);
    line_editor_set_prompt_hook(&editor, color_prompt);
    if (window != NULL) {
        print("AUREON shell. help: what it can do\n");
    }
    while (read_line()) {
        copy_string(line, line_editor_line(&editor), sizeof line);
        run_lines(line);
        look_at_jobs();
    }
    return (int)last_status;
}
