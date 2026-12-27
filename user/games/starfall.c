/*
 * user/games/starfall.c - An arcade game: steer your ship along the bottom of a
 * falling field. Catch the yellow stars (+) for points, dodge the red rocks
 * (@): each hit costs a life, three and it is over. Every 10 stars the
 * field falls faster. A blue shield (S) takes the next hit for you. The
 * best score is kept in /home/starfall.best.
 *
 * Keys: a/d or the arrow keys move, p pauses, q quits.
 */
#include "aureon.h"

#define FIELD_WIDTH 40
#define MAX_OBJECTS 48
#define BEST_NAME   "/starfall.best" /* in the home directory */

#define RED    "\x1b[91m"
#define YELLOW "\x1b[93m"
#define BLUE   "\x1b[94m"
#define CYAN   "\x1b[96m"
#define GREEN  "\x1b[92m"
#define GRAY   "\x1b[90m"
#define WHITE  "\x1b[97m"
#define RESET  "\x1b[0m"

enum kind { NONE, STAR, ROCK, SHIELD };

struct object {
    enum kind kind;
    unsigned int x, y;
};

static struct object objects[MAX_OBJECTS];
static unsigned int left, top, height; /* the field on screen */
static unsigned int ship;              /* the ship's column in the field */
static unsigned long seed;

static unsigned long random_below(unsigned long n)
{
    seed = seed * 6364136223846793005ul + 1442695040888963407ul;
    return (seed >> 33) % n;
}

static void put_at(unsigned int x, unsigned int y, const char *color, char c)
{
    move_cursor(left + 1 + x, top + y);
    print(color);
    print_char(c);
    print(RESET);
}

static void draw_object(const struct object *o)
{
    if (o->kind == STAR) {
        put_at(o->x, o->y, YELLOW, '+');
    } else if (o->kind == ROCK) {
        put_at(o->x, o->y, RED, '@');
    } else if (o->kind == SHIELD) {
        put_at(o->x, o->y, BLUE, 'S');
    }
}

static void draw_ship(int shielded)
{
    put_at(ship, height - 1, shielded ? CYAN : GREEN, 'A');
}

static void draw_frame(void)
{
    clear_screen();
    for (unsigned int y = 0; y < height; y++) {
        move_cursor(left, top + y);
        print(GRAY "|" RESET);
        move_cursor(left + FIELD_WIDTH + 1, top + y);
        print(GRAY "|" RESET);
    }
    move_cursor(left, top + height);
    print(GRAY "+");
    for (unsigned int x = 0; x < FIELD_WIDTH; x++) {
        print_char('-');
    }
    print("+" RESET);
}

static void draw_status(unsigned long score, unsigned long best, unsigned int lives,
                        unsigned int level, int shielded, int paused)
{
    move_cursor(left, top + height + 1);
    print(WHITE "STARFALL" RESET "  score " YELLOW);
    print_number(score);
    print(RESET "  best ");
    print_number(best);
    print("  level ");
    print_number(level);
    print("  lives " RED);
    for (unsigned int i = 0; i < 3; i++) {
        print_char(i < lives ? 'A' : ' ');
    }
    print(RESET);
    print(shielded ? CYAN "  shield" RESET : "        ");
    print(paused ? "  paused " : "         ");
}

static unsigned long read_best(void)
{
    char text[24];
    char path[256];
    const long size = read_file(home_path(BEST_NAME, path, sizeof path), text, sizeof text - 1);
    unsigned long best = 0;
    for (long i = 0; i < size && text[i] >= '0' && text[i] <= '9'; i++) {
        best = best * 10 + (unsigned long)(text[i] - '0');
    }
    return best;
}

static void write_best(unsigned long best)
{
    char text[24];
    size_t length = 0;
    char digits[24];
    size_t count = 0;
    do {
        digits[count++] = (char)('0' + best % 10);
        best /= 10;
    } while (best != 0);
    while (count > 0) {
        text[length++] = digits[--count];
    }
    text[length++] = '\n';
    char path[256];
    write_file(home_path(BEST_NAME, path, sizeof path), text, length);
}

/* A new object at the top, now and then. */
static void spawn(unsigned int level)
{
    if (random_below(100) >= 30 + level * 5) {
        return;
    }
    for (unsigned int i = 0; i < MAX_OBJECTS; i++) {
        if (objects[i].kind == NONE) {
            const unsigned long roll = random_below(100);
            objects[i].kind = roll < 3 ? SHIELD : roll < 45 ? STAR : ROCK;
            objects[i].x = (unsigned int)random_below(FIELD_WIDTH);
            objects[i].y = 0;
            draw_object(&objects[i]);
            return;
        }
    }
}

int main(void)
{
    unsigned int columns, rows;
    screen_size(&columns, &rows);
    if (columns < FIELD_WIDTH + 2 || rows < 12) {
        print("starfall: the screen is too small\n");
        return 1;
    }
    height = rows - 4 < 24 ? rows - 4 : 24;
    left = (columns - FIELD_WIDTH - 2) / 2;
    top = (rows - height - 2) / 2;
    ship = FIELD_WIDTH / 2;
    seed = time_ms() * 2654435761ul + 99;

    unsigned long score = 0, best = read_best(), stars = 0;
    unsigned int lives = 3, level = 1;
    int shielded = 0, paused = 0, quit = 0;
    draw_frame();
    draw_ship(shielded);
    draw_status(score, best, lives, level, shielded, paused);

    unsigned long next_fall = time_ms();
    while (lives > 0 && !quit) {
        for (int key = poll_key(); key >= 0; key = poll_key()) {
            const unsigned int old = ship;
            if (key == 'q' || key == 27) {
                quit = 1;
            } else if (key == 'p' || key == ' ') {
                paused = !paused;
                draw_status(score, best, lives, level, shielded, paused);
            } else if (!paused && (key == KEY_LEFT || key == 'a') && ship > 0) {
                ship--;
            } else if (!paused && (key == KEY_RIGHT || key == 'd') && ship + 1 < FIELD_WIDTH) {
                ship++;
            }
            if (ship != old) {
                put_at(old, height - 1, RESET, ' ');
                draw_ship(shielded);
            }
        }
        if (paused || quit || time_ms() < next_fall) {
            sleep_ms(10);
            continue;
        }
        next_fall = time_ms() + (level < 12 ? 160 - level * 10 : 40);

        /* Everything falls one row; what reaches the ship's row is caught
         * or hits, and what falls past the bottom is gone. */
        for (unsigned int i = 0; i < MAX_OBJECTS; i++) {
            struct object *o = &objects[i];
            if (o->kind == NONE) {
                continue;
            }
            put_at(o->x, o->y, RESET, ' ');
            o->y++;
            if (o->y == height - 1 && o->x == ship) {
                if (o->kind == STAR) {
                    score += 10 * level;
                    if (++stars % 10 == 0) {
                        level++;
                    }
                } else if (o->kind == SHIELD) {
                    shielded = 1;
                } else if (shielded) {
                    shielded = 0;
                } else {
                    lives--;
                }
                o->kind = NONE;
                draw_status(score, best > score ? best : score, lives, level, shielded, paused);
                draw_ship(shielded);
                continue;
            }
            if (o->y >= height) {
                o->kind = NONE;
                continue;
            }
            draw_object(o);
        }
        draw_ship(shielded);
        spawn(level);
    }

    const int new_best = score > best;
    if (new_best) {
        write_best(score);
    }
    clear_screen();
    print(quit ? "starfall: quit, score " : "starfall: game over, score ");
    print_number(score);
    print(new_best ? " (a new best!)\n" : "\n");
    return 0;
}
