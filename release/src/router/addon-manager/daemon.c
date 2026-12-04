#include "addon_manager.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

static volatile sig_atomic_t am_stop;

static void on_signal(int sig)
{
    (void)sig;
    am_stop = 1;
}

int am_peer_is_root(int fd)
{
    struct ucred cred;
    socklen_t len = sizeof(cred);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0)
        return 0;
    return cred.uid == 0;
}

static int send_all(int fd, const char *buf, size_t len)
{
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, buf + off, len - off, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

static void send_error(int fd, const char *request_id, const char *code,
                       const char *message)
{
    json_t *resp = json_pack("{s:b,s:s,s:{s:s,s:s}}", "ok", 0,
                             "request_id", request_id ? request_id : "",
                             "error", "code", code ? code : E_INVALID,
                             "message", message ? message : "");
    char *dump;
    if (!resp)
        return;
    dump = json_dumps(resp, JSON_COMPACT | JSON_SORT_KEYS);
    json_decref(resp);
    if (!dump)
        return;
    send_all(fd, dump, strlen(dump));
    send_all(fd, "\n", 1);
    free(dump);
}

int am_handle_connection(am_ctx *ctx, int fd)
{
    char *buf = malloc(AM_MAX_REQUEST + 2);
    size_t used = 0;
    json_t *request;
    json_error_t jerr;
    const char *request_id;
    json_t *data;
    json_t *response;
    char *dump;
    am_error err;
    int rc = 0;

    if (!buf)
        return -1;
    for (;;) {
        ssize_t n = read(fd, buf + used, AM_MAX_REQUEST + 1 - used);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            free(buf);
            return -1;
        }
        if (n == 0)
            break;
        used += (size_t)n;
        if (memchr(buf, '\n', used))
            break;
        if (used > AM_MAX_REQUEST) {
            send_error(fd, "", E_INVALID, "Request exceeds 64 KiB");
            free(buf);
            return 0;
        }
    }
    if (used > AM_MAX_REQUEST) {
        send_error(fd, "", E_INVALID, "Request exceeds 64 KiB");
        free(buf);
        return 0;
    }
    buf[used] = '\0';
    {
        char *nl = strchr(buf, '\n');
        if (nl)
            *nl = '\0';
    }
    request = json_loads(buf, JSON_REJECT_DUPLICATES, &jerr);
    free(buf);
    if (!json_is_object(request)) {
        if (request)
            json_decref(request);
        send_error(fd, "", E_INVALID, "Request is not a JSON object");
        return 0;
    }
    request_id = am_json_str(request, "request_id");
    am_error_clear(&err);
    data = am_api_execute(ctx, request, &err);
    if (!data) {
        send_error(fd, request_id, err.set ? err.code : E_INVALID,
                   err.set ? err.message : "Operation failed");
        json_decref(request);
        return 0;
    }
    response = json_object();
    json_object_set_new(response, "ok", json_boolean(1));
    json_object_set_new(response, "request_id",
                        json_string(request_id ? request_id : ""));
    json_object_set_new(response, "data", data);
    dump = json_dumps(response, JSON_COMPACT | JSON_SORT_KEYS);
    json_decref(response);
    json_decref(request);
    if (!dump) {
        send_error(fd, request_id, E_IO, "Cannot serialize response");
        return -1;
    }
    if (strlen(dump) > AM_MAX_REQUEST) {
        free(dump);
        send_error(fd, request_id, E_IO, "Response exceeds 64 KiB");
        return -1;
    }
    rc = send_all(fd, dump, strlen(dump));
    if (rc == 0)
        rc = send_all(fd, "\n", 1);
    free(dump);
    return rc;
}

static int socket_open(am_ctx *ctx)
{
    struct sockaddr_un addr;
    char dir[AM_MAX_PATH];
    char *slash;
    int fd;

    if (strlen(ctx->socket_path) >= sizeof(addr.sun_path))
        return -1;
    snprintf(dir, sizeof(dir), "%s", ctx->socket_path);
    slash = strrchr(dir, '/');
    if (slash) {
        *slash = '\0';
        if (am_mkdir_p(dir, 0755) != 0)
            return -1;
    }
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    unlink(ctx->socket_path);
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", ctx->socket_path);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    if (chmod(ctx->socket_path, 0600) != 0 ||
        (!ctx->host_test && chown(ctx->socket_path, 0, 0) != 0)) {
        close(fd);
        unlink(ctx->socket_path);
        return -1;
    }
    if (listen(fd, 16) != 0) {
        close(fd);
        unlink(ctx->socket_path);
        return -1;
    }
    return fd;
}

int am_daemon_run(am_ctx *ctx)
{
    int listenfd;
    struct sigaction sa;
    am_error err;

    am_error_clear(&err);
    if (am_state_ensure(ctx) != 0) {
        fprintf(stderr, "addon-managerd: cannot initialize state: %s\n",
                strerror(errno));
        return 1;
    }
    if (am_job_recover(ctx, &err) != 0)
        fprintf(stderr, "addon-managerd: journal recovery: %s\n", err.message);
    listenfd = socket_open(ctx);
    if (listenfd < 0) {
        fprintf(stderr, "addon-managerd: cannot create socket %s: %s\n",
                ctx->socket_path, strerror(errno));
        return 1;
    }
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
    am_audit(ctx, "manager.start", json_pack("{s:s,s:s}", "version", AM_VERSION,
                                             "socket", ctx->socket_path));
    while (!am_stop) {
        struct pollfd pfd;
        int pr;
        pfd.fd = listenfd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        pr = poll(&pfd, 1, 250);
        if (pr < 0 && errno != EINTR) {
            if (am_stop)
                break;
            am_sleep_ms(100);
            continue;
        }
        if (pr > 0 && (pfd.revents & POLLIN)) {
            int cfd = accept(listenfd, NULL, NULL);
            if (cfd >= 0) {
                fcntl(cfd, F_SETFD, fcntl(cfd, F_GETFD, 0) | FD_CLOEXEC);
                if (!am_peer_is_root(cfd) && !ctx->host_test) {
                    send_error(cfd, "", E_AUTH, "Unix socket peer is not root");
                } else {
                    am_handle_connection(ctx, cfd);
                }
                close(cfd);
            }
        }
        am_job_process_next(ctx);
        am_service_tick(ctx);
    }
    am_service_shutdown(ctx);
    am_audit(ctx, "manager.stop", json_pack("{s:s}", "version", AM_VERSION));
    close(listenfd);
    unlink(ctx->socket_path);
    return 0;
}
