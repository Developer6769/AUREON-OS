/*
 * lib/fs/fat.c - The FAT32 filesystem. See fat.h.
 *
 * On disk: the reserved sectors (boot sector, FSInfo, backups), then the
 * FATs (one 32-bit entry per cluster: the next cluster of a chain, 0 for
 * free, >= FAT_END for the end), then the clusters, numbered from 2.
 * A directory is a cluster chain of 32-byte entries; a long name is kept
 * in entries just before its short entry, 13 UCS-2 characters each, last
 * part first.
 */
#include "lib/fs/fat.h"

#include "lib/string.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ATTR_READ_ONLY 0x01
#define ATTR_VOLUME_ID 0x08
#define ATTR_DIRECTORY 0x10
#define ATTR_ARCHIVE   0x20
#define ATTR_LONG_NAME 0x0f

#define ENTRY_SIZE      32
#define ENTRY_FREE      0xe5
#define ENTRY_END       0x00
#define LFN_LAST        0x40
#define LFN_CHARS       13
#define LFN_MAX_ENTRIES 20

#define FAT_MASK 0x0fffffffu
#define FAT_END  0x0ffffff8u /* this and above: end of chain */
#define FAT_EOC  0x0fffffffu

#define MIN_CLUSTERS 65525u

/* 1980-01-01 00:00: FAT's first date, for every timestamp written. */
#define FAT_DATE 0x0021u
#define FAT_TIME 0x0000u

/* ---- Little-endian fields ---------------------------------------------- */

static uint32_t get16(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8;
}

static uint32_t get32(const uint8_t *p)
{
    return get16(p) | get16(p + 2) << 16;
}

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, v);
    put16(p + 2, v >> 16);
}

static void fill(void *to, uint8_t value, size_t size)
{
    uint8_t *t = to;
    for (size_t i = 0; i < size; i++) {
        t[i] = value;
    }
}

static void copy(void *to, const void *from, size_t size)
{
    memcpy(to, from, size);
}

static char upper(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

#define ZERO_BATCH 8 /* sectors fat_format() writes at once */

/* ---- Sectors, through the write-back cache -------------------------------- */

static enum fat_result write_back(struct fat_fs *fs, struct fat_cached_sector *s)
{
    if (s->valid && s->dirty) {
        if (!fs->device.write(fs->device.context, s->lba, 1, s->data)) {
            return FAT_IO_ERROR;
        }
        s->dirty = false;
        fs->unflushed = true;
    }
    return FAT_OK;
}

static bool flush_device(const struct fat_device *device)
{
    return device->flush == NULL || device->flush(device->context);
}

/* Write every changed sector, in order of address, and have the disk put
 * them on its medium: what is written next must not overtake them there. */
static enum fat_result flush(struct fat_fs *fs)
{
    for (;;) {
        struct fat_cached_sector *lowest = NULL;
        for (int i = 0; i < FAT_CACHE_SECTORS; i++) {
            struct fat_cached_sector *s = &fs->cached[i];
            if (s->valid && s->dirty && (lowest == NULL || s->lba < lowest->lba)) {
                lowest = s;
            }
        }
        if (lowest == NULL) {
            if (fs->unflushed && !flush_device(&fs->device)) {
                return FAT_IO_ERROR;
            }
            fs->unflushed = false;
            return FAT_OK;
        }
        const enum fat_result r = write_back(fs, lowest);
        if (r != FAT_OK) {
            return r;
        }
    }
}

/* Sectors one fat_read() request takes from the disk at most: well
 * under any device's limit (the block layer's is 65535). */
#define READ_RUN_MAX 256u

/* `count` whole sectors from `lba` straight into `out`, past the cache.
 * Changed cached sectors among them are written first, so the disk has
 * them; the cache's copies stay valid. */
static enum fat_result read_direct(struct fat_fs *fs, uint64_t lba, uint32_t count, uint8_t *out)
{
    if (lba >= fs->device.sectors || count > fs->device.sectors - lba) {
        return FAT_IO_ERROR;
    }
    for (int i = 0; i < FAT_CACHE_SECTORS; i++) {
        struct fat_cached_sector *s = &fs->cached[i];
        if (s->valid && s->lba >= lba && s->lba - lba < count) {
            const enum fat_result r = write_back(fs, s);
            if (r != FAT_OK) {
                return r;
            }
        }
    }
    return fs->device.read(fs->device.context, lba, count, out) ? FAT_OK : FAT_IO_ERROR;
}

/* Make sector `lba` the current one, reading it unless `fresh` (the
 * caller fills all of it). */
static enum fat_result get_sector(struct fat_fs *fs, uint64_t lba, bool fresh)
{
    if (lba >= fs->device.sectors) {
        return FAT_IO_ERROR;
    }
    struct fat_cached_sector *victim = &fs->cached[0];
    for (int i = 0; i < FAT_CACHE_SECTORS; i++) {
        struct fat_cached_sector *s = &fs->cached[i];
        if (s->valid && s->lba == lba) {
            s->last_used = ++fs->cache_clock;
            fs->current = s;
            fs->cache = s->data;
            return FAT_OK;
        }
        if (!s->valid || (victim->valid && s->last_used < victim->last_used)) {
            victim = s;
        }
    }
    const enum fat_result r = write_back(fs, victim);
    if (r != FAT_OK) {
        return r;
    }
    victim->valid = false;
    if (!fresh && !fs->device.read(fs->device.context, lba, 1, victim->data)) {
        return FAT_IO_ERROR;
    }
    victim->lba = lba;
    victim->valid = true;
    victim->dirty = false;
    victim->last_used = ++fs->cache_clock;
    fs->current = victim;
    fs->cache = victim->data;
    return FAT_OK;
}

static enum fat_result load(struct fat_fs *fs, uint64_t lba)
{
    return get_sector(fs, lba, false);
}

/* The current sector has changed: write it back later. */
static enum fat_result store(struct fat_fs *fs)
{
    fs->current->dirty = true;
    return FAT_OK;
}

/* ---- The FAT ------------------------------------------------------------ */

static bool valid_cluster(const struct fat_fs *fs, uint32_t cluster)
{
    return cluster >= 2 && cluster < fs->cluster_count + 2;
}

static uint64_t cluster_lba(const struct fat_fs *fs, uint32_t cluster)
{
    return fs->data_start + (uint64_t)(cluster - 2) * fs->sectors_per_cluster;
}

/* A byte of FAT copy `copy`, at `offset` bytes into it. */
static enum fat_result fat_byte(struct fat_fs *fs, uint32_t copy, uint64_t offset, uint8_t **byte)
{
    const uint64_t lba =
        fs->reserved_sectors + (uint64_t)copy * fs->fat_sectors + offset / FAT_SECTOR_SIZE;
    const enum fat_result r = load(fs, lba);
    if (r == FAT_OK) {
        *byte = fs->cache + offset % FAT_SECTOR_SIZE;
    }
    return r;
}

/* A cluster's FAT entry, as FAT32 would have it: ends of chains are
 * FAT_EOC whatever the type. */
static enum fat_result get_entry(struct fat_fs *fs, uint32_t cluster, uint32_t *value)
{
    uint8_t *p;
    enum fat_result r;
    /* A cluster from the disk may be anything: past the last one, its
     * entry would be read from outside the FAT. */
    if (!valid_cluster(fs, cluster)) {
        return FAT_CORRUPT;
    }
    if (fs->type == 32) {
        const uint64_t offset = (uint64_t)cluster * 4;
        r = fat_byte(fs, 0, offset, &p);
        if (r == FAT_OK) {
            *value = get32(p) & FAT_MASK;
        }
        return r;
    }
    if (fs->type == 16) {
        r = fat_byte(fs, 0, (uint64_t)cluster * 2, &p);
        if (r == FAT_OK) {
            *value = get16(p);
            *value = *value >= 0xfff8u ? FAT_EOC : *value;
        }
        return r;
    }
    /* FAT12: 12 bits at cluster * 1.5 bytes; the two bytes may lie in
     * different sectors. */
    const uint64_t offset = (uint64_t)cluster * 3 / 2;
    uint32_t low, high;
    r = fat_byte(fs, 0, offset, &p);
    if (r != FAT_OK) {
        return r;
    }
    low = *p;
    r = fat_byte(fs, 0, offset + 1, &p);
    if (r != FAT_OK) {
        return r;
    }
    high = *p;
    const uint32_t pair = low | high << 8;
    *value = cluster & 1 ? pair >> 4 : pair & 0xfffu;
    *value = *value >= 0xff8u ? FAT_EOC : *value;
    return FAT_OK;
}

/* Set a cluster's entry in every copy of the FAT. */
static enum fat_result set_entry(struct fat_fs *fs, uint32_t cluster, uint32_t value)
{
    if (!valid_cluster(fs, cluster)) {
        return FAT_CORRUPT; /* its entry would be written outside the FAT */
    }
    for (uint32_t i = 0; i < fs->fat_count; i++) {
        uint8_t *p;
        enum fat_result r;
        if (fs->type == 32) {
            r = fat_byte(fs, i, (uint64_t)cluster * 4, &p);
            if (r != FAT_OK) {
                return r;
            }
            put32(p, (get32(p) & ~FAT_MASK) | (value & FAT_MASK));
            store(fs);
        } else if (fs->type == 16) {
            r = fat_byte(fs, i, (uint64_t)cluster * 2, &p);
            if (r != FAT_OK) {
                return r;
            }
            put16(p, value >= FAT_END ? 0xffffu : value);
            store(fs);
        } else {
            const uint32_t v = value >= FAT_END ? 0xfffu : value & 0xfffu;
            const uint64_t offset = (uint64_t)cluster * 3 / 2;
            r = fat_byte(fs, i, offset, &p);
            if (r != FAT_OK) {
                return r;
            }
            *p = (uint8_t)(cluster & 1 ? (*p & 0x0fu) | (v << 4 & 0xf0u) : v & 0xffu);
            store(fs);
            r = fat_byte(fs, i, offset + 1, &p);
            if (r != FAT_OK) {
                return r;
            }
            *p = (uint8_t)(cluster & 1 ? v >> 4 : (*p & 0xf0u) | (v >> 8 & 0x0fu));
            store(fs);
        }
    }
    return FAT_OK;
}

/*
 * The "cleanly unmounted" bit in entry 1 of the FAT (FAT16: bit 15, FAT32:
 * bit 27; FAT12 has none). It is turned off before a change and back on
 * once the change is wholly on the disk, so a volume found with it off
 * was cut short in the middle of one.
 */
static uint32_t clean_bit(const struct fat_fs *fs)
{
    return fs->type == 32 ? 0x08000000u : fs->type == 16 ? 0x8000u : 0;
}

static enum fat_result read_clean(struct fat_fs *fs, bool *clean)
{
    *clean = true;
    if (clean_bit(fs) == 0) {
        return FAT_OK;
    }
    uint8_t *p;
    const enum fat_result r = fat_byte(fs, 0, fs->type == 32 ? 4 : 2, &p);
    if (r == FAT_OK) {
        *clean = ((fs->type == 32 ? get32(p) : get16(p)) & clean_bit(fs)) != 0;
    }
    return r;
}

/* Set the bit in every copy of the FAT, and write it at once. */
static enum fat_result write_clean(struct fat_fs *fs, bool clean)
{
    const uint32_t bit = clean_bit(fs);
    if (bit == 0) {
        return FAT_OK;
    }
    for (uint32_t i = 0; i < fs->fat_count; i++) {
        uint8_t *p;
        const enum fat_result r = fat_byte(fs, i, fs->type == 32 ? 4 : 2, &p);
        if (r != FAT_OK) {
            return r;
        }
        if (fs->type == 32) {
            put32(p, clean ? get32(p) | bit : get32(p) & ~bit);
        } else {
            put16(p, clean ? get16(p) | bit : get16(p) & ~bit);
        }
        store(fs);
    }
    return flush(fs);
}

/* The cluster after `cluster` in its chain; 0 at the end. */
static enum fat_result next_cluster(struct fat_fs *fs, uint32_t cluster, uint32_t *next)
{
    uint32_t value;
    const enum fat_result r = get_entry(fs, cluster, &value);
    if (r != FAT_OK) {
        return r;
    }
    if (value >= FAT_END) {
        *next = 0;
        return FAT_OK;
    }
    if (!valid_cluster(fs, value)) {
        return FAT_CORRUPT;
    }
    *next = value;
    return FAT_OK;
}

static enum fat_result zero_cluster(struct fat_fs *fs, uint32_t cluster)
{
    const uint64_t lba = cluster_lba(fs, cluster);
    for (uint32_t i = 0; i < fs->sectors_per_cluster; i++) {
        const enum fat_result r = get_sector(fs, lba + i, true);
        if (r != FAT_OK) {
            return r;
        }
        fill(fs->cache, 0, FAT_SECTOR_SIZE);
        store(fs);
    }
    return FAT_OK;
}

/* Take a free cluster, end its chain there, and link it after `previous`
 * (if not 0). Zeroed if `zero`. */
static enum fat_result alloc_cluster(struct fat_fs *fs, uint32_t previous, bool zero,
                                     uint32_t *cluster)
{
    for (uint32_t tried = 0; tried < fs->cluster_count; tried++) {
        uint32_t c = fs->next_free;
        if (!valid_cluster(fs, c)) {
            c = 2;
        }
        fs->next_free = c + 1;
        uint32_t value;
        enum fat_result r = get_entry(fs, c, &value);
        if (r != FAT_OK) {
            return r;
        }
        if (value != 0) {
            continue;
        }
        /* A directory's new cluster is zeroed on the disk before anything
         * links to it: a crash must never show its old bytes as entries.
         * (Writing to a free cluster changes nothing anyone can see.) */
        if (zero) {
            r = zero_cluster(fs, c);
            if (r == FAT_OK) {
                r = flush(fs);
            }
            if (r != FAT_OK) {
                return r;
            }
        }
        r = set_entry(fs, c, FAT_EOC);
        if (r == FAT_OK && previous != 0) {
            r = set_entry(fs, previous, c);
        }
        *cluster = c;
        return r;
    }
    return FAT_FULL;
}

static enum fat_result free_chain(struct fat_fs *fs, uint32_t cluster)
{
    for (uint32_t steps = 0; valid_cluster(fs, cluster) && steps <= fs->cluster_count; steps++) {
        uint32_t next;
        enum fat_result r = next_cluster(fs, cluster, &next);
        if (r == FAT_CORRUPT) {
            next = 0;
        } else if (r != FAT_OK) {
            return r;
        }
        r = set_entry(fs, cluster, 0);
        if (r != FAT_OK) {
            return r;
        }
        if (cluster < fs->next_free) {
            fs->next_free = cluster;
        }
        cluster = next;
    }
    return FAT_OK;
}

/* ---- Directory entries --------------------------------------------------- */

/* Where an entry is on disk. */
struct slot {
    uint64_t lba;
    uint32_t offset;
};

/* An entry found in a directory, with its long name if it has one. */
struct found {
    char name[FAT_NAME_MAX + 1];
    uint8_t short_name[11];
    uint8_t attributes;
    uint32_t cluster;
    uint32_t size;
    size_t slot_count; /* its long-name entries, then its short entry */
    struct slot slots[LFN_MAX_ENTRIES + 1];
};

/* A position in a directory's chain. */
struct cursor {
    uint32_t cluster;
    uint32_t index;  /* entry within the cluster */
    uint32_t passed; /* entries in the clusters before it */
};

#define DIRECTORY_ENTRIES_MAX 65536u /* a directory's most, by the FAT specification */

/* Entries in a directory's cluster, or in a FAT12/16 root. */
static uint32_t entries_per_cluster(const struct fat_fs *fs, uint32_t cluster)
{
    if (cluster == FAT_FIXED_ROOT) {
        return fs->root_entries;
    }
    return fs->sectors_per_cluster * (FAT_SECTOR_SIZE / ENTRY_SIZE);
}

static struct slot cursor_slot(const struct fat_fs *fs, const struct cursor *c)
{
    const uint32_t per_sector = FAT_SECTOR_SIZE / ENTRY_SIZE;
    const uint64_t first =
        c->cluster == FAT_FIXED_ROOT ? fs->root_start : cluster_lba(fs, c->cluster);
    return (struct slot){first + c->index / per_sector, (c->index % per_sector) * ENTRY_SIZE};
}

/* Step to the next entry; *end at the end of the chain (or of a fixed
 * root). */
static enum fat_result advance(struct fat_fs *fs, struct cursor *c, bool *end)
{
    *end = false;
    if (++c->index < entries_per_cluster(fs, c->cluster)) {
        return FAT_OK;
    }
    if (c->cluster == FAT_FIXED_ROOT) {
        *end = true;
        return FAT_OK;
    }
    uint32_t next;
    const enum fat_result r = next_cluster(fs, c->cluster, &next);
    if (r != FAT_OK) {
        return r;
    }
    if (next == 0) {
        *end = true;
        return FAT_OK;
    }
    c->passed += c->index;
    if (c->passed >= DIRECTORY_ENTRIES_MAX) {
        return FAT_CORRUPT; /* too long: its chain leads back into itself */
    }
    c->cluster = next;
    c->index = 0;
    return FAT_OK;
}

static uint8_t short_checksum(const uint8_t name[11])
{
    uint8_t sum = 0;
    for (int i = 0; i < 11; i++) {
        sum = (uint8_t)(((sum & 1) << 7) + (sum >> 1) + name[i]);
    }
    return sum;
}

/* "README  TXT" as "README.TXT", lower-cased where the entry says so. */
static void short_display_name(const uint8_t *entry, char *out)
{
    const bool lower_base = (entry[12] & 0x08) != 0;
    const bool lower_ext = (entry[12] & 0x10) != 0;
    size_t n = 0;
    for (int i = 0; i < 8 && entry[i] != ' '; i++) {
        const char c = (char)(i == 0 && entry[0] == 0x05 ? 0xe5 : entry[i]);
        out[n++] = lower_base ? lower(c) : c;
    }
    if (entry[8] != ' ') {
        out[n++] = '.';
        for (int i = 8; i < 11 && entry[i] != ' '; i++) {
            out[n++] = lower_ext ? lower((char)entry[i]) : (char)entry[i];
        }
    }
    out[n] = '\0';
}

/* The characters of one long-name entry, at their offsets. */
static const uint8_t lfn_offsets[LFN_CHARS] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};

/*
 * Visit every entry of the directory starting at `cluster`: visit() gets
 * each, and returns true to stop there (*stopped is then set).
 */
typedef bool (*visit_fn)(struct found *found, void *context);

static enum fat_result scan(struct fat_fs *fs, uint32_t cluster, visit_fn visit, void *context,
                            bool *stopped)
{
    struct cursor c = {cluster, 0, 0};
    struct found found;
    char long_name[LFN_MAX_ENTRIES * LFN_CHARS + 1];
    int expected = 0; /* the sequence number the next long-name entry needs */
    uint8_t checksum = 0;
    size_t long_slots = 0;
    *stopped = false;
    for (;;) {
        const struct slot slot = cursor_slot(fs, &c);
        enum fat_result r = load(fs, slot.lba);
        if (r != FAT_OK) {
            return r;
        }
        uint8_t entry[ENTRY_SIZE];
        copy(entry, fs->cache + slot.offset, ENTRY_SIZE);
        if (entry[0] == ENTRY_END) {
            return FAT_OK;
        }
        if (entry[0] == ENTRY_FREE) {
            expected = 0;
        } else if ((entry[11] & 0x3f) == ATTR_LONG_NAME) {
            const int sequence = entry[0] & 0x1f;
            if ((entry[0] & LFN_LAST) != 0 && sequence >= 1 && sequence <= LFN_MAX_ENTRIES) {
                fill(long_name, 0, sizeof long_name);
                expected = sequence;
                checksum = entry[13];
                long_slots = 0;
            }
            if (expected != 0 && sequence == expected && entry[13] == checksum) {
                for (int i = 0; i < LFN_CHARS; i++) {
                    const uint32_t ch = get16(entry + lfn_offsets[i]);
                    const size_t at = (size_t)(sequence - 1) * LFN_CHARS + (size_t)i;
                    if (ch == 0 || ch == 0xffff) {
                        continue;
                    }
                    long_name[at] = ch < 0x80 ? (char)ch : '?';
                }
                found.slots[long_slots++] = slot;
                expected--;
                if (expected == 0) {
                    expected = -1; /* complete: the short entry comes next */
                }
            } else {
                expected = 0;
            }
        } else if ((entry[11] & ATTR_VOLUME_ID) != 0 || entry[0] == '.') {
            expected = 0;
        } else {
            copy(found.short_name, entry, 11);
            found.attributes = entry[11];
            found.cluster = get16(entry + 20) << 16 | get16(entry + 26);
            found.size = get32(entry + 28);
            if (expected == -1 && checksum == short_checksum(entry)) {
                size_t n = 0;
                while (long_name[n] != '\0' && n < FAT_NAME_MAX) {
                    found.name[n] = long_name[n];
                    n++;
                }
                found.name[n] = '\0';
                found.slot_count = long_slots;
            } else {
                short_display_name(entry, found.name);
                found.slot_count = 0;
            }
            found.slots[found.slot_count++] = slot;
            expected = 0;
            if (visit(&found, context)) {
                *stopped = true;
                return FAT_OK;
            }
        }
        bool end;
        r = advance(fs, &c, &end);
        if (r != FAT_OK || end) {
            return r;
        }
    }
}

/* Find a name (any case) in a directory. */
struct find_request {
    const char *name;
    size_t length;
    struct found *result;
};

static bool same_name(const char *a, const char *b, size_t b_length)
{
    size_t i = 0;
    for (; i < b_length; i++) {
        if (a[i] == '\0' || upper(a[i]) != upper(b[i])) {
            return false;
        }
    }
    return a[i] == '\0';
}

static bool visit_find(struct found *found, void *context)
{
    struct find_request *request = context;
    if (!same_name(found->name, request->name, request->length)) {
        return false;
    }
    *request->result = *found;
    return true;
}

static enum fat_result find(struct fat_fs *fs, uint32_t directory, const char *name, size_t length,
                            struct found *result)
{
    struct find_request request = {name, length, result};
    bool stopped;
    const enum fat_result r = scan(fs, directory, visit_find, &request, &stopped);
    if (r != FAT_OK) {
        return r;
    }
    return stopped ? FAT_OK : FAT_NOT_FOUND;
}

/* ---- Paths ----------------------------------------------------------------- */

/* What a path names: the root, or an entry. */
struct target {
    bool root;
    uint32_t parent; /* the directory holding it (its first cluster) */
    struct found entry;
};

static uint32_t directory_cluster(const struct fat_fs *fs, const struct target *t)
{
    if (t->root) {
        return fs->root_cluster;
    }
    return t->entry.cluster == 0 ? fs->root_cluster : t->entry.cluster;
}

/* The parent of directory `cluster` (not the root), from its ".." entry:
 * 0 for the root. */
static enum fat_result parent_of(struct fat_fs *fs, uint32_t cluster, uint32_t *parent)
{
    const enum fat_result r = load(fs, cluster_lba(fs, cluster));
    if (r != FAT_OK) {
        return r;
    }
    const uint8_t *dotdot = fs->cache + ENTRY_SIZE;
    if (dotdot[0] != '.' || dotdot[1] != '.') {
        return FAT_CORRUPT;
    }
    *parent = get16(dotdot + 20) << 16 | get16(dotdot + 26);
    if (*parent == fs->root_cluster) {
        *parent = 0;
    }
    return FAT_OK;
}

/*
 * Walk `length` bytes of `path` from the root. A ".." gives a directory
 * known only by its cluster (no entry to change: slot_count is 0).
 */
static enum fat_result walk(struct fat_fs *fs, const char *path, size_t length,
                            struct target *target)
{
    target->root = true;
    target->parent = fs->root_cluster;
    size_t i = 0;
    while (i < length) {
        while (i < length && path[i] == '/') {
            i++;
        }
        const size_t start = i;
        while (i < length && path[i] != '/') {
            i++;
        }
        const size_t n = i - start;
        if (n == 0 || (n == 1 && path[start] == '.')) {
            continue;
        }
        if (!target->root && (target->entry.attributes & ATTR_DIRECTORY) == 0) {
            return FAT_NOT_DIRECTORY;
        }
        const uint32_t here = directory_cluster(fs, target);
        if (n == 2 && path[start] == '.' && path[start + 1] == '.') {
            if (target->root) {
                continue; /* the root's parent is the root */
            }
            uint32_t parent;
            const enum fat_result r = parent_of(fs, here, &parent);
            if (r != FAT_OK) {
                return r;
            }
            target->root = parent == 0;
            target->parent = fs->root_cluster; /* not known; not needed */
            target->entry.attributes = ATTR_DIRECTORY;
            target->entry.cluster = parent;
            target->entry.size = 0;
            target->entry.slot_count = 0;
            target->entry.name[0] = '\0';
            continue;
        }
        const enum fat_result r = find(fs, here, path + start, n, &target->entry);
        if (r != FAT_OK) {
            return r;
        }
        target->parent = here;
        target->root = false;
    }
    return FAT_OK;
}

static size_t text_length(const char *s)
{
    size_t n = 0;
    while (s[n] != '\0') {
        n++;
    }
    return n;
}

/* Split off the last name: the directory part's length, and the name. */
static void split_path(const char *path, size_t *directory_length, const char **name,
                       size_t *name_length)
{
    size_t end = text_length(path);
    while (end > 0 && path[end - 1] == '/') {
        end--;
    }
    size_t start = end;
    while (start > 0 && path[start - 1] != '/') {
        start--;
    }
    *directory_length = start;
    *name = path + start;
    *name_length = end - start;
}

/* ---- Making entries ------------------------------------------------------- */

static bool valid_long_char(char c)
{
    if (c < ' ' || c > '~') {
        return false;
    }
    for (const char *bad = "\\/:*?\"<>|"; *bad != '\0'; bad++) {
        if (c == *bad) {
            return false;
        }
    }
    return true;
}

static bool valid_name(const char *name, size_t length)
{
    if (length == 0 || length > FAT_NAME_MAX) {
        return false;
    }
    if ((length == 1 && name[0] == '.') || (length == 2 && name[0] == '.' && name[1] == '.')) {
        return false;
    }
    for (size_t i = 0; i < length; i++) {
        if (!valid_long_char(name[i])) {
            return false;
        }
    }
    /* Trailing dots and spaces are dropped by other systems: refuse them. */
    return name[length - 1] != '.' && name[length - 1] != ' ';
}

static bool valid_short_char(char c)
{
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
        return true;
    }
    for (const char *ok = "$%'-_@~`!(){}^#&"; *ok != '\0'; ok++) {
        if (c == *ok) {
            return true;
        }
    }
    return false;
}

/* If `name` is already a plain 8.3 name in upper case, its 11 bytes. */
static bool plain_short_name(const char *name, size_t length, uint8_t out[11])
{
    fill(out, ' ', 11);
    size_t base = 0, ext = 0;
    bool in_ext = false;
    for (size_t i = 0; i < length; i++) {
        const char c = name[i];
        if (c == '.') {
            if (in_ext || base == 0) {
                return false;
            }
            in_ext = true;
            continue;
        }
        if (!valid_short_char(c)) {
            return false;
        }
        if (in_ext) {
            if (ext == 3) {
                return false;
            }
            out[8 + ext++] = (uint8_t)c;
        } else {
            if (base == 8) {
                return false;
            }
            out[base++] = (uint8_t)c;
        }
    }
    return base > 0 && (!in_ext || ext > 0);
}

struct short_request {
    const uint8_t *name;
};

static bool visit_short(struct found *found, void *context)
{
    const struct short_request *request = context;
    for (int i = 0; i < 11; i++) {
        if (found->short_name[i] != request->name[i]) {
            return false;
        }
    }
    return true;
}

/* A short name for a long one, NAME~N.EXT, not yet used in `directory`. */
static enum fat_result make_short_name(struct fat_fs *fs, uint32_t directory, const char *name,
                                       size_t length, uint8_t out[11])
{
    size_t dot = length;
    for (size_t i = length; i > 1; i--) {
        if (name[i - 1] == '.') {
            dot = i - 1;
            break;
        }
    }
    char base[8];
    size_t base_length = 0;
    for (size_t i = 0; i < dot && base_length < 8; i++) {
        const char c = upper(name[i]);
        if (c == ' ' || c == '.') {
            continue;
        }
        base[base_length++] = valid_short_char(c) ? c : '_';
    }
    if (base_length == 0) {
        base[base_length++] = '_';
    }
    fill(out, ' ', 11);
    for (size_t i = dot + 1, e = 0; i < length && e < 3; i++) {
        const char c = upper(name[i]);
        if (c != ' ' && c != '.') {
            out[8 + e++] = (uint8_t)(valid_short_char(c) ? c : '_');
        }
    }
    for (uint32_t n = 1; n < 1000000; n++) {
        char tail[8];
        size_t tail_length = 0;
        for (uint32_t v = n; v != 0; v /= 10) {
            tail[tail_length++] = (char)('0' + v % 10);
        }
        const size_t keep = base_length < 7 - tail_length ? base_length : 7 - tail_length;
        size_t at = 0;
        for (; at < keep; at++) {
            out[at] = (uint8_t)base[at];
        }
        out[at++] = '~';
        while (tail_length > 0) {
            out[at++] = (uint8_t)tail[--tail_length];
        }
        for (; at < 8; at++) {
            out[at] = ' ';
        }
        struct short_request request = {out};
        bool taken;
        const enum fat_result r = scan(fs, directory, visit_short, &request, &taken);
        if (r != FAT_OK) {
            return r;
        }
        if (!taken) {
            return FAT_OK;
        }
    }
    return FAT_EXISTS;
}

/* Find `count` free entries in a row in `directory`, growing it if needed. */
static enum fat_result find_free_slots(struct fat_fs *fs, uint32_t directory, size_t count,
                                       struct slot *slots)
{
    struct cursor c = {directory, 0, 0};
    size_t run = 0;
    for (;;) {
        const struct slot slot = cursor_slot(fs, &c);
        enum fat_result r = load(fs, slot.lba);
        if (r != FAT_OK) {
            return r;
        }
        const uint8_t first = fs->cache[slot.offset];
        if (first == ENTRY_FREE || first == ENTRY_END) {
            slots[run++] = slot;
            if (run == count) {
                return FAT_OK;
            }
        } else {
            run = 0;
        }
        const uint32_t current = c.cluster;
        bool end;
        r = advance(fs, &c, &end);
        if (r != FAT_OK) {
            return r;
        }
        if (end) {
            if (current == FAT_FIXED_ROOT) {
                return FAT_FULL; /* a FAT12/16 root cannot grow */
            }
            c.passed += c.index;
            if (c.passed >= DIRECTORY_ENTRIES_MAX) {
                return FAT_FULL;
            }
            uint32_t added;
            r = alloc_cluster(fs, current, true, &added);
            if (r != FAT_OK) {
                return r;
            }
            c = (struct cursor){added, 0, c.passed};
        }
    }
}

static enum fat_result write_slot(struct fat_fs *fs, struct slot slot, const uint8_t *entry)
{
    const enum fat_result r = load(fs, slot.lba);
    if (r != FAT_OK) {
        return r;
    }
    copy(fs->cache + slot.offset, entry, ENTRY_SIZE);
    return store(fs);
}

static void make_short_entry(uint8_t *entry, const uint8_t name[11], uint8_t attributes,
                             uint32_t cluster, uint32_t size)
{
    fill(entry, 0, ENTRY_SIZE);
    copy(entry, name, 11);
    entry[11] = attributes;
    put16(entry + 14, FAT_TIME);
    put16(entry + 16, FAT_DATE);
    put16(entry + 18, FAT_DATE);
    put16(entry + 20, cluster >> 16);
    put16(entry + 22, FAT_TIME);
    put16(entry + 24, FAT_DATE);
    put16(entry + 26, cluster & 0xffff);
    put32(entry + 28, size);
}

/* Add entry `name` to `directory`; *made describes it. */
static enum fat_result add_entry(struct fat_fs *fs, uint32_t directory, const char *name,
                                 size_t length, uint8_t attributes, uint32_t cluster,
                                 struct found *made)
{
    if (!valid_name(name, length)) {
        return FAT_BAD_NAME;
    }
    struct found existing;
    enum fat_result r = find(fs, directory, name, length, &existing);
    if (r == FAT_OK) {
        return FAT_EXISTS;
    }
    if (r != FAT_NOT_FOUND) {
        return r;
    }
    uint8_t short_name[11];
    const bool plain = plain_short_name(name, length, short_name);
    if (!plain) {
        r = make_short_name(fs, directory, name, length, short_name);
        if (r != FAT_OK) {
            return r;
        }
    }
    const size_t long_entries = plain ? 0 : (length + LFN_CHARS - 1) / LFN_CHARS;
    struct slot slots[LFN_MAX_ENTRIES + 1];
    r = find_free_slots(fs, directory, long_entries + 1, slots);
    if (r != FAT_OK) {
        return r;
    }
    const uint8_t checksum = short_checksum(short_name);
    uint8_t entry[ENTRY_SIZE];
    for (size_t i = 0; i < long_entries; i++) {
        /* Slot i holds part long_entries - i (the last part first). */
        const size_t part = long_entries - i;
        fill(entry, 0, ENTRY_SIZE);
        entry[0] = (uint8_t)(part | (i == 0 ? LFN_LAST : 0));
        entry[11] = ATTR_LONG_NAME;
        entry[13] = checksum;
        for (size_t k = 0; k < LFN_CHARS; k++) {
            const size_t at = (part - 1) * LFN_CHARS + k;
            const uint32_t ch = at < length ? (uint8_t)name[at] : at == length ? 0 : 0xffff;
            put16(entry + lfn_offsets[k], ch);
        }
        r = write_slot(fs, slots[i], entry);
        if (r != FAT_OK) {
            return r;
        }
    }
    make_short_entry(entry, short_name, attributes, cluster, 0);
    r = write_slot(fs, slots[long_entries], entry);
    if (r != FAT_OK) {
        return r;
    }
    copy(made->name, name, length);
    made->name[length] = '\0';
    copy(made->short_name, short_name, 11);
    made->attributes = attributes;
    made->cluster = cluster;
    made->size = 0;
    made->slot_count = long_entries + 1;
    for (size_t i = 0; i <= long_entries; i++) {
        made->slots[i] = slots[i];
    }
    return FAT_OK;
}

/* Write an entry's first cluster and size back to its short entry. */
static enum fat_result update_entry(struct fat_fs *fs, const struct found *entry)
{
    const struct slot slot = entry->slots[entry->slot_count - 1];
    const enum fat_result r = load(fs, slot.lba);
    if (r != FAT_OK) {
        return r;
    }
    uint8_t *e = fs->cache + slot.offset;
    put16(e + 20, entry->cluster >> 16);
    put16(e + 26, entry->cluster & 0xffff);
    put32(e + 28, entry->size);
    e[11] |= (entry->attributes & ATTR_DIRECTORY) ? 0 : ATTR_ARCHIVE;
    return store(fs);
}

/* ---- Public operations ----------------------------------------------------- */

uint32_t fat_cluster_bytes(const struct fat_fs *fs)
{
    return fs->sectors_per_cluster * FAT_SECTOR_SIZE;
}

enum fat_result fat_format(const struct fat_device *device, const char *label)
{
    /* FAT32 counts sectors in 32 bits: a bigger disk is used up to 2 TiB. */
    const uint32_t total = device->sectors > 0xffffffffu ? 0xffffffffu : (uint32_t)device->sectors;
    const uint32_t spc = total <= 532480u     ? 1
                         : total <= 16777216u ? 8
                         : total <= 33554432u ? 16
                                              : 32;
    const uint32_t reserved = 32, fats = 2;
    const uint32_t per_fat_sector = (256 * spc + fats) / 2;
    if (total <= reserved) {
        return FAT_TOO_SMALL;
    }
    const uint32_t fat_sectors = (total - reserved + per_fat_sector - 1) / per_fat_sector;
    const uint32_t clusters = (total - reserved - fats * fat_sectors) / spc;
    if (total < reserved + fats * fat_sectors || clusters < MIN_CLUSTERS) {
        return FAT_TOO_SMALL;
    }

    uint8_t sector[FAT_SECTOR_SIZE];
    fill(sector, 0, sizeof sector);
    /* Reserved sectors, the FATs and the root directory (cluster 2) start
     * out zero: written ZERO_BATCH sectors at a time. */
    static const uint8_t zeros[ZERO_BATCH * FAT_SECTOR_SIZE];
    const uint32_t zeroed = reserved + fats * fat_sectors + spc;
    for (uint32_t lba = 0; lba < zeroed; lba += ZERO_BATCH) {
        const uint32_t count = zeroed - lba < ZERO_BATCH ? zeroed - lba : ZERO_BATCH;
        if (!device->write(device->context, lba, count, zeros)) {
            return FAT_IO_ERROR;
        }
    }

    char name[11];
    fill(name, ' ', 11);
    for (size_t i = 0; label != NULL && label[i] != '\0' && i < 11; i++) {
        name[i] = valid_short_char(upper(label[i])) ? upper(label[i]) : '_';
    }

    /* The boot sector, and its backup at 6. */
    static const uint8_t jump[3] = {0xeb, 0x58, 0x90};
    copy(sector, jump, 3);
    copy(sector + 3, "AUREONOS", 8);
    put16(sector + 11, FAT_SECTOR_SIZE);
    sector[13] = (uint8_t)spc;
    put16(sector + 14, reserved);
    sector[16] = (uint8_t)fats;
    sector[21] = 0xf8; /* a fixed disk */
    put16(sector + 24, 32);
    put16(sector + 26, 64);
    put32(sector + 32, total);
    put32(sector + 36, fat_sectors);
    put32(sector + 44, 2); /* the root cluster */
    put16(sector + 48, 1); /* FSInfo */
    put16(sector + 50, 6); /* the backup boot sector */
    sector[64] = 0x80;
    sector[66] = 0x29;
    put32(sector + 67, 0x41555245u ^ total); /* a volume serial number */
    copy(sector + 71, name, 11);
    copy(sector + 82, "FAT32   ", 8);
    sector[510] = 0x55;
    sector[511] = 0xaa;
    if (!device->write(device->context, 0, 1, sector) ||
        !device->write(device->context, 6, 1, sector)) {
        return FAT_IO_ERROR;
    }
    /* FSInfo, and its backup at 7: the free count unknown. */
    fill(sector, 0, sizeof sector);
    put32(sector, 0x41615252u);
    put32(sector + 484, 0x61417272u);
    put32(sector + 488, 0xffffffffu);
    put32(sector + 492, 0xffffffffu);
    put32(sector + 508, 0xaa550000u);
    if (!device->write(device->context, 1, 1, sector) ||
        !device->write(device->context, 7, 1, sector)) {
        return FAT_IO_ERROR;
    }
    /* FAT entries 0 and 1 are reserved; the root's chain is one cluster. */
    fill(sector, 0, sizeof sector);
    put32(sector, 0x0ffffff8u);
    put32(sector + 4, 0x0fffffffu);
    put32(sector + 8, FAT_EOC);
    for (uint32_t i = 0; i < fats; i++) {
        if (!device->write(device->context, reserved + i * fat_sectors, 1, sector)) {
            return FAT_IO_ERROR;
        }
    }
    /* The volume label, as the root's first entry. */
    if (label != NULL && label[0] != '\0') {
        fill(sector, 0, sizeof sector);
        make_short_entry(sector, (const uint8_t *)name, ATTR_VOLUME_ID, 0, 0);
        if (!device->write(device->context, reserved + fats * fat_sectors, 1, sector)) {
            return FAT_IO_ERROR;
        }
    }
    return flush_device(device) ? FAT_OK : FAT_IO_ERROR;
}

enum fat_result fat_mount(struct fat_fs *fs, const struct fat_device *device)
{
    *fs = (struct fat_fs){.device = *device};
    if (device->sectors == 0) {
        return FAT_NOT_FAT;
    }
    const enum fat_result r = load(fs, 0);
    if (r != FAT_OK) {
        return r;
    }
    const uint8_t *b = fs->cache;
    const uint32_t spc = b[13];
    const uint32_t total = get16(b + 19) != 0 ? get16(b + 19) : get32(b + 32);
    fs->sectors_per_cluster = spc;
    fs->reserved_sectors = get16(b + 14);
    fs->fat_count = b[16];
    fs->root_entries = get16(b + 17);
    /* FAT12/16 give the FAT's size in 16 bits, FAT32 in 32. */
    fs->fat_sectors = get16(b + 22) != 0 ? get16(b + 22) : get32(b + 36);
    if (b[510] != 0x55 || b[511] != 0xaa || get16(b + 11) != FAT_SECTOR_SIZE || spc == 0 ||
        (spc & (spc - 1)) != 0 || fs->reserved_sectors == 0 || fs->fat_count == 0 ||
        fs->fat_sectors == 0 || total > device->sectors) {
        return FAT_NOT_FAT;
    }
    fs->root_start = fs->reserved_sectors + (uint64_t)fs->fat_count * fs->fat_sectors;
    const uint64_t root_sectors =
        ((uint64_t)fs->root_entries * ENTRY_SIZE + FAT_SECTOR_SIZE - 1) / FAT_SECTOR_SIZE;
    fs->data_start = fs->root_start + root_sectors;
    if (fs->data_start >= total) {
        return FAT_NOT_FAT;
    }
    fs->cluster_count = (uint32_t)((total - fs->data_start) / spc);
    /* The type follows from the number of clusters (Microsoft's rule). */
    fs->type = fs->cluster_count < 4085 ? 12 : fs->cluster_count < MIN_CLUSTERS ? 16 : 32;
    if ((fs->type == 32) != (fs->root_entries == 0)) {
        return FAT_NOT_FAT; /* FAT32 has no fixed root; the others must */
    }
    /* Also no more clusters than the FAT has entries for. */
    const uint64_t fat_bytes = (uint64_t)fs->fat_sectors * FAT_SECTOR_SIZE;
    const uint64_t entries = fs->type == 32   ? fat_bytes / 4
                             : fs->type == 16 ? fat_bytes / 2
                                              : fat_bytes * 2 / 3;
    if (fs->cluster_count + 2 > entries) {
        fs->cluster_count = (uint32_t)(entries - 2);
    }
    fs->root_cluster = fs->type == 32 ? get32(b + 44) : FAT_FIXED_ROOT;
    if (fs->type == 32 && !valid_cluster(fs, fs->root_cluster)) {
        return FAT_NOT_FAT;
    }
    const size_t label_at = fs->type == 32 ? 71 : 43;
    for (int i = 0; i < 11; i++) {
        fs->label[i] = (char)b[label_at + (size_t)i];
    }
    int end = 11;
    while (end > 0 && fs->label[end - 1] == ' ') {
        end--;
    }
    fs->label[end] = '\0';
    fs->next_free = 2;
    bool clean;
    const enum fat_result c = read_clean(fs, &clean);
    if (c != FAT_OK) {
        return c;
    }
    fs->mounted_dirty = !clean;
    return FAT_OK;
}

enum fat_result fat_stat(struct fat_fs *fs, const char *path, struct fat_stat *stat)
{
    struct target t;
    const enum fat_result r = walk(fs, path, text_length(path), &t);
    if (r != FAT_OK) {
        return r;
    }
    stat->directory = t.root || (t.entry.attributes & ATTR_DIRECTORY) != 0;
    stat->size = stat->directory ? 0 : t.entry.size;
    return FAT_OK;
}

struct list_request {
    fat_list_fn callback;
    void *context;
};

static bool visit_list(struct found *found, void *context)
{
    const struct list_request *request = context;
    request->callback(request->context, found->name, (found->attributes & ATTR_DIRECTORY) != 0,
                      found->size);
    return false;
}

enum fat_result fat_list(struct fat_fs *fs, const char *path, fat_list_fn callback, void *context)
{
    struct target t;
    enum fat_result r = walk(fs, path, text_length(path), &t);
    if (r != FAT_OK) {
        return r;
    }
    if (!t.root && (t.entry.attributes & ATTR_DIRECTORY) == 0) {
        return FAT_NOT_DIRECTORY;
    }
    struct list_request request = {callback, context};
    bool stopped;
    return scan(fs, directory_cluster(fs, &t), visit_list, &request, &stopped);
}

/* Find a file (not a directory) by path. */
static enum fat_result find_file(struct fat_fs *fs, const char *path, struct target *t)
{
    const enum fat_result r = walk(fs, path, text_length(path), t);
    if (r != FAT_OK) {
        return r;
    }
    if (t->root || (t->entry.attributes & ATTR_DIRECTORY) != 0) {
        return FAT_IS_DIRECTORY;
    }
    return FAT_OK;
}

enum fat_result fat_read(struct fat_fs *fs, const char *path, uint32_t offset, void *buffer,
                         uint32_t size, uint32_t *done)
{
    *done = 0;
    struct target t;
    enum fat_result r = find_file(fs, path, &t);
    if (r != FAT_OK) {
        return r;
    }
    if (offset >= t.entry.size) {
        return FAT_OK;
    }
    if (size > t.entry.size - offset) {
        size = t.entry.size - offset;
    }
    const uint32_t cluster_bytes = fat_cluster_bytes(fs);
    uint32_t cluster = t.entry.cluster;
    for (uint32_t skip = offset / cluster_bytes; skip > 0; skip--) {
        r = next_cluster(fs, cluster, &cluster);
        if (r != FAT_OK) {
            return r;
        }
        if (cluster == 0) {
            return FAT_CORRUPT;
        }
    }
    uint8_t *out = buffer;
    uint32_t position = offset;
    while (*done < size) {
        if (!valid_cluster(fs, cluster)) {
            return FAT_CORRUPT;
        }
        const uint32_t in_cluster = position % cluster_bytes;
        const uint64_t lba = cluster_lba(fs, cluster) + in_cluster / FAT_SECTOR_SIZE;
        const uint32_t in_sector = in_cluster % FAT_SECTOR_SIZE;
        const uint32_t wanted = (size - *done) / FAT_SECTOR_SIZE; /* whole sectors */
        uint32_t n;
        if (in_sector == 0 && wanted > 0) {
            /* Whole sectors in one request: the rest of this cluster and
             * of the clusters right after it on the disk. */
            const uint32_t cap = wanted < READ_RUN_MAX ? wanted : READ_RUN_MAX;
            uint32_t count = (cluster_bytes - in_cluster) / FAT_SECTOR_SIZE;
            for (uint32_t last = cluster, next; count < cap; last = next) {
                r = next_cluster(fs, last, &next);
                if (r != FAT_OK) {
                    return r;
                }
                if (next != last + 1) {
                    break;
                }
                count += fs->sectors_per_cluster;
            }
            count = count < cap ? count : cap;
            r = read_direct(fs, lba, count, out + *done);
            if (r != FAT_OK) {
                return r;
            }
            /* The cluster that holds the last sector read. */
            cluster += (in_cluster / FAT_SECTOR_SIZE + count - 1) / fs->sectors_per_cluster;
            n = count * FAT_SECTOR_SIZE;
        } else {
            r = load(fs, lba);
            if (r != FAT_OK) {
                return r;
            }
            n = FAT_SECTOR_SIZE - in_sector;
            if (n > size - *done) {
                n = size - *done;
            }
            copy(out + *done, fs->cache + in_sector, n);
        }
        *done += n;
        position += n;
        if (position % cluster_bytes == 0 && *done < size) {
            r = next_cluster(fs, cluster, &cluster);
            if (r != FAT_OK) {
                return r;
            }
        }
    }
    return FAT_OK;
}

/* Add `size` bytes at the end of the file in `entry`, allocating clusters. */
/* The cluster `index` places down the chain of `entry`, a file that has
 * that many. The entry comes from the disk: a start that is no cluster would
 * send data outside the volume's clusters. */
static enum fat_result cluster_at(struct fat_fs *fs, const struct found *entry, uint32_t index,
                                  uint32_t *cluster)
{
    *cluster = entry->cluster;
    if (!valid_cluster(fs, *cluster)) {
        return FAT_CORRUPT;
    }
    for (; index > 0; index--) {
        const enum fat_result r = next_cluster(fs, *cluster, cluster);
        if (r != FAT_OK) {
            return r;
        }
        if (*cluster == 0) {
            return FAT_CORRUPT; /* the chain is shorter than the file */
        }
    }
    return FAT_OK;
}

/* Add `size` bytes at the end of a file; `data` NULL: zeros. */
static enum fat_result append_data(struct fat_fs *fs, struct found *entry, const uint8_t *data,
                                   uint32_t size)
{
    if (size > 0xffffffffu - entry->size) {
        return FAT_FULL;
    }
    const uint32_t cluster_bytes = fat_cluster_bytes(fs);
    uint32_t cluster = entry->cluster;
    if (cluster != 0 && !valid_cluster(fs, cluster)) {
        return FAT_CORRUPT;
    }
    /* The cluster that holds the file's last byte. Not simply the last of
     * the chain: an append that was cut short leaves clusters after it. */
    enum fat_result r = FAT_OK;
    if (entry->size > 0) {
        r = cluster_at(fs, entry, (entry->size - 1) / cluster_bytes, &cluster);
        if (r != FAT_OK) {
            return r;
        }
    }
    uint32_t written = 0;
    while (written < size) {
        const uint32_t position = entry->size;
        if (cluster == 0 || (position % cluster_bytes == 0 && position > 0)) {
            uint32_t added = 0;
            if (cluster != 0) {
                r = next_cluster(fs, cluster, &added);
            }
            if (r == FAT_OK && added == 0) {
                r = alloc_cluster(fs, cluster, false, &added);
            }
            if (r != FAT_OK) {
                break;
            }
            if (cluster == 0) {
                entry->cluster = added;
            }
            cluster = added;
        }
        const uint32_t in_cluster = position % cluster_bytes;
        const uint64_t lba = cluster_lba(fs, cluster) + in_cluster / FAT_SECTOR_SIZE;
        const uint32_t in_sector = in_cluster % FAT_SECTOR_SIZE;
        uint32_t n = FAT_SECTOR_SIZE - in_sector;
        if (n > size - written) {
            n = size - written;
        }
        /* A whole new sector need not be read first. */
        r = get_sector(fs, lba, in_sector == 0 && n == FAT_SECTOR_SIZE);
        if (r != FAT_OK) {
            break;
        }
        if (data != NULL) {
            copy(fs->cache + in_sector, data + written, n);
        } else {
            fill(fs->cache + in_sector, 0, n);
        }
        r = store(fs);
        if (r != FAT_OK) {
            break;
        }
        written += n;
        entry->size += n;
    }
    /* The data and the chain reach the disk before the entry whose size
     * and first cluster point at them: a crash in between leaves the file
     * as it was, and at worst clusters that nothing uses (lost, which
     * fat_check() frees). Then record what was written, even after an
     * error. */
    const enum fat_result f = flush(fs);
    if (f != FAT_OK) {
        return r != FAT_OK ? r : f;
    }
    const enum fat_result u = update_entry(fs, entry);
    return r != FAT_OK ? r : u;
}

static enum fat_result write_file(struct fat_fs *fs, const char *path, const void *data,
                                  uint32_t size, bool append)
{
    size_t directory_length, name_length;
    const char *name;
    split_path(path, &directory_length, &name, &name_length);
    struct target parent;
    enum fat_result r = walk(fs, path, directory_length, &parent);
    if (r != FAT_OK) {
        return r;
    }
    if (!parent.root && (parent.entry.attributes & ATTR_DIRECTORY) == 0) {
        return FAT_NOT_DIRECTORY;
    }
    const uint32_t directory = directory_cluster(fs, &parent);
    if (name_length == 0) {
        return FAT_IS_DIRECTORY;
    }
    struct found entry;
    r = find(fs, directory, name, name_length, &entry);
    if (r == FAT_NOT_FOUND) {
        r = add_entry(fs, directory, name, name_length, ATTR_ARCHIVE, 0, &entry);
    } else if (r == FAT_OK) {
        if ((entry.attributes & ATTR_DIRECTORY) != 0) {
            return FAT_IS_DIRECTORY;
        }
        if (!append) {
            /* Empty the entry on the disk first, and only then free its
             * clusters: never may an entry point at freed clusters, which
             * the new data (or another file) could take. */
            const uint32_t old = entry.cluster;
            entry.cluster = 0;
            entry.size = 0;
            r = update_entry(fs, &entry);
            if (r == FAT_OK) {
                r = flush(fs);
            }
            if (r == FAT_OK) {
                r = free_chain(fs, old);
            }
        }
    }
    if (r != FAT_OK) {
        return r;
    }
    return size == 0 ? FAT_OK : append_data(fs, &entry, data, size);
}

/* See fat_write_at(). What lies past the end goes first: on a full disk,
 * nothing the file held has changed. */
static enum fat_result write_file_at(struct fat_fs *fs, const char *path, uint32_t offset,
                                     const uint8_t *data, uint32_t size)
{
    struct target t;
    enum fat_result r = find_file(fs, path, &t);
    if (r != FAT_OK) {
        return r;
    }
    if (size > 0xffffffffu - offset) {
        return FAT_FULL;
    }
    const uint32_t old_size = t.entry.size;
    uint32_t inside = offset < old_size ? old_size - offset : 0; /* bytes over old ones */
    inside = inside < size ? inside : size;
    if (offset > old_size) {
        r = append_data(fs, &t.entry, NULL, offset - old_size);
    }
    if (r == FAT_OK && inside < size) {
        r = append_data(fs, &t.entry, data + inside, size - inside);
    }
    if (r != FAT_OK || inside == 0) {
        return r;
    }
    const uint32_t cluster_bytes = fat_cluster_bytes(fs);
    uint32_t cluster;
    r = cluster_at(fs, &t.entry, offset / cluster_bytes, &cluster);
    for (uint32_t done = 0; r == FAT_OK && done < inside;) {
        const uint32_t in_cluster = (offset + done) % cluster_bytes;
        const uint32_t in_sector = in_cluster % FAT_SECTOR_SIZE;
        uint32_t n = FAT_SECTOR_SIZE - in_sector;
        n = n < inside - done ? n : inside - done;
        r = get_sector(fs, cluster_lba(fs, cluster) + in_cluster / FAT_SECTOR_SIZE,
                       n == FAT_SECTOR_SIZE);
        if (r != FAT_OK) {
            break;
        }
        copy(fs->cache + in_sector, data + done, n);
        r = store(fs);
        done += n;
        if (r == FAT_OK && done < inside && (offset + done) % cluster_bytes == 0) {
            r = next_cluster(fs, cluster, &cluster);
            if (r == FAT_OK && cluster == 0) {
                r = FAT_CORRUPT;
            }
        }
    }
    return r;
}

static enum fat_result make_directory(struct fat_fs *fs, const char *path)
{
    size_t directory_length, name_length;
    const char *name;
    split_path(path, &directory_length, &name, &name_length);
    struct target parent;
    enum fat_result r = walk(fs, path, directory_length, &parent);
    if (r != FAT_OK) {
        return r;
    }
    if (!parent.root && (parent.entry.attributes & ATTR_DIRECTORY) == 0) {
        return FAT_NOT_DIRECTORY;
    }
    if (name_length == 0) {
        return FAT_EXISTS; /* the root */
    }
    const uint32_t directory = directory_cluster(fs, &parent);
    struct found existing;
    r = find(fs, directory, name, name_length, &existing);
    if (r == FAT_OK) {
        return FAT_EXISTS;
    }
    if (r != FAT_NOT_FOUND) {
        return r;
    }
    if (!valid_name(name, name_length)) {
        return FAT_BAD_NAME;
    }
    uint32_t cluster;
    r = alloc_cluster(fs, 0, true, &cluster);
    if (r != FAT_OK) {
        return r;
    }
    /* "." and "..": ".." is 0 when the parent is the root. */
    uint8_t entry[ENTRY_SIZE];
    uint8_t dot[11];
    fill(dot, ' ', 11);
    dot[0] = '.';
    make_short_entry(entry, dot, ATTR_DIRECTORY, cluster, 0);
    r = write_slot(fs, (struct slot){cluster_lba(fs, cluster), 0}, entry);
    dot[1] = '.';
    make_short_entry(entry, dot, ATTR_DIRECTORY, parent.root ? 0 : directory, 0);
    if (r == FAT_OK) {
        r = write_slot(fs, (struct slot){cluster_lba(fs, cluster), ENTRY_SIZE}, entry);
    }
    /* The new directory (its chain, zeroed cluster, "." and "..") is on
     * the disk before its parent names it. */
    if (r == FAT_OK) {
        r = flush(fs);
    }
    struct found made;
    if (r == FAT_OK) {
        r = add_entry(fs, directory, name, name_length, ATTR_DIRECTORY, cluster, &made);
    }
    if (r != FAT_OK) {
        free_chain(fs, cluster);
    }
    return r;
}

static bool visit_any(struct found *found, void *context)
{
    (void)found;
    (void)context;
    return true;
}

static enum fat_result remove_path(struct fat_fs *fs, const char *path)
{
    struct target t;
    enum fat_result r = walk(fs, path, text_length(path), &t);
    if (r != FAT_OK) {
        return r;
    }
    if (t.root || t.entry.slot_count == 0) {
        return FAT_BAD_NAME; /* the root, or a path ending in ".." */
    }
    if ((t.entry.attributes & ATTR_DIRECTORY) != 0) {
        bool has_entries;
        r = scan(fs, directory_cluster(fs, &t), visit_any, NULL, &has_entries);
        if (r != FAT_OK) {
            return r;
        }
        if (has_entries) {
            return FAT_NOT_EMPTY;
        }
    }
    for (size_t i = 0; i < t.entry.slot_count; i++) {
        r = load(fs, t.entry.slots[i].lba);
        if (r != FAT_OK) {
            return r;
        }
        fs->cache[t.entry.slots[i].offset] = ENTRY_FREE;
        r = store(fs);
        if (r != FAT_OK) {
            return r;
        }
    }
    /* The entry is gone from the disk before its clusters are freed. */
    r = flush(fs);
    return r != FAT_OK ? r : free_chain(fs, t.entry.cluster);
}

enum fat_result fat_free_clusters(struct fat_fs *fs, uint32_t *free_clusters)
{
    *free_clusters = 0;
    for (uint32_t c = 2; c < fs->cluster_count + 2; c++) {
        uint32_t value;
        const enum fat_result r = get_entry(fs, c, &value);
        if (r != FAT_OK) {
            return r;
        }
        *free_clusters += value == 0;
    }
    return FAT_OK;
}

struct tree {
    struct fat_fs *fs;
    uint32_t *queue;
    size_t queued, done;
    uint32_t clusters;
    enum fat_result result;
};

/* Count the chain at `cluster`. */
static enum fat_result count_chain(struct tree *t, uint32_t cluster)
{
    while (cluster != 0) {
        /* Also ends a chain that loops, and a directory below itself. */
        if (!valid_cluster(t->fs, cluster) || ++t->clusters > t->fs->cluster_count) {
            return FAT_CORRUPT;
        }
        const enum fat_result r = next_cluster(t->fs, cluster, &cluster);
        if (r != FAT_OK) {
            return r;
        }
    }
    return FAT_OK;
}

static bool count_entry(struct found *found, void *context)
{
    struct tree *t = context;
    t->result = count_chain(t, found->cluster);
    if (t->result == FAT_OK && (found->attributes & ATTR_DIRECTORY) != 0 && found->cluster != 0) {
        if (t->queued - t->done == FAT_TREE_QUEUE) {
            t->result = FAT_FULL;
        } else {
            t->queue[t->queued++ % FAT_TREE_QUEUE] = found->cluster;
        }
    }
    return t->result != FAT_OK;
}

enum fat_result fat_tree_clusters(struct fat_fs *fs, const char *path, uint32_t *queue,
                                  uint32_t *clusters)
{
    *clusters = 0;
    struct target top;
    enum fat_result r = walk(fs, path, text_length(path), &top);
    if (r != FAT_OK) {
        return r;
    }
    if (!top.root && (top.entry.attributes & ATTR_DIRECTORY) == 0) {
        return FAT_NOT_DIRECTORY;
    }
    struct tree t = {fs, queue, 0, 0, 0, FAT_OK};
    queue[t.queued++] = directory_cluster(fs, &top);
    if (queue[0] != FAT_FIXED_ROOT) {
        r = count_chain(&t, queue[0]);
    }
    while (r == FAT_OK && t.done < t.queued) {
        bool stopped;
        r = scan(fs, queue[t.done++ % FAT_TREE_QUEUE], count_entry, &t, &stopped);
        r = r == FAT_OK ? t.result : r;
    }
    *clusters = t.clusters;
    return r;
}

/* ---- Checking ------------------------------------------------------------ */

#define CHECK_QUEUE 1024 /* directories waiting to be read */

struct checker {
    struct fat_fs *fs;
    uint8_t *seen; /* a bit for each cluster */
    uint32_t *queue;
    size_t queued, done;
    struct fat_check *report;
    fat_problem_fn problem;
    void *context;
};

size_t fat_check_memory(const struct fat_fs *fs)
{
    const size_t bitmap = ((size_t)fs->cluster_count + 2 + 7) / 8;
    return (bitmap + 3) / 4 * 4 + CHECK_QUEUE * sizeof(uint32_t);
}

static void tell(struct checker *k, const char *problem, const char *name)
{
    if (k->problem != NULL) {
        k->problem(k->context, problem, name);
    }
}

static bool seen(const struct checker *k, uint32_t cluster)
{
    return (k->seen[cluster / 8] >> (cluster % 8) & 1) != 0;
}

/*
 * Mark a chain's clusters. Returns its length in clusters, or 0 if it is
 * broken (and reported): a cluster outside the disk or free, or one some
 * chain already has.
 */
static uint32_t mark_chain(struct checker *k, uint32_t cluster, const char *name)
{
    struct fat_fs *fs = k->fs;
    uint32_t length = 0;
    for (;;) {
        if (!valid_cluster(fs, cluster)) {
            k->report->bad_chains++;
            tell(k, "its cluster chain leaves the disk", name);
            return 0;
        }
        if (seen(k, cluster)) {
            k->report->cross_links++;
            tell(k, "shares clusters with another chain (cross-linked)", name);
            return 0;
        }
        k->seen[cluster / 8] |= (uint8_t)(1u << (cluster % 8));
        k->report->used_clusters++;
        length++;
        uint32_t value;
        if (get_entry(fs, cluster, &value) != FAT_OK) {
            k->report->incomplete = true;
            return 0;
        }
        if (value >= FAT_END) {
            return length;
        }
        if (value == 0) {
            k->report->bad_chains++;
            tell(k, "its cluster chain runs into a free cluster", name);
            return 0;
        }
        cluster = value;
    }
}

static bool check_entry(struct found *found, void *context)
{
    struct checker *k = context;
    const uint32_t cluster_bytes = fat_cluster_bytes(k->fs);
    if ((found->attributes & ATTR_DIRECTORY) != 0) {
        k->report->directories++;
        if (found->cluster == 0) {
            k->report->bad_chains++;
            k->report->incomplete = true;
            tell(k, "a directory without clusters", found->name);
            return false;
        }
        if (mark_chain(k, found->cluster, found->name) == 0) {
            k->report->incomplete = true;
            return false;
        }
        if (k->queued - k->done < CHECK_QUEUE) {
            k->queue[k->queued++ % CHECK_QUEUE] = found->cluster;
        } else {
            k->report->incomplete = true;
        }
        return false;
    }
    k->report->files++;
    const uint32_t needed = (uint32_t)(((uint64_t)found->size + cluster_bytes - 1) / cluster_bytes);
    if (found->cluster == 0) {
        if (found->size != 0) {
            k->report->size_mismatches++;
            tell(k, "has a size but no clusters", found->name);
        }
        return false;
    }
    const uint32_t length = mark_chain(k, found->cluster, found->name);
    if (length != 0 && length != needed) {
        k->report->size_mismatches++;
        tell(k, "its size does not match its cluster chain", found->name);
    }
    return false;
}

enum fat_result fat_check(struct fat_fs *fs, void *memory, bool fix_lost, struct fat_check *report,
                          fat_problem_fn problem, void *context)
{
    *report = (struct fat_check){0};
    const size_t bitmap = ((size_t)fs->cluster_count + 2 + 7) / 8;
    struct checker k = {
        fs,      memory, (uint32_t *)(void *)((uint8_t *)memory + (bitmap + 3) / 4 * 4),
        0,       0,      report,
        problem, context};
    fill(k.seen, 0, bitmap);
    if (fs->root_cluster != FAT_FIXED_ROOT && mark_chain(&k, fs->root_cluster, "/") == 0) {
        return FAT_CORRUPT; /* without the root there is nothing to follow */
    }
    k.queue[k.queued++] = fs->root_cluster;
    while (k.done < k.queued) {
        const uint32_t directory = k.queue[k.done++ % CHECK_QUEUE];
        bool stopped;
        const enum fat_result r = scan(fs, directory, check_entry, &k, &stopped);
        if (r == FAT_CORRUPT) {
            report->bad_chains++;
            report->incomplete = true;
            tell(&k, "a directory's cluster chain is broken", "");
        } else if (r != FAT_OK) {
            return r;
        }
    }
    /* Clusters are only known to be lost once every directory was read: until
     * then they may be those of a file in one that was not. */
    for (uint32_t c = 2; c < fs->cluster_count + 2 && !report->incomplete; c++) {
        uint32_t value;
        enum fat_result r = get_entry(fs, c, &value);
        if (r != FAT_OK) {
            return r;
        }
        if (value != 0 && !seen(&k, c)) {
            report->lost_clusters++;
            if (fix_lost) {
                r = set_entry(fs, c, 0);
                if (r != FAT_OK) {
                    return r;
                }
            }
        }
    }
    if (report->lost_clusters != 0) {
        tell(&k, fix_lost ? "lost clusters freed" : "lost clusters (in use, but in no file)", "");
    }
    if (fs->mounted_dirty) {
        tell(&k, "the volume was not cleanly unmounted (a change was cut short)", "");
    }
    const enum fat_result f = flush(fs);
    if (f != FAT_OK) {
        return f;
    }
    /* Repaired, with nothing left that a repair cannot mend: clean again.
     * (A file whose chain is longer than its size only wastes space.) */
    if (fix_lost && fs->mounted_dirty && report->cross_links == 0 && report->bad_chains == 0 &&
        !report->incomplete) {
        const enum fat_result w = write_clean(fs, true);
        if (w != FAT_OK) {
            return w;
        }
        fs->mounted_dirty = false;
    }
    return FAT_OK;
}

const char *fat_result_name(enum fat_result result)
{
    switch (result) {
    case FAT_OK:
        return "no error";
    case FAT_IO_ERROR:
        return "disk error";
    case FAT_NOT_FAT:
        return "not a FAT filesystem";
    case FAT_TOO_SMALL:
        return "disk too small for FAT32";
    case FAT_NOT_FOUND:
        return "no such file or directory";
    case FAT_EXISTS:
        return "already exists";
    case FAT_NOT_DIRECTORY:
        return "not a directory";
    case FAT_IS_DIRECTORY:
        return "is a directory";
    case FAT_NOT_EMPTY:
        return "directory not empty";
    case FAT_BAD_NAME:
        return "invalid name";
    case FAT_FULL:
        return "disk full";
    case FAT_CORRUPT:
        return "filesystem damaged";
    }
    return "unknown error";
}

/*
 * The calls that change the disk. Each marks the volume in use first,
 * writes in an order that keeps the volume sound wherever it is cut short
 * (see append_data(), write_file(), make_directory(), remove_path() and
 * alloc_cluster()), writes everything back before it returns, even after
 * an error, and then marks the volume clean again, unless it was already
 * dirty when mounted: that stays for fat_check() to see.
 */

static enum fat_result begin_change(struct fat_fs *fs)
{
    return write_clean(fs, false);
}

static enum fat_result end_change(struct fat_fs *fs, enum fat_result r)
{
    enum fat_result f = flush(fs);
    if (f == FAT_OK && !fs->mounted_dirty) {
        f = write_clean(fs, true);
    }
    return r != FAT_OK ? r : f;
}

enum fat_result fat_write(struct fat_fs *fs, const char *path, const void *data, uint32_t size,
                          bool append)
{
    const enum fat_result r = begin_change(fs);
    return end_change(fs, r != FAT_OK ? r : write_file(fs, path, data, size, append));
}

enum fat_result fat_write_at(struct fat_fs *fs, const char *path, uint32_t offset, const void *data,
                             uint32_t size)
{
    const enum fat_result r = begin_change(fs);
    return end_change(fs, r != FAT_OK ? r : write_file_at(fs, path, offset, data, size));
}

enum fat_result fat_mkdir(struct fat_fs *fs, const char *path)
{
    const enum fat_result r = begin_change(fs);
    return end_change(fs, r != FAT_OK ? r : make_directory(fs, path));
}

enum fat_result fat_remove(struct fat_fs *fs, const char *path)
{
    const enum fat_result r = begin_change(fs);
    return end_change(fs, r != FAT_OK ? r : remove_path(fs, path));
}
