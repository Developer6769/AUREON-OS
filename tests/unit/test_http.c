/*
 * tests/unit/test_http.c - Host tests for lib/net/http.c.
 */
#include "lib/net/http.h"

#include "unit_test.h"

#include <string.h>

static bool url_is(const char *text, const char *host, uint16_t port, const char *path)
{
    struct http_url url;
    if (!http_parse_url(text, &url)) {
        fprintf(stderr, "    \"%s\" refused\n", text);
        return false;
    }
    const bool same =
        strcmp(url.host, host) == 0 && url.port == port && strcmp(url.path, path) == 0;
    if (!same) {
        fprintf(stderr, "    \"%s\": host \"%s\" port %u path \"%s\"\n", text, url.host, url.port,
                url.path);
    }
    return same;
}

int main(void)
{
    CHECK_EQ(url_is("http://example.com", "example.com", 80, "/"), true);
    CHECK_EQ(url_is("HTTP://Example.com/", "Example.com", 80, "/"), true);
    CHECK_EQ(url_is("example.com/a/b.txt?x=1#top", "example.com", 80, "/a/b.txt?x=1"), true);
    CHECK_EQ(url_is("http://10.0.2.2:8000/hello.txt", "10.0.2.2", 8000, "/hello.txt"), true);
    CHECK_EQ(url_is("10.0.2.2:65535", "10.0.2.2", 65535, "/"), true);
    struct http_url url;
    const char *bad[] = {"https://example.com", "ftp://x/",        "http://",     "http:///x",
                         "http://a:0/",         "http://a:65536/", "http://a:/",  "http://a:12x/",
                         "http://user@host/",   "http://a b/",     "http://a/b c"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        CHECK_EQ(http_parse_url(bad[i], &url), false);
    }

    char request[300];
    CHECK_EQ(http_parse_url("http://10.0.2.2:8000/hello.txt", &url), true);
    size_t n = http_build_request(request, sizeof request, &url);
    const char expected[] = "GET /hello.txt HTTP/1.0\r\nHost: 10.0.2.2:8000\r\n"
                            "User-Agent: AUREON-OS\r\nAccept: */*\r\nConnection: close\r\n\r\n";
    CHECK_EQ(n, sizeof expected - 1);
    CHECK_EQ(strcmp(request, expected), 0);
    CHECK_EQ(http_parse_url("example.com", &url), true);
    n = http_build_request(request, sizeof request, &url);
    CHECK_EQ(strncmp(request, "GET / HTTP/1.0\r\nHost: example.com\r\nUser", 39), 0);
    CHECK_EQ(http_build_request(request, 20, &url), 0);

    struct http_response r;
    const char ok[] = "HTTP/1.0 200 OK\r\nServer: test\r\nContent-length:  1234\r\n\r\nbody";
    CHECK_EQ(http_parse_head(ok, sizeof ok - 1, &r), HTTP_HEAD_DONE);
    CHECK_EQ(r.status, 200);
    CHECK_EQ(r.content_length, 1234);
    CHECK_EQ(r.head_size, sizeof ok - 1 - 4);
    CHECK_EQ(r.chunked, false);
    CHECK_EQ(http_parse_head(ok, 30, &r), HTTP_HEAD_INCOMPLETE);
    const char bare[] = "HTTP/1.1 404\nTransfer-Encoding: gzip, chunked\n\n";
    CHECK_EQ(http_parse_head(bare, sizeof bare - 1, &r), HTTP_HEAD_DONE);
    CHECK_EQ(r.status, 404);
    CHECK_EQ(r.content_length, -1);
    CHECK_EQ(r.chunked, true);
    CHECK_EQ(r.head_size, sizeof bare - 1);
    const char *broken[] = {
        "HTTP/2 200 OK\r\n\r\n", "HTTP/1.0 2x0 OK\r\n\r\n", "SSH-2.0-OpenSSH\r\n\r\n",
        "HTTP/1.0 200 OK\r\nContent-Length: x\r\n\r\n", "HTTP/1.0 2000 OK\r\n\r\n"};
    for (size_t i = 0; i < sizeof broken / sizeof broken[0]; i++) {
        CHECK_EQ(http_parse_head(broken[i], strlen(broken[i]), &r), HTTP_HEAD_BAD);
    }
    {
        /* Requests, as a server reads them. */
        struct http_request req;
        static const char get[] = "GET /docs/a%20b.txt?x=1 HTTP/1.1\r\nHost: x\r\n\r\n";
        CHECK_EQ(http_parse_request(get, sizeof get - 1, &req), HTTP_HEAD_DONE);
        CHECK_EQ(strcmp(req.method, "GET"), 0);
        CHECK_EQ(strcmp(req.path, "/docs/a b.txt"), 0);
        CHECK_EQ(http_parse_request(get, sizeof get - 3, &req), HTTP_HEAD_INCOMPLETE);
        static const char bare_get[] = "GET / HTTP/1.0\n\n";
        CHECK_EQ(http_parse_request(bare_get, sizeof bare_get - 1, &req), HTTP_HEAD_DONE);
        CHECK_EQ(strcmp(req.path, "/"), 0);
        static const char post[] = "POST /form HTTP/1.1\r\n\r\n";
        CHECK_EQ(http_parse_request(post, sizeof post - 1, &req), HTTP_HEAD_DONE);
        CHECK_EQ(strcmp(req.method, "POST"), 0);
        static const char *const bad_requests[] = {
            "GET\r\n\r\n",
            "GET x HTTP/1.1\r\n\r\n",
            "GET /a%2 HTTP/1.1\r\n\r\n",
            "GET /a%zz HTTP/1.1\r\n\r\n",
            "GET /a%00b HTTP/1.1\r\n\r\n",
            "GET /a HTTP/2\r\n\r\n",
            "GET /a\r\n\r\n",
            "get /a HTTP/1.1\r\n\r\n",
            "TOOLONGMETHOD /a HTTP/1.1\r\n\r\n",
            " /a HTTP/1.1\r\n\r\n",
        };
        for (size_t k = 0; k < sizeof bad_requests / sizeof bad_requests[0]; k++) {
            CHECK_EQ(http_parse_request(bad_requests[k], strlen(bad_requests[k]), &req),
                     HTTP_HEAD_BAD);
        }
        static char long_path[HTTP_PATH_MAX + 40];
        memcpy(long_path, "GET /", 5);
        memset(long_path + 5, 'a', HTTP_PATH_MAX);
        memcpy(long_path + 5 + HTTP_PATH_MAX, " HTTP/1.0\r\n\r\n", 14);
        CHECK_EQ(http_parse_request(long_path, 5 + HTTP_PATH_MAX + 14, &req), HTTP_HEAD_BAD);
        memcpy(long_path + 4 + HTTP_PATH_MAX, " HTTP/1.0\r\n\r\n", 14); /* exactly the maximum */
        CHECK_EQ(http_parse_request(long_path, 4 + HTTP_PATH_MAX + 14, &req), HTTP_HEAD_DONE);
        CHECK_EQ(strlen(req.path), HTTP_PATH_MAX);

        CHECK_EQ(strcmp(http_content_type("index.html"), "text/html"), 0);
        CHECK_EQ(strcmp(http_content_type("README.TXT"), "text/plain"), 0);
        CHECK_EQ(strcmp(http_content_type("a.png"), "image/png"), 0);
        CHECK_EQ(strcmp(http_content_type("big.bin"), "application/octet-stream"), 0);
        CHECK_EQ(strcmp(http_content_type("html"), "application/octet-stream"), 0);
        CHECK_EQ(strcmp(http_reason(404), "Not Found"), 0);
        CHECK_EQ(strcmp(http_reason(200), "OK"), 0);
    }
    UNIT_TEST_MAIN_END("http");
}
