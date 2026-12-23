/*
 * user/memtest.c - mmap and munmap under stress.
 *
 *   memtest         20 rounds: map 8 MiB, touch every page, check each was
 *                   zero and keeps what was written, unmap; a system call
 *                   writes into a page never touched; then no page is lost
 *                   (MemFree in /proc/meminfo is as before) and 16 regions
 *                   are the limit
 *   memtest after   touch a region after munmap: the program faults
 *   memtest limit   touch more than 32 MiB: the program faults
 *   memtest where   print where this run's stack and first region are
 *   memtest aslr    run "memtest where" twice: the places must differ
 */
#include "aureon.h"

#define ROUND_BYTES (8ul << 20)
#define ROUNDS      20
#define PAGE        4096ul

/* MemFree from /proc/meminfo, in kB; -1 if it cannot be read. */
static long mem_free(void)
{
    char text[512];
    const long got = read_file("/proc/meminfo", text, sizeof text - 1);
    if (got < 0) {
        return -1;
    }
    text[got] = '\0';
    for (char *line = text; *line != '\0';) {
        if (strncmp(line, "MemFree:", 8) == 0) {
            const char *digits = line + 8;
            while (*digits == ' ') {
                digits++;
            }
            long value = 0;
            for (; *digits >= '0' && *digits <= '9'; digits++) {
                value = value * 10 + (*digits - '0');
            }
            return value; /* the " kB" after it is left */
        }
        while (*line != '\0' && *line++ != '\n') {
        }
    }
    return -1;
}

static int fail(const char *what)
{
    print("memtest: FAILED: ");
    print(what);
    print("\n");
    return 1;
}

/* One round: every page zero at first, then it keeps its own pattern. */
static int round_trip(unsigned long round)
{
    const long address = mmap(ROUND_BYTES);
    if (address < 0) {
        return fail("mmap");
    }
    unsigned long *words = (unsigned long *)address;
    const unsigned long per_page = PAGE / sizeof *words;
    for (unsigned long page = 0; page < ROUND_BYTES / PAGE; page++) {
        unsigned long *w = words + page * per_page;
        if (w[0] != 0 || w[per_page - 1] != 0) {
            return fail("a new page was not zero");
        }
        w[0] = round << 32 | page;
        w[per_page - 1] = ~(round << 32 | page);
    }
    for (unsigned long page = 0; page < ROUND_BYTES / PAGE; page++) {
        const unsigned long *w = words + page * per_page;
        if (w[0] != (round << 32 | page) || w[per_page - 1] != ~(round << 32 | page)) {
            return fail("a page lost what was written");
        }
    }
    if (munmap((void *)address, ROUND_BYTES) != 0) {
        return fail("munmap");
    }
    return 0;
}

static int stress(void)
{
    if (round_trip(0) != 0) { /* the first round also makes page tables */
        return 1;
    }
    const long before = mem_free();
    for (unsigned long round = 1; round < ROUNDS; round++) {
        if (round_trip(round) != 0) {
            return 1;
        }
    }
    /* The kernel writes into a page this program never touched. */
    const long address = mmap(PAGE);
    if (address < 0 || read_file("/proc/version", (void *)address, 64) <= 0 ||
        strncmp((const char *)address, "AUREON", 6) != 0 || munmap((void *)address, PAGE) != 0) {
        return fail("a system call into an untouched page");
    }
    if (munmap((void *)address, PAGE) != ERR_ARGUMENTS) {
        return fail("a region was unmapped twice");
    }
    long regions[17];
    int made = 0;
    while (made < 17 && (regions[made] = mmap(PAGE)) > 0) {
        made++;
    }
    for (int i = 0; i < made; i++) {
        munmap((void *)regions[i], PAGE);
    }
    if (made != 16 || mmap(65ul << 20) != ERR_ARGUMENTS) {
        return fail("the limits");
    }
    const long after = mem_free();
    if (before < 0 || after != before) {
        print("memtest: MemFree ");
        print_number((unsigned long)before);
        print(" kB before, ");
        print_number((unsigned long)after);
        print(" kB after\n");
        return fail("pages were lost");
    }
    print("memtest: 20 rounds of 8 MiB zeroed, kept and freed; no page lost; 16 regions\n");
    return 0;
}

static int where(void)
{
    int local = 0;
    print("code ");
    print_number((unsigned long)&where);
    print(" stack ");
    print_number((unsigned long)&local);
    print(" mmap ");
    print_number((unsigned long)mmap(PAGE));
    print("\n");
    return local;
}

/* What "memtest where" prints, through a pipe. */
static int run_where(char *out, size_t size)
{
    static char *const argv[] = {"memtest", "where", NULL};
    long fds[2];
    if (pipe(fds) < 0) {
        return -1;
    }
    const struct spawn_io io = {environ, -1, fds[1]};
    const long id = spawn_io("/bin/memtest", argv, &io);
    close(fds[1]);
    size_t n = 0;
    long got;
    while (id > 0 && n + 1 < size && (got = read(fds[0], out + n, size - 1 - n)) > 0) {
        n += (size_t)got;
    }
    close(fds[0]);
    out[n] = '\0';
    return id > 0 && wait_program(id) == 0 && n > 0 ? 0 : -1;
}

static int aslr(void)
{
    char first[96], second[96];
    if (run_where(first, sizeof first) != 0 || run_where(second, sizeof second) != 0) {
        return fail("cannot run memtest where");
    }
    /* "code N stack N mmap N": every number must differ. */
    const char *a = first, *b = second;
    for (int word = 0; word < 6; word++) {
        int same = 1;
        while (*a != ' ' && *a != '\n' && *a != '\0') {
            same = same && *a == *b;
            a++;
            b += *b != ' ' && *b != '\n' && *b != '\0';
        }
        while (*b != ' ' && *b != '\n' && *b != '\0') {
            same = 0;
            b++;
        }
        if (*a == '\0' || *b == '\0' || same != (word % 2 == 0)) {
            return fail("two runs had the same code, stack or mmap address");
        }
        a++;
        b++;
    }
    print("memtest: the code, stack and mmap addresses differ between runs\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "where") == 0) {
        return where();
    }
    if (argc == 2 && strcmp(argv[1], "aslr") == 0) {
        return aslr();
    }
    if (argc == 2 && strcmp(argv[1], "after") == 0) {
        const long address = mmap(PAGE);
        *(volatile char *)address = 1;
        munmap((void *)address, PAGE);
        *(volatile char *)address = 2; /* faults: the region is gone */
        return fail("a write after munmap did not fault");
    }
    if (argc == 2 && strcmp(argv[1], "limit") == 0) {
        volatile char *a = (volatile char *)mmap(40ul << 20);
        for (unsigned long at = 0; at < (40ul << 20); at += PAGE) {
            a[at] = 1; /* faults past 32 MiB */
        }
        return fail("more than 32 MiB were given");
    }
    return stress();
}
