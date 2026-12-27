/*
 * lib/net/dns.c - DNS stub resolver messages. See dns.h.
 */
#include "lib/net/dns.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HEADER_SIZE 12
#define TYPE_A      1
#define TYPE_CNAME  5
#define CLASS_IN    1

size_t dns_build_query(uint8_t *out, size_t size, uint16_t id, const char *name)
{
    size_t length = 0;
    while (name[length] != '\0') {
        length++;
    }
    if (length > 0 && name[length - 1] == '.') {
        length--;
    }
    /* Header, the name's labels (one length byte more than the name), the
     * root label, type and class. */
    if (length == 0 || length > DNS_NAME_MAX || size < HEADER_SIZE + length + 2 + 4) {
        return 0;
    }
    for (size_t i = 0; i < HEADER_SIZE; i++) {
        out[i] = 0;
    }
    net_put16(out, id);
    out[2] = 0x01; /* recursion desired */
    net_put16(out + 4, 1);
    size_t n = HEADER_SIZE;
    size_t start = 0;
    while (start <= length) {
        size_t end = start;
        while (end < length && name[end] != '.') {
            end++;
        }
        const size_t label = end - start;
        if (label == 0 || label > 63) {
            return 0;
        }
        out[n++] = (uint8_t)label;
        for (size_t i = start; i < end; i++) {
            const char c = name[i];
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                  c == '-' || c == '_')) {
                return 0;
            }
            out[n++] = (uint8_t)c;
        }
        start = end + 1;
    }
    out[n++] = 0;
    net_put16(out + n, TYPE_A);
    net_put16(out + n + 2, CLASS_IN);
    return n + 4;
}

/* Step over the name at data[*at], which may end in a compression pointer.
 * False if it runs past the end. */
static bool skip_name(const uint8_t *data, size_t size, size_t *at)
{
    size_t i = *at;
    for (;;) {
        if (i >= size) {
            return false;
        }
        const uint8_t length = data[i];
        if ((length & 0xc0) == 0xc0) {
            if (i + 1 >= size) {
                return false;
            }
            *at = i + 2;
            return true;
        }
        if ((length & 0xc0) != 0) {
            return false;
        }
        if (length == 0) {
            *at = i + 1;
            return true;
        }
        i += 1u + length;
    }
}

/* Whether the names at data[a] and data[b] are the same (case ignored),
 * following compression pointers, with a bound on how many. */
static bool same_name(const uint8_t *data, size_t size, size_t a, size_t b)
{
    for (int steps = 0; steps < 128; steps++) {
        if (a >= size || b >= size) {
            return false;
        }
        if ((data[a] & 0xc0) == 0xc0) {
            if (a + 1 >= size) {
                return false;
            }
            a = (size_t)(data[a] & 0x3f) << 8 | data[a + 1];
            continue;
        }
        if ((data[b] & 0xc0) == 0xc0) {
            if (b + 1 >= size) {
                return false;
            }
            b = (size_t)(data[b] & 0x3f) << 8 | data[b + 1];
            continue;
        }
        const uint8_t length = data[a];
        if (length != data[b] || (length & 0xc0) != 0 || a + 1u + length > size ||
            b + 1u + length > size) {
            return false;
        }
        if (length == 0) {
            return true;
        }
        for (size_t i = 1; i <= length; i++) {
            uint8_t x = data[a + i], y = data[b + i];
            x = (uint8_t)(x >= 'A' && x <= 'Z' ? x + 32 : x);
            y = (uint8_t)(y >= 'A' && y <= 'Z' ? y + 32 : y);
            if (x != y) {
                return false;
            }
        }
        a += 1u + length;
        b += 1u + length;
    }
    return false;
}

enum dns_result dns_parse_answer(const uint8_t *data, size_t size, uint16_t id, net_ip *ip)
{
    if (size < HEADER_SIZE || net_get16(data) != id || (data[2] & 0x80) == 0 ||
        net_get16(data + 4) != 1) {
        return DNS_MALFORMED;
    }
    const unsigned int rcode = data[3] & 0x0f;
    if (rcode == 3) {
        return DNS_NO_NAME;
    }
    if (rcode != 0) {
        return DNS_FAILED;
    }
    size_t at = HEADER_SIZE;
    size_t wanted = at; /* the name whose address is wanted */
    if (!skip_name(data, size, &at) || at + 4 > size) {
        return DNS_MALFORMED;
    }
    at += 4;
    const unsigned int answers = net_get16(data + 6);
    /* Answers may come in any order: go over them until no CNAME moves the
     * wanted name on. */
    for (unsigned int pass = 0; pass < 8; pass++) {
        size_t record = at;
        bool moved = false;
        for (unsigned int i = 0; i < answers; i++) {
            const size_t name = record;
            if (!skip_name(data, size, &record) || record + 10 > size) {
                return DNS_MALFORMED;
            }
            const unsigned int type = net_get16(data + record);
            const unsigned int class_ = net_get16(data + record + 2);
            const size_t length = net_get16(data + record + 8);
            const size_t rdata = record + 10;
            if (rdata + length > size) {
                return DNS_MALFORMED;
            }
            record = rdata + length;
            if (class_ != CLASS_IN || !same_name(data, size, name, wanted)) {
                continue;
            }
            if (type == TYPE_A && length == 4) {
                *ip = net_get32(data + rdata);
                return DNS_FOUND;
            }
            if (type == TYPE_CNAME && !moved) {
                wanted = rdata;
                moved = true;
            }
        }
        if (!moved) {
            break;
        }
    }
    return DNS_NO_ADDRESS;
}
