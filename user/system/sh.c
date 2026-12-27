/*
 * user/system/sh.c - The shell in user space.
 *
 *   sh              read commands from standard input (typed lines are
 *                   echoed and edited with Backspace when it is the keyboard)
 *   sh -c "line"    run one line
 *
 * A line is commands joined by '|', each with words, 'quoted' or "quoted"
 * text, $NAME, ${NAME} and $? (the last exit status), and redirections
 * < file, > file and >> file; '&' at the end runs it in the background, ';'
 * separates lines. NAME=value alone sets a variable; every variable is in
 * the environment of the programs it starts. Built in: cd, pwd, exit [n],
 * set, unset NAME, export NAME[=value], wait [id], jobs, kill id. Programs
 * are found in /bin, then /sbin, unless the name has a '/'.
 */
#include "aureon.h"
#include "window.h"

#define LINE_MAX     256
#define WORDS_MAX    32
#define STAGES_MAX   8
#define VARS_MAX     32
#define VAR_TEXT_MAX 160
#define JOBS_MAX     8

static char vars[VARS_MAX][VAR_TEXT_MAX]; /* "NAME=value", or empty */
static long last_status;
static long jobs[JOBS_MAX]; /* background ids not yet waited for */
static int interactive;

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

/* ---- Reading a line ------------------------------------------------------ */

/* A line into `line`; 0 at the end of standard input. */
static int read_line(char *line, size_t size)
{
    size_t n = 0;
    for (;;) {
        char c;
        const long got = read_in(&c, 1);
        if (got <= 0) {
            line[n] = '\0';
            return n > 0;
        }
        if (c == '\r' || c == '\n') {
            if (interactive) {
                print_char('\n');
            }
            line[n] = '\0';
            return 1;
        }
        if (c == '\b' || c == 0x7f) {
            if (n > 0) {
                n--;
                if (interactive) {
                    print("\b \b");
                }
            }
            continue;
        }
        if ((unsigned char)c < ' ' || (unsigned char)c >= 0x80 || n + 1 >= size) {
            continue; /* arrows and other keys, or a full line */
        }
        line[n++] = c;
        if (interactive) {
            print_char(c);
        }
    }
}

/* ---- Splitting a line ---------------------------------------------------- */

enum token { T_WORD, T_PIPE, T_IN, T_OUT, T_APPEND, T_BACKGROUND, T_END };

struct lexer {
    const char *p;
    char text[LINE_MAX * 2]; /* the words, expanded, one after another */
    size_t used;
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
    }
    l->text[l->used++] = '\0';
    return T_WORD;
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

static long wait_child(long id)
{
    const long status = wait_program(id);
    forget_job(id);
    return status;
}

static int builtin(struct stage *s)
{
    const char *cmd = s->argv[0];
    if (strcmp(cmd, "cd") == 0) {
        const char *to = s->argc > 1 ? s->argv[1] : "/";
        const long r = chdir(to);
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

static struct window_memory *window; /* of the terminal; NULL: it has none */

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
        if (i == started - 1 && started == count) {
            last_status = status < 0 ? 127 : status;
        }
    }
    if (lent && window->opened != 0) {
        window_close(window); /* it may have crashed */
    }
}

/* Parse and run one command line (no ';'). */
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
            s->argv[s->argc++] = word;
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

/* A line may hold several commands separated by ';' (outside quotes). */
static void run_lines(char *line)
{
    char quote = 0;
    char *start = line;
    for (char *p = line;; p++) {
        if (*p == '\'' || *p == '"') {
            quote = quote == 0 ? *p : quote == *p ? 0 : quote;
        }
        if (*p == '\0' || (*p == ';' && quote == 0)) {
            const int end = *p == '\0';
            *p = '\0';
            run_line(start);
            if (end) {
                return;
            }
            start = p + 1;
        }
    }
}

int main(int argc, char **argv)
{
    for (char **e = environ; e != NULL && *e != NULL; e++) {
        set_var(*e);
    }
    if (argc == 3 && strcmp(argv[1], "-c") == 0) {
        char line[LINE_MAX];
        copy_string(line, argv[2], sizeof line);
        run_lines(line);
        return (int)last_status;
    }
    interactive = argc == 1;
    unsigned long length;
    const long memory = shared(&length);
    if (memory >= 0 && length >= sizeof *window) {
        window = (struct window_memory *)memory;
    }
    char line[LINE_MAX];
    for (;;) {
        if (interactive) {
            print("sh$ ");
        }
        if (!read_line(line, sizeof line)) {
            break;
        }
        run_lines(line);
    }
    return (int)last_status;
}
