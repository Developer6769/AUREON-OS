/*
 * lib/net/http.c - HTTP/1.0 client text. See http.h.
 */
#include "lib/net/http.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

/* Whether `text` starts with `prefix`, case ignored. */
static bool starts_with(const char *text, size_t size, const char *prefix)
{
    size_t i = 0;
    for (; prefix[i] != '\0'; i++) {
        if (i >= size || lower(text[i]) != lower(prefix[i])) {
            return false;
        }
    }
    return true;
}

bool http_parse_url(const char *text, struct http_url *url)
{
    size_t length = 0;
    while (text[length] != '\0') {
        length++;
    }
    if (starts_with(text, length, "http://")) {
        text += 7;
    } else {
        for (size_t i = 0; text[i] != '\0' && text[i] != '/'; i++) {
            if (text[i] == ':' && text[i + 1] == '/' && text[i + 2] == '/') {
                return false; /* another scheme */
            }
        }
    }
    size_t n = 0;
    while (text[n] != '\0' && text[n] != ':' && text[n] != '/') {
        const char c = text[n];
        if (n >= HTTP_HOST_MAX || c == '@' || c == '?' || c == '#' || c <= ' ') {
            return false;
        }
        url->host[n] = c;
        n++;
    }
    if (n == 0) {
        return false;
    }
    url->host[n] = '\0';
    text += n;
    url->port = 80;
    if (*text == ':') {
        text++;
        uint32_t port = 0;
        int digits = 0;
        while (*text >= '0' && *text <= '9') {
            port = port * 10 + (uint32_t)(*text++ - '0');
            if (++digits > 5) {
                return false;
            }
        }
        if (digits == 0 || port == 0 || port > 65535) {
            return false;
        }
        url->port = (uint16_t)port;
    }
    if (*text != '\0' && *text != '/') {
        return false;
    }
    size_t p = 0;
    if (*text == '\0') {
        url->path[p++] = '/';
    }
    for (; *text != '\0' && *text != '#'; text++) {
        if (p >= HTTP_PATH_MAX || *text <= ' ') {
            return false;
        }
        url->path[p++] = *text;
    }
    url->path[p] = '\0';
    return true;
}

/* Append `text` at out[*n], if it fits. */
static bool add(char *out, size_t size, size_t *n, const char *text)
{
    for (; *text != '\0'; text++) {
        if (*n + 1 >= size) {
            return false;
        }
        out[(*n)++] = *text;
    }
    out[*n] = '\0';
    return true;
}

size_t http_build_request(char *out, size_t size, const struct http_url *url)
{
    char port[8];
    size_t digits = 0;
    char reversed[6];
    for (uint32_t p = url->port; p != 0; p /= 10) {
        reversed[digits++] = (char)('0' + p % 10);
    }
    port[0] = ':';
    for (size_t i = 0; i < digits; i++) {
        port[1 + i] = reversed[digits - 1 - i];
    }
    port[1 + digits] = '\0';
    size_t n = 0;
    const bool ok =
        size > 0 && add(out, size, &n, "GET ") && add(out, size, &n, url->path) &&
        add(out, size, &n, " HTTP/1.0\r\nHost: ") && add(out, size, &n, url->host) &&
        (url->port == 80 || add(out, size, &n, port)) &&
        add(out, size, &n, "\r\nUser-Agent: AUREON-OS\r\nAccept: */*\r\nConnection: close\r\n\r\n");
    return ok ? n : 0;
}

enum http_head http_parse_head(const char *data, size_t size, struct http_response *response)
{
    /* The end of the head: an empty line (CRLF CRLF, or LF LF). */
    size_t end = 0;
    bool found = false;
    for (size_t i = 0; i < size && !found; i++) {
        if (data[i] != '\n') {
            continue;
        }
        if (i + 1 < size && data[i + 1] == '\n') {
            end = i + 2;
            found = true;
        } else if (i + 2 < size && data[i + 1] == '\r' && data[i + 2] == '\n') {
            end = i + 3;
            found = true;
        }
    }
    if (!found) {
        return HTTP_HEAD_INCOMPLETE;
    }
    /* "HTTP/1.x NNN ..." */
    if (!starts_with(data, end, "HTTP/1.") || end < 12 || data[8] != ' ') {
        return HTTP_HEAD_BAD;
    }
    unsigned int status = 0;
    for (int i = 9; i < 12; i++) {
        if (data[i] < '0' || data[i] > '9') {
            return HTTP_HEAD_BAD;
        }
        status = status * 10 + (unsigned int)(data[i] - '0');
    }
    if (data[12] != ' ' && data[12] != '\r' && data[12] != '\n') {
        return HTTP_HEAD_BAD;
    }
    response->status = status;
    response->content_length = -1;
    response->chunked = false;
    response->head_size = end;
    /* The headers, one a line. */
    size_t line = 0;
    while (line < end && data[line] != '\n') {
        line++;
    }
    line++;
    while (line < end) {
        size_t stop = line;
        while (stop < end && data[stop] != '\n') {
            stop++;
        }
        const char *header = data + line;
        const size_t length = stop - line;
        if (starts_with(header, length, "content-length:")) {
            size_t i = 15;
            while (i < length && (header[i] == ' ' || header[i] == '\t')) {
                i++;
            }
            long long value = 0;
            size_t digits = 0;
            while (i < length && header[i] >= '0' && header[i] <= '9' && digits < 18) {
                value = value * 10 + (header[i++] - '0');
                digits++;
            }
            if (digits == 0) {
                return HTTP_HEAD_BAD;
            }
            response->content_length = value;
        } else if (starts_with(header, length, "transfer-encoding:")) {
            for (size_t i = 18; i + 7 <= length; i++) {
                if (starts_with(header + i, length - i, "chunked")) {
                    response->chunked = true;
                }
            }
        }
        line = stop + 1;
    }
    return HTTP_HEAD_DONE;
}

/* Where the blank line ending the head is, or 0 if it has not come. */
static size_t head_end(const char *data, size_t size)
{
    for (size_t i = 0; i + 1 < size; i++) {
        if (data[i] == '\n' && data[i + 1] == '\n') {
            return i + 2;
        }
        if (i + 3 < size && data[i] == '\r' && data[i + 1] == '\n' && data[i + 2] == '\r' &&
            data[i + 3] == '\n') {
            return i + 4;
        }
    }
    return 0;
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if ((c | 0x20) >= 'a' && (c | 0x20) <= 'f') {
        return (c | 0x20) - 'a' + 10;
    }
    return -1;
}

enum http_head http_parse_request(const char *data, size_t size, struct http_request *request)
{
    if (head_end(data, size) == 0) {
        return HTTP_HEAD_INCOMPLETE;
    }
    size_t i = 0, n = 0;
    while (i < size && data[i] >= 'A' && data[i] <= 'Z') {
        if (n == HTTP_METHOD_MAX) {
            return HTTP_HEAD_BAD;
        }
        request->method[n++] = data[i++];
    }
    request->method[n] = '\0';
    if (n == 0 || i >= size || data[i++] != ' ' || i >= size || data[i] != '/') {
        return HTTP_HEAD_BAD;
    }
    n = 0;
    bool query = false;
    for (; i < size && data[i] != ' ' && data[i] != '\r' && data[i] != '\n'; i++) {
        char c = data[i];
        if (c == '?') {
            query = true;
        }
        if (query) {
            continue;
        }
        if (c == '%') {
            const int high = i + 2 < size ? hex_digit(data[i + 1]) : -1;
            const int low = i + 2 < size ? hex_digit(data[i + 2]) : -1;
            if (high < 0 || low < 0 || (high == 0 && low == 0)) {
                return HTTP_HEAD_BAD;
            }
            c = (char)(high * 16 + low);
            i += 2;
        }
        if (n == HTTP_PATH_MAX) {
            return HTTP_HEAD_BAD;
        }
        request->path[n++] = c;
    }
    request->path[n] = '\0';
    static const char version[] = " HTTP/1.";
    for (size_t k = 0; version[k] != '\0'; k++, i++) {
        if (i >= size || data[i] != version[k]) {
            return HTTP_HEAD_BAD;
        }
    }
    return HTTP_HEAD_DONE;
}

static bool ends_with(const char *name, const char *suffix)
{
    size_t n = 0, s = 0;
    while (name[n] != '\0') {
        n++;
    }
    while (suffix[s] != '\0') {
        s++;
    }
    if (s > n) {
        return false;
    }
    for (size_t i = 0; i < s; i++) {
        const char c = name[n - s + i];
        if ((c >= 'A' && c <= 'Z' ? (char)(c | 0x20) : c) != suffix[i]) {
            return false;
        }
    }
    return true;
}

const char *http_content_type(const char *name)
{
    static const struct {
        const char *suffix, *type;
    } types[] = {
        {".html", "text/html"}, {".htm", "text/html"},      {".txt", "text/plain"},
        {".css", "text/css"},   {".js", "text/javascript"}, {".json", "application/json"},
        {".png", "image/png"},  {".jpg", "image/jpeg"},     {".jpeg", "image/jpeg"},
        {".gif", "image/gif"},  {".svg", "image/svg+xml"},  {".md", "text/plain"},
        {".c", "text/plain"},   {".h", "text/plain"},
    };
    for (size_t i = 0; i < sizeof types / sizeof types[0]; i++) {
        if (ends_with(name, types[i].suffix)) {
            return types[i].type;
        }
    }
    return "application/octet-stream";
}

const char *http_reason(unsigned int status)
{
    switch (status) {
    case 200:
        return "OK";
    case 400:
        return "Bad Request";
    case 403:
        return "Forbidden";
    case 404:
        return "Not Found";
    case 405:
        return "Method Not Allowed";
    case 413:
        return "Payload Too Large";
    case 500:
        return "Internal Server Error";
    }
    return "Unknown";
}
