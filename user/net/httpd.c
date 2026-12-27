/*
 * user/net/httpd.c - A small web server: the files of one directory.
 *
 *   httpd [directory [port]]     (/ and 80 if not given)
 *
 * GET and HEAD, one connection at a time; a directory shows its index.html,
 * or a list of what is in it. Requests come from anyone who can reach the
 * port, so the program gives up changing files, starting programs, new
 * connections and, run by root, files that not every user may read, before it
 * reads the first one.
 */
#include "aureon.h"
#include "lib/net/http.h"
#include "lib/fs/path.h"

#define REQUEST_MAX 2048
#define TIMEOUT_MS  5000 /* for the whole request to arrive */

static struct http_request request;

/* Text on its way to `fd`, sent in blocks. */
static struct {
    long fd;
    int failed;
    unsigned long sent;
    size_t used;
    char data[1024];
} out;

static void flush(void)
{
    if (out.used > 0 && !out.failed) {
        out.failed = write_fd(out.fd, out.data, out.used) != (long)out.used;
    }
    out.used = 0;
}

static void begin(long fd)
{
    out.fd = fd;
    out.failed = 0;
    out.used = 0;
    out.sent = 0;
}

static void add(const char *text)
{
    for (; *text != '\0'; text++) {
        if (out.used == sizeof out.data) {
            flush();
        }
        out.data[out.used++] = *text;
        out.sent++;
    }
}

static void add_number(unsigned long value)
{
    char digits[21];
    size_t at = sizeof digits - 1;
    digits[at] = '\0';
    do {
        digits[--at] = (char)('0' + value % 10);
        value /= 10;
    } while (value > 0);
    add(digits + at);
}

/* Text inside HTML, also in a quoted attribute. */
static void add_escaped(const char *text)
{
    for (; *text != '\0'; text++) {
        const char one[2] = {*text, '\0'};
        add(*text == '<'   ? "&lt;"
            : *text == '>' ? "&gt;"
            : *text == '&' ? "&amp;"
            : *text == '"' ? "&quot;"
                           : one);
    }
}

/* A path in a link: whatever is not plain is written as %XX. */
static void add_link(const char *text)
{
    static const char hex[] = "0123456789ABCDEF";
    for (; *text != '\0'; text++) {
        const unsigned char c = (unsigned char)*text;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            strchr("/._-~", c) != NULL) {
            const char one[2] = {(char)c, '\0'};
            add(one);
        } else {
            const char code[4] = {'%', hex[c >> 4], hex[c & 15], '\0'};
            add(code);
        }
    }
}

/* The reply's head; `size` is -1 if not known, and the end of the
 * connection then ends the body. */
static void add_head(unsigned int status, const char *type, long size)
{
    add("HTTP/1.0 ");
    add_number(status);
    add(" ");
    add(http_reason(status));
    add("\r\nServer: AUREON-OS\r\nConnection: close\r\nContent-Type: ");
    add(type);
    if (size >= 0) {
        add("\r\nContent-Length: ");
        add_number((unsigned long)size);
    }
    add("\r\n\r\n");
    out.sent = 0; /* counts the body */
}

static unsigned int send_error(unsigned int status, int head_only)
{
    add_head(status, "text/html", -1);
    if (!head_only) {
        add("<!DOCTYPE html>\n<title>");
        add_number(status);
        add("</title>\n<h1>");
        add_number(status);
        add(" ");
        add(http_reason(status));
        add("</h1>\n");
    }
    out.sent = 0; /* no file was sent */
    return status;
}

static unsigned int error_status(long error)
{
    return error == ERR_DENIED ? 403 : error == ERR_NOT_FOUND || error == ERR_NOT_DIR ? 404 : 500;
}

static unsigned int send_listing(const char *path, int head_only)
{
    const long directory = open(path, OPEN_DIRECTORY);
    if (directory < 0) {
        return send_error(error_status(directory), head_only);
    }
    add_head(200, "text/html", -1);
    if (head_only) {
        close(directory);
        return 200;
    }
    add("<!DOCTYPE html>\n<title>Index of ");
    add_escaped(request.path);
    add("</title>\n<h1>Index of ");
    add_escaped(request.path);
    add("</h1>\n<ul>\n");
    const size_t length = strlen(request.path);
    const int slash = length > 0 && request.path[length - 1] == '/';
    char name[PATH_MAX_LENGTH + 2];
    long got;
    while (!out.failed && (got = readdir(directory, name, sizeof name)) > 0) {
        add("<li><a href=\"");
        add_link(request.path);
        add(slash ? "" : "/");
        add_link(name);
        add("\">");
        add_escaped(name);
        add("</a>");
        char file[PATH_MAX_LENGTH + 1];
        struct file_stat st;
        if (name[got - 1] != '/' && path_resolve(path, name, file, sizeof file) &&
            stat(file, &st) == 0) {
            add(" ");
            add_number(st.size);
            add(" bytes");
        }
        add("</li>\n");
    }
    add("</ul>\n<p>AUREON OS httpd</p>\n");
    close(directory);
    return 200;
}

static unsigned int send_file(const char *path, unsigned long size, int head_only)
{
    const long file = open(path, OPEN_READ);
    if (file < 0) {
        return send_error(error_status(file), head_only);
    }
    add_head(200, http_content_type(path), (long)size);
    flush();
    static char block[16384];
    /* No more than was promised, if the file has grown since. */
    while (!head_only && !out.failed && out.sent < size) {
        const unsigned long left = size - out.sent;
        const long got = read(file, block, left < sizeof block ? left : sizeof block);
        if (got <= 0) {
            break; /* cut short: the client sees fewer bytes than announced */
        }
        out.failed = write_fd(out.fd, block, (size_t)got) != got;
        out.sent += out.failed ? 0 : (unsigned long)got;
    }
    close(file);
    return 200;
}

/* Answer the request on `fd`: the status sent. */
static unsigned int serve(long fd, const char *root)
{
    static char head[REQUEST_MAX];
    size_t used = 0;
    enum http_head parsed = HTTP_HEAD_INCOMPLETE;
    const unsigned long start = time_ms();
    /* Each read ends after TIMEOUT_MS; a client that sends a byte now and
     * then does not get longer either. */
    while (parsed == HTTP_HEAD_INCOMPLETE && used < sizeof head && time_ms() - start < TIMEOUT_MS) {
        const long got = read(fd, head + used, sizeof head - used);
        if (got <= 0) {
            break;
        }
        used += (size_t)got;
        parsed = http_parse_request(head, used, &request);
    }
    if (parsed != HTTP_HEAD_DONE) {
        request.method[0] = request.path[0] = '\0'; /* maybe half read: not logged */
        return send_error(used == sizeof head ? 413 : 400, 0);
    }
    const int head_only = strcmp(request.method, "HEAD") == 0;
    if (!head_only && strcmp(request.method, "GET") != 0) {
        return send_error(405, 0);
    }
    char path[PATH_MAX_LENGTH + 1];
    if (!path_resolve(root, request.path[1] != '\0' ? request.path + 1 : ".", path, sizeof path) ||
        !path_within(path, root)) {
        return send_error(403, head_only);
    }
    struct file_stat st;
    const long error = stat(path, &st);
    if (error != 0) {
        return send_error(error_status(error), head_only);
    }
    if (st.directory) {
        char index[PATH_MAX_LENGTH + 1];
        struct file_stat index_st;
        if (!path_resolve(path, "index.html", index, sizeof index) || stat(index, &index_st) != 0 ||
            index_st.directory) {
            return send_listing(path, head_only);
        }
        return send_file(index, index_st.size, head_only);
    }
    return send_file(path, st.size, head_only);
}

/* "httpd: 200 GET /path (12 bytes)". The path is the client's text: what
 * could steer the terminal is shown as '?'. */
static void log_request(unsigned int status)
{
    for (char *c = request.path; *c != '\0'; c++) {
        if (*c < ' ' || *c > '~') {
            *c = '?';
        }
    }
    print("httpd: ");
    print_number(status);
    print(" ");
    print(request.method[0] != '\0' ? request.method : "-");
    print(" ");
    print(request.path[0] != '\0' ? request.path : "-");
    print(" (");
    print_number(out.sent);
    print(" bytes)\n");
}

int main(int argc, char **argv)
{
    const char *directory = argc > 1 ? argv[1] : "/";
    const long port = argc > 2 ? parse_number(argv[2]) : 80;
    if (argc > 3 || port < 1 || port > 65535) {
        print("usage: httpd [directory [port]]   (the port is 1 to 65535)\n");
        return 2;
    }
    char root[PATH_MAX_LENGTH + 1];
    long error = chdir(directory);
    if (error == 0) {
        error = getcwd(root, sizeof root);
    }
    if (error < 0) {
        print_error("httpd", directory, error);
        return 1;
    }
    const long listener = listen((unsigned int)port);
    if (listener < 0) {
        print_error("httpd", "cannot listen", listener);
        return 1;
    }
    const unsigned long all = DENY_WRITE | DENY_NETWORK | DENY_SPAWN | DENY_ROOT | DENY_SCREEN;
    if (restrict_rights(all, all) != 0) {
        print("httpd: could not give up its rights\n");
        return 1;
    }
    const long served = open(root, OPEN_DIRECTORY);
    if (served < 0) {
        print_error("httpd", root, served);
        return 1;
    }
    close(served);
    print("httpd: serving ");
    print(root);
    print(" on port ");
    print_number((unsigned long)port);
    print(" (Ctrl+C stops)\n");
    /* shortcut: one connection at a time, until accept can be waited on
     * together with reads. */
    for (;;) {
        const long fd = accept(listener, TIMEOUT_MS);
        if (fd < 0) {
            print_error("httpd", "accept", fd);
            return 1;
        }
        begin(fd);
        const unsigned int status = serve(fd, root);
        flush();
        close(fd);
        log_request(status);
    }
}
