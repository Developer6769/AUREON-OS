/*
 * tests/unit/test_http.c - Host tests for lib/http.c.
 */
#include "lib/http.h"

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
    UNIT_TEST_MAIN_END("http");
}
