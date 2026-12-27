/*
 * user/games/life.c - Conway's Game of Life, animated: cells live on with two or
 * three neighbours, and are born with exactly three. Starts from a random
 * field (or a glider gun with "life gun"); space pauses, r reseeds, q
 * quits. The field wraps around at its edges.
 */
#include "aureon.h"

#define MAX_WIDTH  100
#define MAX_HEIGHT 40

static unsigned char cells[2][MAX_HEIGHT][MAX_WIDTH];
static unsigned int width, height, now;
static unsigned long seed;

static unsigned int random_bit(void)
{
    seed = seed * 6364136223846793005ul + 1442695040888963407ul;
    return (unsigned int)(seed >> 62) == 0; /* one in four */
}

static void seed_random(void)
{
    for (unsigned int y = 0; y < height; y++) {
        for (unsigned int x = 0; x < width; x++) {
            cells[now][y][x] = (unsigned char)random_bit();
        }
    }
}

/* Gosper's glider gun, which fires a glider every 30 generations. */
static void seed_gun(void)
{
    static const char *const gun[] = {
        "                        O           ", "                      O O           ",
        "            OO      OO            OO", "           O   O    OO            OO",
        "OO        O     O   OO              ", "OO        O   O OO    O O           ",
        "          O     O       O           ", "           O   O                    ",
        "            OO                      ",
    };
    for (unsigned int y = 0; y < height; y++) {
        for (unsigned int x = 0; x < width; x++) {
            cells[now][y][x] = 0;
        }
    }
    for (unsigned int y = 0; y < 9 && y + 1 < height; y++) {
        for (unsigned int x = 0; gun[y][x] != '\0' && x + 1 < width; x++) {
            cells[now][y + 1][x + 1] = gun[y][x] == 'O';
        }
    }
}

static unsigned int neighbours(unsigned int x, unsigned int y)
{
    unsigned int n = 0;
    for (unsigned int dy = 0; dy < 3; dy++) {
        for (unsigned int dx = 0; dx < 3; dx++) {
            if (dx != 1 || dy != 1) {
                n += cells[now][(y + height + dy - 1) % height][(x + width + dx - 1) % width];
            }
        }
    }
    return n;
}

/* The next generation; the cells that changed are drawn again. */
static unsigned long step(void)
{
    const unsigned int next = 1 - now;
    unsigned long alive = 0;
    for (unsigned int y = 0; y < height; y++) {
        for (unsigned int x = 0; x < width; x++) {
            const unsigned int n = neighbours(x, y);
            const unsigned char live = n == 3 || (n == 2 && cells[now][y][x]);
            cells[next][y][x] = live;
            alive += live;
        }
    }
    for (unsigned int y = 0; y < height; y++) {
        for (unsigned int x = 0; x < width; x++) {
            if (cells[next][y][x] != cells[now][y][x]) {
                move_cursor(x, y);
                print_char(cells[next][y][x] ? 'O' : ' ');
            }
        }
    }
    now = next;
    return alive;
}

static void draw_all(void)
{
    clear_screen();
    for (unsigned int y = 0; y < height; y++) {
        for (unsigned int x = 0; x < width; x++) {
            if (cells[now][y][x]) {
                move_cursor(x, y);
                print_char('O');
            }
        }
    }
}

static int same(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

int main(int argc, char **argv)
{
    unsigned int columns, rows;
    screen_size(&columns, &rows);
    width = columns < MAX_WIDTH ? columns : MAX_WIDTH;
    height = rows - 2 < MAX_HEIGHT ? rows - 2 : MAX_HEIGHT;
    seed = time_ms() * 2654435761ul + 7;
    const int gun = argc > 1 && same(argv[1], "gun");
    if (gun) {
        seed_gun();
    } else {
        seed_random();
    }
    draw_all();
    unsigned long generation = 0, alive = 0;
    int paused = 0;
    for (;;) {
        const int key = poll_key();
        if (key == 'q' || key == 27) {
            break;
        }
        if (key == ' ') {
            paused = !paused;
        } else if (key == 'r') {
            seed_random();
            draw_all();
            generation = 0;
        }
        if (!paused) {
            alive = step();
            generation++;
            move_cursor(0, height);
            print("generation ");
            print_number(generation);
            print(", ");
            print_number(alive);
            print(" alive   space pauses, r reseeds, q quits ");
        }
        sleep_ms(80);
    }
    print("\n");
    clear_screen();
    print("life: ");
    print_number(generation);
    print(generation == 1 ? " generation\n" : " generations\n");
    return 0;
}
