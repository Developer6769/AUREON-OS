/*
 * lib/net/http.h - An HTTP/1.0 client's text: URLs, the GET request, and the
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

/* The server side. */
#define HTTP_METHOD_MAX 7

struct http_request {
    char method[HTTP_METHOD_MAX + 1]; /* "GET" */
    char path[HTTP_PATH_MAX + 1];     /* decoded (%41 is 'A'), without ?query */
};

/*
 * The request line at the start of `data`, once the whole head (up to a
 * blank line) is there: "GET /path HTTP/1.x". HTTP_HEAD_BAD for anything
 * else, a path not starting with '/', a bad %-escape or a NUL in it.
 */
enum http_head http_parse_request(const char *data, size_t size, struct http_request *request);

/* "text/html", "text/plain", ... from a file name's extension. */
const char *http_content_type(const char *name);

/* "OK", "Not Found", ... for a status code. */
const char *http_reason(unsigned int status);

#endif /* AUREON_LIB_HTTP_H */
