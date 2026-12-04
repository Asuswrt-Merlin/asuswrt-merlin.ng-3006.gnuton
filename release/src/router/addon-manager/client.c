#include "addon_manager.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

static int connect_unix(const char *path)
{
    int fd;
    struct sockaddr_un addr;
    struct timeval tv;

    if (!path || strlen(path) >= sizeof(addr.sun_path))
        return -1;
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    tv.tv_sec = 30;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

int am_client_write_request(int fd, json_t *request, am_error *err)
{
    char *dump;
    size_t len;
    size_t off = 0;

    if (!json_is_object(request)) {
        am_error_set(err, E_INVALID, "Request must be an object");
        return -1;
    }
    dump = json_dumps(request, JSON_COMPACT | JSON_SORT_KEYS);
    if (!dump) {
        am_error_set(err, E_IO, "Cannot serialize request");
        return -1;
    }
    len = strlen(dump);
    if (len > AM_MAX_REQUEST - 2) {
        free(dump);
        am_error_set(err, E_INVALID, "Request is too large");
        return -1;
    }
    while (off < len) {
        ssize_t n = write(fd, dump + off, len - off);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            free(dump);
            am_error_set(err, E_IO, "Cannot write to manager socket");
            return -1;
        }
        off += (size_t)n;
    }
    free(dump);
    if (write(fd, "\n", 1) != 1) {
        am_error_set(err, E_IO, "Cannot terminate manager request");
        return -1;
    }
    return 0;
}

json_t *am_client_read_response(int fd, am_error *err)
{
    char *buf = malloc(AM_MAX_REQUEST + 1);
    size_t used = 0;
    json_t *doc;
    json_error_t jerr;

    if (!buf) {
        am_error_set(err, E_IO, "Out of memory");
        return NULL;
    }
    while (used < AM_MAX_REQUEST) {
        ssize_t n = read(fd, buf + used, AM_MAX_REQUEST - used);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            free(buf);
            am_error_set(err, E_IO, "Cannot read manager response");
            return NULL;
        }
        if (n == 0)
            break;
        used += (size_t)n;
        if (memchr(buf, '\n', used))
            break;
    }
    buf[used] = '\0';
    if (!used) {
        free(buf);
        am_error_set(err, E_TIMEOUT, "Manager returned no response");
        return NULL;
    }
    {
        char *nl = strchr(buf, '\n');
        if (nl)
            *nl = '\0';
    }
    doc = json_loads(buf, JSON_REJECT_DUPLICATES, &jerr);
    free(buf);
    if (!json_is_object(doc)) {
        if (doc)
            json_decref(doc);
        am_error_set(err, E_IO, "Manager returned invalid JSON: %s", jerr.text);
        return NULL;
    }
    return doc;
}

json_t *am_client_request(const char *socket_path, json_t *request, am_error *err)
{
    int fd;
    json_t *response;

    fd = connect_unix(socket_path);
    if (fd < 0) {
        am_error_set(err, E_UNAVAILABLE, "Add-on manager is unavailable");
        return NULL;
    }
    if (am_client_write_request(fd, request, err) != 0) {
        close(fd);
        return NULL;
    }
    shutdown(fd, SHUT_WR);
    response = am_client_read_response(fd, err);
    close(fd);
    return response;
}

char *am_csrf_token_for_cookie(const char *secret_path, const char *cookie)
{
    unsigned char secret[32];
    unsigned char digest[32];
    char *buf = NULL;
    size_t len = 0;
    unsigned char *input = NULL;
    size_t inputlen;
    char *b64;
    size_t i;

    if (am_read_file(secret_path, &buf, &len, 128) != 0) {
        if (am_random_bytes(secret, sizeof(secret)) != 0)
            return NULL;
        {
            char hex[65];
            char dir[AM_MAX_PATH];
            char *slash;
            am_hex_encode(secret, sizeof(secret), hex, sizeof(hex));
            snprintf(dir, sizeof(dir), "%s", secret_path);
            slash = strrchr(dir, '/');
            if (slash) {
                *slash = '\0';
                if (am_mkdir_p(dir, 0700) != 0)
                    return NULL;
            }
            if (am_write_file_atomic(secret_path, hex, strlen(hex), 0600) != 0)
                return NULL;
        }
    } else {
        char *p = am_trim(buf);
        size_t n = strlen(p);
        unsigned int v;
        if (n != 64) {
            free(buf);
            return NULL;
        }
        for (i = 0; i < 32; i++) {
            if (sscanf(p + i * 2, "%2x", &v) != 1) {
                free(buf);
                return NULL;
            }
            secret[i] = (unsigned char)v;
        }
        free(buf);
    }
    inputlen = 32 + (cookie ? strlen(cookie) : 0);
    input = malloc(inputlen ? inputlen : 1);
    if (!input)
        return NULL;
    memcpy(input, secret, 32);
    if (cookie)
        memcpy(input + 32, cookie, strlen(cookie));
    am_sha256_buf(input, inputlen, digest);
    free(input);
    b64 = am_base64_encode(digest, sizeof(digest));
    if (!b64)
        return NULL;
    for (i = 0; b64[i]; i++) {
        if (b64[i] == '+')
            b64[i] = '-';
        else if (b64[i] == '/')
            b64[i] = '_';
        else if (b64[i] == '=') {
            b64[i] = '\0';
            break;
        }
    }
    return b64;
}
