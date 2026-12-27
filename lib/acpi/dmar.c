/*
 * lib/acpi/dmar.c - The ACPI DMAR table. See dmar.h.
 */
#include "lib/acpi/dmar.h"

#define HEADER_LENGTH 48 /* the ACPI header (36), address width, flags, reserved */

#define TYPE_UNIT     0
#define TYPE_RESERVED 1

#define UNIT_INCLUDES_ALL 1u
#define SCOPE_ENDPOINT    1

static uint64_t le(const uint8_t *p, unsigned int n)
{
    uint64_t v = 0;
    for (unsigned int i = 0; i < n; i++) {
        v |= (uint64_t)p[i] << (8 * i);
    }
    return v;
}

/* The devices of a reserved range, each recorded with it. */
static bool add_reserved(struct dmar_info *out, const uint8_t *entry, size_t size)
{
    const uint64_t base = le(entry + 8, 8), limit = le(entry + 16, 8);
    if (limit < base) {
        return false;
    }
    for (size_t at = 24; at < size;) {
        if (size - at < 6) {
            return false;
        }
        const uint8_t *scope = entry + at;
        const size_t length = scope[1];
        if (length < 8 || length > size - at || length % 2 != 0) {
            return false;
        }
        const size_t steps = (length - 6) / 2;
        if (scope[0] != SCOPE_ENDPOINT || steps > DMAR_MAX_PATH ||
            out->reserved_count == DMAR_MAX_RESERVED) {
            out->dropped++;
        } else {
            struct dmar_reserved *r = &out->reserved[out->reserved_count++];
            r->base = base;
            r->limit = limit;
            r->start_bus = scope[5];
            r->path_length = (uint8_t)steps;
            for (size_t i = 0; i < steps; i++) {
                r->path[i].device = scope[6 + 2 * i] & 0x1f;
                r->path[i].function = scope[7 + 2 * i] & 7;
            }
        }
        at += length;
    }
    return true;
}

bool dmar_parse(const uint8_t *table, size_t length, struct dmar_info *out)
{
    if (table == NULL || out == NULL || length < HEADER_LENGTH || table[0] != 'D' ||
        table[1] != 'M' || table[2] != 'A' || table[3] != 'R') {
        return false;
    }
    const uint64_t declared = le(table + 4, 4);
    if (declared < HEADER_LENGTH || declared > length) {
        return false;
    }
    uint8_t sum = 0;
    for (size_t i = 0; i < declared; i++) {
        sum = (uint8_t)(sum + table[i]);
    }
    if (sum != 0) {
        return false;
    }
    *out = (struct dmar_info){0};
    uint64_t all = 0, named = 0;
    size_t units = 0;
    for (size_t at = HEADER_LENGTH; at < declared;) {
        if (declared - at < 4) {
            return false;
        }
        const uint8_t *entry = table + at;
        const uint64_t type = le(entry, 2), size = le(entry + 2, 2);
        if (size < 4 || size > declared - at) {
            return false; /* a zero length would loop forever */
        }
        if (type == TYPE_UNIT) {
            if (size < 16) {
                return false;
            }
            const bool ours = le(entry + 6, 2) == 0;
            units++;
            if (ours && (entry[4] & UNIT_INCLUDES_ALL) != 0) {
                all = le(entry + 8, 8);
            } else if (ours) {
                named = le(entry + 8, 8);
            }
        } else if (type == TYPE_RESERVED) {
            if (size < 24) {
                return false;
            }
            if (le(entry + 6, 2) == 0 && !add_reserved(out, entry, (size_t)size)) {
                return false;
            }
        }
        at += (size_t)size;
    }
    out->unit_address = all != 0 ? all : units == 1 ? named : 0;
    out->other_units = units - (out->unit_address != 0);
    return true;
}
