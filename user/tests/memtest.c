/*
 * user/tests/memtest.c - mmap and munmap under stress.
 *
 *   memtest         20 rounds: map 8 MiB, touch every page, check each was
 *                   zero and keeps what was written, unmap; a system call
 *                   writes into a page never touched; then no page is lost
 *                   (MemFree in /proc/meminfo is as before) and 16 regions
 *                   are the limit
 *   memtest after   touch a region after munmap: the program faults
 *   memtest limit   touch more than 32 MiB: the program faults
 *   memtest where   print where this run's stack and first region are
 *   memtest share   how much of the machine this user gets: memory,
 *                   programs, files in memory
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

static int idle(void)
{
    for (;;) {
        sleep_ms(1000);
    }
}

/* What one user may have: programs that each hold 30 MiB, programs in all,
 * and files in memory. Prints the counts; root's are the machine's. */
static int hold(void)
{
    volatile char *a = (volatile char *)mmap(30ul << 20);
    for (unsigned long at = 0; at < (30ul << 20); at += PAGE) {
        a[at] = 1;
    }
    print("+"); /* into share()'s pipe */
    return idle();
}

static int share_of_memory(void)
{
    static char *const hold_args[] = {"memtest", "hold", NULL};
    static char *const idle_args[] = {"memtest", "idle", NULL};
    static char block[65536];
    long children[24];
    int held = 0, started = 0, files = 0;
    for (int i = 0; i < 3; i++) {
        long fds[2];
        char mark;
        if (pipe(fds) < 0) {
            return fail("no pipe");
        }
        const struct spawn_io io = {environ, -1, fds[1]};
        children[i] = spawn_io("/bin/memtest", hold_args, &io);
        close(fds[1]);
        held += children[i] > 0 && read(fds[0], &mark, 1) == 1;
        close(fds[0]);
    }
    for (int i = 0; i < 3; i++) {
        if (children[i] > 0) {
            kill(children[i]);
            wait_program(children[i]);
        }
    }
    while (started < 24 && (children[started] = spawn_program("/bin/memtest", idle_args)) > 0) {
        started++;
    }
    for (int i = 0; i < started; i++) {
        kill(children[i]);
        wait_program(children[i]);
    }
    char name[] = "/tmp/share-a";
    for (; files < 26; files++) {
        name[sizeof name - 2] = (char)('a' + files);
        long wrote = 0;
        for (int i = 0; i < 16 && wrote >= 0; i++) {
            wrote = append_file(name, block, sizeof block);
        }
        if (wrote < 0) {
            remove(name);
            break;
        }
    }
    for (int i = 0; i < files; i++) {
        name[sizeof name - 2] = (char)('a' + i);
        remove(name);
    }
    /* Files of 1 MiB made by a seek and one byte: the gap counts too. */
    int gaps = 0;
    for (int i = 0; i < 26; i++) {
        name[sizeof name - 2] = (char)('a' + i);
        const long fd = open(name, OPEN_WRITE);
        gaps += seek(fd, (1ul << 20) - 1) >= 0 && write_at(fd, "x", 1) == 1;
        close(fd);
    }
    for (int i = 0; i < 26; i++) {
        name[sizeof name - 2] = (char)('a' + i);
        remove(name);
    }
    print("memtest: ");
    print_number((unsigned long)gaps);
    print(" of 26 files with a gap of 1 MiB written\n");
    print("memtest: ");
    print_number((unsigned long)held);
    print(" of 3 programs held 30 MiB, ");
    print_number((unsigned long)started);
    print(" of 24 started, ");
    print_number((unsigned long)files);
    print(" of 26 files of 1 MiB written\n");
    return 0;
}

/* Leave more holes in the kernel's address space than it has room to list:
 * files that each fill one chunk of its heap, and every other one removed. */
#define SHARED_SIZE (1ul << 20)

/* The program shared_memory() starts. The region's first byte says what to do. */
static int sharing(void)
{
    unsigned long length;
    const long address = shared(&length);
    if (address < 0) {
        return 3; /* it was given none */
    }
    volatile char *bytes = (volatile char *)address;
    if (length != SHARED_SIZE || bytes[SHARED_SIZE / 2] != 7) {
        return 4;
    }
    if (bytes[0] == 'f') {
        *(volatile char *)8 = 1; /* faults, with the region */
    }
    if (bytes[0] == 'l') {
        sleep_ms(100); /* its only owner by now */
        return bytes[SHARED_SIZE / 2] == 7 ? 0 : 5;
    }
    bytes[SHARED_SIZE - 1] = 9;
    return munmap((void *)address, length) == 0 && shared(&length) == ERR_ARGUMENTS ? 0 : 6;
}

static long start_sharing(char *region)
{
    char *const args[] = {"memtest", "sharing", NULL};
    const struct spawn_share s = {{NULL, -1, -1}, region};
    return spawn_shared("/bin/memtest", args, &s);
}

/* Shared memory: seen by both, by nobody else, there until the last has gone,
 * and then freed, however they end. */
static int shared_memory(void)
{
    char *const args[] = {"memtest", "sharing", NULL};
    char *private = (char *)mmap(SHARED_SIZE);
    if (share(0) != ERR_ARGUMENTS || share((8ul << 20) + 1) != ERR_ARGUMENTS ||
        start_sharing(private) != ERR_ARGUMENTS || start_sharing(NULL) != ERR_ARGUMENTS) {
        return fail("a region that is none was shared");
    }
    long before = 0;
    for (int round = 0; round < 24; round++) {
        if (round == 3) {
            before = mem_free(); /* the kernel's heap has grown by now */
        }
        char *region = (char *)share(SHARED_SIZE);
        if ((long)region < 0) {
            return fail("no shared region");
        }
        /* A start that fails with the region in place already: the strings fit,
         * the pointers to them do not. */
        static char filler[3050];
        for (size_t i = 0; i + 1 < sizeof filler; i++) {
            filler[i] = 'x';
        }
        char *const too_long[] = {"memtest", filler, NULL};
        const struct spawn_share s = {{NULL, -1, -1}, region};
        if (spawn_shared("/bin/memtest", too_long, &s) != ERR_CANNOT_RUN) {
            return fail("a program with too long arguments started");
        }
        region[0] = "nfl"[round % 3];
        region[SHARED_SIZE / 2] = 7;
        const long id = start_sharing(region);
        if (region[0] == 'l') {
            munmap(region, SHARED_SIZE);
            if (wait_program(id) != 0) {
                return fail("the region went with the program that made it");
            }
            continue;
        }
        const long status = wait_program(id);
        if (region[0] == 'n' ? status != 0 || region[SHARED_SIZE - 1] != 9 : status != 139) {
            return fail("a program did not see the region");
        }
        munmap(region, SHARED_SIZE);
    }
    if (wait_program(spawn_program("/bin/memtest", args)) != 3) {
        return fail("a program has a region it was not given");
    }
    if (mem_free() + 1024 < before) {
        return fail("shared memory was not freed");
    }
    print("memtest: shared memory: seen by both, kept for the last, then freed\n");
    return 0;
}

static int holes(void)
{
    enum { FILES = 700, CHUNK_FILLED = 65488 };
    char name[] = "/tmp/hole-000";
    int made = 0;
    for (int pass = 0; pass < 3; pass++) { /* make all, remove the even, the odd */
        for (int i = pass == 2; i < FILES; i += pass == 0 ? 1 : 2) {
            name[sizeof name - 4] = (char)('0' + i / 100);
            name[sizeof name - 3] = (char)('0' + i / 10 % 10);
            name[sizeof name - 2] = (char)('0' + i % 10);
            if (pass > 0) {
                remove(name);
                continue;
            }
            const long fd = open(name, OPEN_WRITE);
            made += seek(fd, CHUNK_FILLED - 1) >= 0 && write_at(fd, "x", 1) == 1;
            close(fd);
        }
    }
    print("memtest: ");
    print_number((unsigned long)made);
    print(" files made, every other one removed, then the rest\n");
    return 0;
}

/* A user's half of the disk (the test's has 62 MiB): one file of 16 MiB in
 * the working directory fits and a second does not, until the first goes. */
static int disk_fill(void)
{
    static char some[256 * 1024]; /* not const: that would be in the file */
    unsigned long quarters = 0;
    while (append_file("fill", some, sizeof some) >= 0) {
        quarters++;
    }
    const long more = append_file("fill-2", some, sizeof some);
    remove("fill");
    print("memtest: the disk took ");
    print_number(quarters / 4);
    print(more < 0 && append_file("fill-2", some, sizeof some) >= 0
              ? " MiB, and more when they were gone\n"
              : " MiB: WRONG\n");
    remove("fill-2");
    return 0;
}

static int disk_share(void)
{
    static const char *const names[] = {"share-a", "share-b", "share-b"};
    long wrote[3];
    for (int i = 0; i < 3; i++) {
        if (i == 2) {
            remove(names[0]);
        }
        const long fd = open(names[i], OPEN_WRITE);
        seek(fd, i == 2 ? 1ul << 20 : (16ul << 20) - 1);
        wrote[i] = write_at(fd, "x", 1);
        close(fd);
    }
    remove(names[1]);
    print(wrote[0] == 1 && wrote[1] < 0 && wrote[2] == 1
              ? "memtest: the disk is shared: a second file of 16 MiB was refused\n"
              : "memtest: the disk is NOT shared\n");
    return 0;
}

/* UDP ports: programs hold at most 8, each once, never the DHCP client's,
 * and closing gives a port back. */
static int udp_ports(void)
{
    long fds[8];
    for (int i = 0; i < 8; i++) {
        fds[i] = udp_open(i == 0 ? 5555 : 0);
        if (fds[i] < 0) {
            print_error("memtest", "udp_open", fds[i]);
            return 1;
        }
    }
    const int ninth = udp_open(0) < 0;
    close(fds[7]);
    const int dhcp = udp_open(68) < 0;
    const int twice = udp_open(5555) < 0;
    const int shared = dup(fds[0]) < 0;
    close(fds[0]);
    const int again = udp_open(5555) >= 0;
    const int whole = ninth && dhcp && twice && shared && again;
    print(whole ? "memtest: UDP ports are limited and exclusive\n" : "memtest: UDP ports FAILED\n");
    return !whole;
}

/* Fill the machine's memory with 30 MiB programs, then start as many more
 * as will: each may fail or be ended, but the kernel goes on. Root only. */
static int exhaust(void)
{
    static char *const hold_args[] = {"memtest", "hold", NULL};
    static char *const idle_args[] = {"memtest", "idle", NULL};
    const struct spawn_io quiet = {environ, -1, open("/dev/null", OPEN_WRITE)};
    long children[48];
    const long before = mem_free();
    long least = before;
    for (int i = 0; i < 48; i++) {
        children[i] = spawn_io("/bin/memtest", i % 4 != 3 ? hold_args : idle_args, &quiet);
        sleep_ms(50);
        const long now = mem_free();
        least = now < least ? now : least;
    }
    for (int i = 0; i < 48; i++) {
        if (children[i] > 0) {
            kill(children[i]);
            wait_program(children[i]);
        }
    }
    close(quiet.out_fd);
    print("memtest: the least memory free was ");
    print_number((unsigned long)least);
    print(" kB\n");
    char *const hello[] = {"memtest", "where", NULL};
    const long id = spawn_program("/bin/memtest", hello);
    print(id > 0 && wait_program(id) == 0 ? "memtest: and the machine still works\n"
                                          : "memtest: no program starts any more\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "exhaust") == 0) {
        return exhaust();
    }
    if (argc == 2 && strcmp(argv[1], "disk") == 0) {
        return disk_share();
    }
    if (argc == 2 && strcmp(argv[1], "fill") == 0) {
        return disk_fill();
    }
    if (argc == 2 && strcmp(argv[1], "shared") == 0) {
        return shared_memory();
    }
    if (argc == 2 && strcmp(argv[1], "sharing") == 0) {
        return sharing();
    }
    if (argc == 2 && strcmp(argv[1], "holes") == 0) {
        return holes();
    }
    if (argc > 1 && strcmp(argv[1], "udp") == 0) {
        return udp_ports();
    }
    if (argc == 2 && strcmp(argv[1], "hold") == 0) {
        return hold();
    }
    if (argc == 2 && strcmp(argv[1], "idle") == 0) {
        return idle();
    }
    if (argc == 2 && strcmp(argv[1], "share") == 0) {
        return share_of_memory();
    }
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
