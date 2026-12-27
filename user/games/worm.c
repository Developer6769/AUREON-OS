/*
 * user/games/worm.c - A game: steer a growing worm to the food with the arrow
 * keys (or WASD) without hitting the walls or itself. q quits.
 *
 * Draws with the screen system calls, one cell at a time: only what
 * changes each step is redrawn.
 */
#include "aureon.h"

#define MAX_WIDTH  60
#define MAX_HEIGHT 20
#define MIN_WIDTH  10
#define MIN_HEIGHT 5
#define MAX_LENGTH (MAX_WIDTH * MAX_HEIGHT)

struct point {
    int x, y;
};

static unsigned int width, height; /* the field inside the walls */
static unsigned char occupied[MAX_HEIGHT][MAX_WIDTH];
static struct point body[MAX_LENGTH]; /* a ring: body[tail .. head] */
static unsigned int head, tail, length;
static unsigned long seed;

static unsigned int random_below(unsigned int limit)
{
    seed = seed * 6364136223846793005ul + 1442695040888963407ul;
    return (unsigned int)((seed >> 33) % limit);
}

/* A cell of the field (walls at -1 and width/height). */
static void put(int x, int y, char c)
{
    move_cursor((unsigned int)(x + 1), (unsigned int)(y + 1));
    write(&c, 1);
}

static void draw_walls(void)
{
    for (int x = -1; x <= (int)width; x++) {
        put(x, -1, '#');
        put(x, (int)height, '#');
    }
    for (int y = 0; y < (int)height; y++) {
        put(-1, y, '#');
        put((int)width, y, '#');
    }
}

static void show_score(unsigned long score)
{
    move_cursor(0, height + 2);
    print("score ");
    print_number(score);
    print("   arrows or WASD steer, q quits ");
}

static struct point place_food(void)
{
    struct point food;
    do {
        food.x = (int)random_below(width);
        food.y = (int)random_below(height);
    } while (occupied[food.y][food.x]);
    put(food.x, food.y, '*');
    return food;
}

int main(void)
{
    unsigned int columns, rows;
    screen_size(&columns, &rows);
    /* Room for the walls, the status lines and a worm with space to move;
     * also keeps random_below() from dividing by zero. */
    if (columns < 2 + MIN_WIDTH || rows < 4 + MIN_HEIGHT) {
        print("worm: the screen is too small\n");
        return 1;
    }
    width = columns - 2 < MAX_WIDTH ? columns - 2 : MAX_WIDTH;
    height = rows - 4 < MAX_HEIGHT ? rows - 4 : MAX_HEIGHT;
    seed = time_ms() * 2654435761ul + 1;

    clear_screen();
    draw_walls();
    length = 3;
    tail = 0;
    head = length - 1;
    for (unsigned int i = 0; i < length; i++) {
        body[i] = (struct point){(int)(width / 2 - 2 + i), (int)(height / 2)};
        occupied[body[i].y][body[i].x] = 1;
        put(body[i].x, body[i].y, i == head ? '@' : 'o');
    }
    struct point food = place_food();
    int dx = 1, dy = 0;
    unsigned long score = 0;
    int quit = 0;
    show_score(score);

    for (;;) {
        /* Every key typed since the last step; the last turn wins. */
        for (int key = poll_key(); key >= 0; key = poll_key()) {
            int nx = dx, ny = dy;
            if (key == KEY_UP || key == 'w') {
                nx = 0, ny = -1;
            } else if (key == KEY_DOWN || key == 's') {
                nx = 0, ny = 1;
            } else if (key == KEY_LEFT || key == 'a') {
                nx = -1, ny = 0;
            } else if (key == KEY_RIGHT || key == 'd') {
                nx = 1, ny = 0;
            } else if (key == 'q' || key == 27) {
                quit = 1;
            }
            if (nx != -dx || ny != -dy) { /* no turning back into itself */
                dx = nx, dy = ny;
            }
        }
        if (quit) {
            break;
        }
        const struct point next = {body[head].x + dx, body[head].y + dy};
        const int eats = next.x == food.x && next.y == food.y;
        if (next.x < 0 || next.y < 0 || next.x >= (int)width || next.y >= (int)height) {
            break;
        }
        if (!eats) { /* the tail moves on first, so following it is fine */
            occupied[body[tail].y][body[tail].x] = 0;
            put(body[tail].x, body[tail].y, ' ');
            tail = (tail + 1) % MAX_LENGTH;
            length--;
        }
        if (occupied[next.y][next.x]) {
            break;
        }
        put(body[head].x, body[head].y, 'o');
        head = (head + 1) % MAX_LENGTH;
        body[head] = next;
        occupied[next.y][next.x] = 1;
        length++;
        put(next.x, next.y, '@');
        if (eats) {
            score += 10;
            show_score(score);
            if (length == width * height) {
                break; /* nowhere left for food: a win */
            }
            food = place_food();
        }
        /* Faster as it grows. */
        const unsigned long delay = 150 - (score > 900 ? 90 : score / 10);
        sleep_ms(delay);
    }
    print("\n");
    clear_screen();
    print(quit ? "worm: quit, score " : "worm: game over, score ");
    print_number(score);
    print("\n");
    return 0;
}
