/*
 * user/net/fetch.c - Fetch a web page over HTTP/1.0 through the socket calls:
 *
 *   fetch http://host[:port]/path
 *
 * The body goes to standard output (so `fetch URL > file` saves it); a
 * status other than 2xx is reported and the status is 1.
 */
#include "aureon.h"

#define HOST_MAX 128

/* Split `url` into host, port and path; false if it is not http://. */
static int parse_url(const char *url, char *host, unsigned int *port, const char **path)
{
    if (strncmp(url, "http://", 7) != 0) {
        return 0;
    }
    const char *at = url + 7;
    size_t n = 0;
    while (at[n] != '\0' && at[n] != ':' && at[n] != '/') {
        if (n + 1 >= HOST_MAX) {
            return 0;
        }
        host[n] = at[n];
        n++;
    }
    host[n] = '\0';
    at += n;
    *port = 80;
    if (*at == ':') {
        long value = 0;
        for (at++; *at >= '0' && *at <= '9'; at++) {
            value = value * 10 + (*at - '0');
            if (value > 65535) {
                return 0;
            }
        }
        *port = (unsigned int)value;
    }
    *path = *at == '/' ? at : "/";
    return n > 0 && *port > 0 && (*at == '\0' || *at == '/');
}

static int send_all(long fd, const char *text)
{
    return write_fd(fd, text, strlen(text)) == (long)strlen(text);
}

int main(int argc, char **argv)
{
    char host[HOST_MAX];
    unsigned int port;
    const char *path;
    if (argc != 2 || !parse_url(argv[1], host, &port, &path)) {
        print("usage: fetch http://host[:port]/path\n");
        return 2;
    }
    const long fd = connect(host, port);
    if (fd < 0) {
        print_error("fetch", host, fd);
        return 1;
    }
    if (!send_all(fd, "GET ") || !send_all(fd, path) || !send_all(fd, " HTTP/1.0\r\nHost: ") ||
        !send_all(fd, host) || !send_all(fd, "\r\nConnection: close\r\n\r\n")) {
        print("fetch: the request could not be sent\n");
        close(fd);
        return 1;
    }
    /* The status line, then headers up to an empty line, then the body. */
    char status[128];
    size_t status_length = 0;
    int line = 0;          /* 0: the status line; then the headers */
    int line_empty = 1;    /* nothing but '\r' on this header line yet */
    int in_body = 0, ok = 0;
    char block[512];
    long got;
    while ((got = read(fd, block, sizeof block)) > 0) {
        long i = 0;
        for (; !in_body && i < got; i++) {
            const char c = block[i];
            if (line == 0 && c != '\n' && c != '\r' && status_length + 1 < sizeof status) {
                status[status_length++] = c;
            }
            if (c == '\n') {
                if (line > 0 && line_empty) {
                    in_body = 1;
                }
                line++;
                line_empty = 1;
            } else if (c != '\r') {
                line_empty = 0;
            }
        }
        if (line > 0 && status_length > 0) {
            status[status_length] = '\0';
            /* "HTTP/1.x 2.." */
            ok = status_length >= 12 && strncmp(status, "HTTP/1.", 7) == 0 && status[9] == '2';
            if (!ok) {
                print("fetch: ");
                print(status);
                print("\n");
                close(fd);
                return 1;
            }
        }
        if (in_body && i < got) {
            write(block + i, (size_t)(got - i));
        }
    }
    close(fd);
    if (got < 0) {
        print_error("fetch", host, got);
        return 1;
    }
    if (!in_body) {
        print("fetch: the reply ended before its body\n");
        return 1;
    }
    return 0;
}
