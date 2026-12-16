/*
 * lib/http.h - An HTTP/1.0 client's text: URLs, the GET request, and the
 * head of the response.
 *
 * Pure computation, also compiled into the host-side unit tests
 * (tests/unit/test_http.c).
 */
#ifndef AUREON_LIB_HTTP_H
#define AUREON_LIB_HTTP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HTTP_HOST_MAX 253
#define HTTP_PATH_MAX 1024

struct http_url {
    char host[HTTP_HOST_MAX + 1];
    uint16_t port;
    char path[HTTP_PATH_MAX + 1]; /* starts with '/' */
};

/* "http://host[:port][/path]" (the scheme is optional; only http). */
bool http_parse_url(const char *text, struct http_url *url);

/* The GET request for `url`. Its length, or 0 if it does not fit. */
size_t http_build_request(char *out, size_t size, const struct http_url *url);

enum http_head {
    HTTP_HEAD_DONE,
    HTTP_HEAD_INCOMPLETE, /* no blank line yet */
    HTTP_HEAD_BAD,
};

struct http_response {
    unsigned int status;      /* 200 */
    long long content_length; /* -1 without a Content-Length */
    size_t head_size;         /* bytes up to the body */
    bool chunked;             /* Transfer-Encoding: chunked, which is not read here */
};

/* Read the status line and headers at the start of `data`. */
enum http_head http_parse_head(const char *data, size_t size, struct http_response *response);

#endif /* AUREON_LIB_HTTP_H */
