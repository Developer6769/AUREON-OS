/*
 * user/apps/tasks.c - Task Manager: what runs and how much of the processors it
 * takes, the load of the processors, the memory and the network over the last
 * minutes, and ending a program of this desktop.
 *
 *   tasks [monitor]   with the graphs first
 */
#include "app.h"
#include "lib/text/key_codes.h"

#define TASKS_MAX 96
#define HISTORY   120 /* one a second */

static struct task {
    long id;
    unsigned long ticks;
    int load; /* in 1/10 percent of all processors */
    char state[12], name[32];
} tasks[TASKS_MAX];
static int task_count;
static long chosen = -1; /* its id */
static unsigned long all_before, busy_before;
static int cpu_history[HISTORY], memory_history[HISTORY], history_count;
static int net_history[HISTORY]; /* frames a second */
static unsigned long frames_before;
#define CPUS_MAX 16
static int cpu_load[CPUS_MAX], cpu_count;       /* percent, of each */
static unsigned long memory_total, memory_free; /* in KiB */
static int performance;                         /* that page is shown */
static struct app_scroll scroll;
static char message[80];
static long ending = -1; /* the id that was asked to end */

static char text[16384];

static const char *load_file(const char *path)
{
    const long size = read_file(path, text, sizeof text - 1);
    text[size > 0 ? size : 0] = '\0';
    return text;
}

/* The next word of a line into `out`; what comes after it. */
static const char *word(const char *at, char *out, size_t size)
{
    size_t n = 0;
    while (*at == ' ') {
        at++;
    }
    for (; *at != '\0' && *at != ' ' && *at != '\n'; at++) {
        if (n + 1 < size) {
            out[n++] = *at;
        }
    }
    out[n] = '\0';
    return at;
}

static const char *next_line(const char *at)
{
    while (*at != '\0' && *at++ != '\n') {
    }
    return at;
}

static unsigned long number_after(const char *name)
{
    char value[24] = "0";
    for (const char *line = text; *line != '\0'; line = next_line(line)) {
        if (strncmp(line, name, strlen(name)) == 0) {
            (void)word(line + strlen(name), value, sizeof value);
        }
    }
    const long number = parse_number(value);
    return number < 0 ? 0 : (unsigned long)number;
}

static void remember(int *history, int value)
{
    for (int i = 0; i + 1 < HISTORY; i++) {
        history[i] = history[i + 1];
    }
    history[HISTORY - 1] = value;
}

static void look(void)
{
    /* Each processor: number, switches, busy and idle ticks. */
    static unsigned long cpu_busy[CPUS_MAX], cpu_all[CPUS_MAX];
    unsigned long busy = 0, all = 0;
    cpu_count = 0;
    for (const char *line = next_line(load_file("/proc/sched")); *line >= '0' && *line <= '9';
         line = next_line(line)) {
        char skipped[24], value[2][24];
        const char *at = word(word(line, skipped, sizeof skipped), skipped, sizeof skipped);
        at = word(at, value[0], sizeof value[0]);
        (void)word(at, value[1], sizeof value[1]);
        const unsigned long b = (unsigned long)parse_number(value[0]);
        const unsigned long every = b + (unsigned long)parse_number(value[1]);
        busy += b;
        all += every;
        if (cpu_count < CPUS_MAX) {
            const int i = cpu_count++;
            const unsigned long ran = every - cpu_all[i];
            cpu_load[i] = ran == 0 ? 0 : (int)((b - cpu_busy[i]) * 100 / ran);
            cpu_busy[i] = b;
            cpu_all[i] = every;
        }
    }
    const unsigned long passed = all > all_before ? all - all_before : 1;
    const int first = all_before == 0;
    static struct task before[TASKS_MAX];
    const int before_count = task_count;
    for (int i = 0; i < before_count; i++) {
        before[i] = tasks[i];
    }
    task_count = 0;
    int found = 0;
    for (const char *line = next_line(load_file("/proc/threads"));
         *line != '\0' && task_count < TASKS_MAX; line = next_line(line)) {
        struct task *t = &tasks[task_count++];
        char value[24];
        const char *at = word(line, value, sizeof value);
        t->id = parse_number(value);
        at = word(at, t->state, sizeof t->state);
        at = word(at, value, sizeof value);
        t->ticks = (unsigned long)parse_number(value);
        (void)word(at, t->name, sizeof t->name);
        t->load = 0;
        for (int k = 0; k < before_count; k++) {
            if (before[k].id == t->id && t->ticks > before[k].ticks) {
                const unsigned long load = (t->ticks - before[k].ticks) * 1000 / passed;
                t->load = load > 1000 ? 1000 : (int)load;
            }
        }
        found = found || t->id == ending;
    }
    if (ending >= 0) {
        copy_string(message, found ? "It was not started from this desktop." : "Ended.",
                    sizeof message);
        ending = -1;
    }
    (void)load_file("/proc/meminfo");
    memory_total = number_after("MemTotal:");
    memory_free = number_after("MemFree:");
    (void)load_file("/proc/net");
    const unsigned long frames = number_after("frames ");
    if (!first) {
        remember(cpu_history, (int)((busy - busy_before) * 100 / passed));
        remember(memory_history,
                 memory_total == 0 ? 0 : (int)((memory_total - memory_free) * 100 / memory_total));
        remember(net_history, (int)(frames - frames_before));
        history_count += history_count < HISTORY;
    }
    frames_before = frames;
    all_before = all;
    busy_before = busy;
}

/* The newest at the right; `top` is the value at the upper edge. */
static void graph(struct app *a, struct rectangle r, const char *name, const int *history, int top,
                  const char *value)
{
    app_text(a, app_bold, r.x, r.y, 200, name, a->colors->text);
    app_text(a, app_plain, r.x + r.w - canvas_text_width(app_plain, value), r.y, 200, value,
             a->colors->text);
    const struct rectangle box = {r.x, r.y + 24, r.w, r.h - 34};
    canvas_fill(&a->canvas, box.x, box.y, box.w, box.h, a->colors->border);
    canvas_fill(&a->canvas, box.x + 1, box.y + 1, box.w - 2, box.h - 2, a->colors->field);
    for (int i = 1; i < 4; i++) {
        canvas_fill(&a->canvas, box.x + 1, box.y + box.h * i / 4, box.w - 2, 1,
                    canvas_mix(a->colors->field, a->colors->border, 130));
    }
    const unsigned int area = canvas_mix(a->colors->field, a->colors->accent, 60);
    int was = -1;
    for (int x = 1; x < box.w - 1; x++) {
        const int i = x * HISTORY / box.w;
        if (i < HISTORY - history_count) {
            continue;
        }
        const int tall = (history[i] > top ? top : history[i]) * (box.h - 4) / top,
                  y = box.y + box.h - 2 - tall;
        const int from = was < 0 || was > y ? y : was, to = was > y ? was : y;
        canvas_fill(&a->canvas, box.x + x, y, 1, tall + 1, area);
        canvas_fill(&a->canvas, box.x + x, from, 1, to - from + 1, a->colors->accent);
        was = y;
    }
}

static void show_performance(struct app *a)
{
    const int h = (a->height - 56 - 26) / 3, w = a->width - 40;
    char value[64];
    const char *limit = value + sizeof value;
    app_add(app_number(value, (unsigned long)cpu_history[HISTORY - 1]), limit, " %");
    graph(a, (struct rectangle){20, 56, w, h}, "Processors", cpu_history, 100, value);
    char *at = app_number(value, (memory_total - memory_free) / 1024);
    at = app_add(at, limit, " of ");
    at = app_number(at, memory_total / 1024);
    app_add(at, limit, " MiB");
    graph(a, (struct rectangle){20, 56 + h, w, h}, "Memory", memory_history, 100, value);
    int top = 10; /* the scale follows the traffic */
    for (int i = 0; i < HISTORY; i++) {
        top = net_history[i] > top ? net_history[i] : top;
    }
    app_add(app_number(value, (unsigned long)net_history[HISTORY - 1]), limit, " frames/s");
    graph(a, (struct rectangle){20, 56 + 2 * h, w, h}, "Network", net_history, top, value);
    for (int i = 0; i < cpu_count; i++) { /* each processor's load now */
        const int bar = w / cpu_count, x = 20 + i * bar;
        canvas_fill(&a->canvas, x, a->height - 20, bar - 4, 10, a->colors->field);
        canvas_fill(&a->canvas, x, a->height - 20, (bar - 4) * cpu_load[i] / 100, 10,
                    a->colors->accent);
    }
}

static void end_chosen(struct app *a)
{
    char id[24];
    static const char *const answers[] = {"End task", "Cancel"};
    if (chosen < 0 || app_question(a, "End this task?", "What it has not saved is lost.", NULL,
                                   answers, 2) != 0) {
        return;
    }
    app_number(id, (unsigned long)chosen);
    window_ask(a->window, "end ", id);
    ending = chosen;
}

static void show_tasks(struct app *a)
{
    const struct rectangle list = {0, 82, a->width, a->height - 82 - 52};
    const int row = 26, rows = list.h / row;
    const int name = 20, id = a->width - 330, state = a->width - 240, load = a->width - 110;
    app_text(a, app_small, name, 58, 100, "Name", a->colors->dim);
    app_text(a, app_small, id, 58, 60, "ID", a->colors->dim);
    app_text(a, app_small, state, 58, 80, "State", a->colors->dim);
    app_text(a, app_small, load, 58, 80, "Processor", a->colors->dim);
    int at = -1;
    for (int i = 0; i < task_count; i++) {
        at = tasks[i].id == chosen ? i : at;
    }
    if ((a->key == KEY_CODE_DOWN || a->key == KEY_CODE_UP) && task_count > 0) {
        at += a->key == KEY_CODE_DOWN ? 1 : -1;
        at = at < 0 ? 0 : at >= task_count ? task_count - 1 : at;
        chosen = tasks[at].id;
        scroll.first = at < scroll.first           ? at
                       : at >= scroll.first + rows ? at - rows + 1
                                                   : scroll.first;
    }
    app_scroll(a, &scroll, list, task_count, rows);
    for (int i = scroll.first; i < task_count && i < scroll.first + rows; i++) {
        const struct task *t = &tasks[i];
        const struct rectangle r = {8, list.y + (i - scroll.first) * row, a->width - 28, row};
        const int over = app_over(a, r);
        if (over && a->pressed) {
            chosen = t->id;
            message[0] = '\0';
        }
        if (t->id == chosen || over) {
            canvas_round(&a->canvas, r, 4, t->id == chosen ? a->colors->chosen : a->colors->hover,
                         255);
        }
        char value[24];
        app_text(a, app_plain, name, r.y + 4, id - name - 10, t->name, a->colors->text);
        app_number(value, (unsigned long)t->id);
        app_text(a, app_plain, id, r.y + 4, 80, value, a->colors->dim);
        app_text(a, app_plain, state, r.y + 4, 100, t->state, a->colors->dim);
        char *end = app_number(value, (unsigned long)t->load / 10);
        end = app_add(end, value + sizeof value, ".");
        end = app_number(end, (unsigned long)t->load % 10);
        app_add(end, value + sizeof value, " %");
        app_text(a, app_plain, load, r.y + 4, 80, value, a->colors->text);
    }
    canvas_fill(&a->canvas, 0, a->height - 50, a->width, 50, a->colors->panel);
    app_text(a, app_plain, 20, a->height - 34, a->width - 160, message, a->colors->dim);
    const struct rectangle button = {a->width - 120, a->height - 42, 104, 34};
    if (app_button(a, button, "End task", chosen >= 0 ? APP_ACCENT : APP_BUTTON) ||
        a->key == KEY_CODE_DELETE) {
        end_chosen(a);
    }
}

static void page(struct app *a)
{
    if (a->tick) {
        look();
    }
    canvas_fill(&a->canvas, 0, 0, a->width, 48, a->colors->panel);
    if (app_button(a, (struct rectangle){12, 7, 100, 34}, "Processes",
                   performance ? APP_FLAT : APP_BUTTON)) {
        performance = 0;
    }
    if (app_button(a, (struct rectangle){118, 7, 116, 34}, "Performance",
                   performance ? APP_BUTTON : APP_FLAT)) {
        performance = 1;
    }
    if (a->key == '\t') {
        performance = !performance;
    }
    if (performance) {
        show_performance(a);
    } else {
        show_tasks(a);
    }
}

int main(int argc, char **argv)
{
    performance = argc > 1 && strcmp(argv[1], "monitor") == 0;
    look();
    return app_run(performance ? "Monitor" : "Task Manager", page);
}
