#include "addon_manager.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int https_url_ok(const char *url, char *host, size_t hostlen)
{
    const char *p, *end;
    size_t n;

    if (!url || strncmp(url, "https://", 8) != 0 || strlen(url) > 2048)
        return 0;
    if (strchr(url, '@'))
        return 0;
    p = url + 8;
    end = strpbrk(p, "/?#");
    n = end ? (size_t)(end - p) : strlen(p);
    if (n == 0 || n >= hostlen)
        return 0;
    memcpy(host, p, n);
    host[n] = '\0';
    if (strchr(host, ':'))
        *strchr(host, ':') = '\0';
    return host[0] != '\0';
}

static int host_allowlisted(am_ctx *ctx, const char *host)
{
    const char *list = getenv("ADDON_MANAGER_ALLOWED_HOSTS");
    const char *p;

    if (!list || !*list) {
        /* Fail closed in production. Host tests must name an allowlist. */
        return ctx->host_test && getenv("ADDON_MANAGER_ALLOW_ANY_HOST") != NULL;
    }
    p = list;
    while (*p) {
        const char *comma = strchr(p, ',');
        size_t n = comma ? (size_t)(comma - p) : strlen(p);
        while (n > 0 && isspace((unsigned char)p[n - 1]))
            n--;
        while (n > 0 && isspace((unsigned char)*p)) {
            p++;
            n--;
        }
        if (n == strlen(host) && !strncasecmp(p, host, n))
            return 1;
        if (!comma)
            break;
        p = comma + 1;
    }
    return 0;
}

static int run_curl(am_ctx *ctx, const char *url, const char *tmp, size_t max,
                    char *effective, size_t efflen, am_error *err)
{
    int pipefd[2];
    pid_t pid;
    int status;
    size_t used = 0;
    const char *curl = getenv("ADDON_MANAGER_CURL_BIN");
    char maxbuf[32], timeoutbuf[32];
    char *argv[24];
    int argc = 0;

    if (!curl || !*curl) {
        if (access("/usr/sbin/curl", X_OK) == 0)
            curl = "/usr/sbin/curl";
        else
            curl = "/usr/bin/curl";
    }
    if (access(curl, X_OK) != 0) {
        am_error_set(err, E_UNSUPPORTED,
                     "No HTTPS downloader is available (%s); stage the file locally",
                     curl);
        return -1;
    }
    if (pipe(pipefd) != 0) {
        am_error_set(err, E_IO, "Cannot create downloader pipe");
        return -1;
    }
    pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        am_error_set(err, E_IO, "Cannot fork downloader");
        return -1;
    }
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        snprintf(maxbuf, sizeof(maxbuf), "%zu", max);
        snprintf(timeoutbuf, sizeof(timeoutbuf), "%d",
                 (int)(max / (1024 * 1024) + 30));
        argv[argc++] = (char *)curl;
        argv[argc++] = "--silent";
        argv[argc++] = "--show-error";
        argv[argc++] = "--fail";
        argv[argc++] = "--location";
        argv[argc++] = "--max-redirs";
        argv[argc++] = "5";
        argv[argc++] = "--proto";
        argv[argc++] = "=https";
        argv[argc++] = "--proto-redir";
        argv[argc++] = "=https";
        argv[argc++] = "--connect-timeout";
        argv[argc++] = "15";
        argv[argc++] = "--max-time";
        argv[argc++] = timeoutbuf;
        argv[argc++] = "--max-filesize";
        argv[argc++] = maxbuf;
        argv[argc++] = "--output";
        argv[argc++] = (char *)tmp;
        argv[argc++] = "--write-out";
        argv[argc++] = "%{url_effective}";
        argv[argc++] = (char *)url;
        argv[argc] = NULL;
        execv(curl, argv);
        _exit(127);
    }
    close(pipefd[1]);
    while (used < efflen - 1) {
        ssize_t n = read(pipefd[0], effective + used, efflen - 1 - used);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (n == 0)
            break;
        used += (size_t)n;
    }
    effective[used] = '\0';
    close(pipefd[0]);
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            am_error_set(err, E_IO, "waitpid failed");
            return -1;
        }
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        am_error_set(err, E_IO, "HTTPS downloader failed (%d)",
                     WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        return -1;
    }
    return 0;
}

int am_http_get_to_file(am_ctx *ctx, const char *url, const char *dst,
                        size_t max, am_error *err)
{
    char host[256], effhost[256];
    char tmp[AM_MAX_PATH], effective[2048];
    struct stat st;
    int rc;

    (void)ctx;
    if (!https_url_ok(url, host, sizeof(host))) {
        am_error_set(err, E_INVALID, "Only HTTPS URLs without userinfo are allowed");
        return -1;
    }
    if (!host_allowlisted(ctx, host)) {
        am_error_set(err, E_PERMISSION, "Download host is not allowlisted");
        return -1;
    }
    if (!dst || strlen(dst) + 32 >= sizeof(tmp)) {
        am_error_set(err, E_INVALID, "Invalid download destination");
        return -1;
    }
    snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", dst, (long)getpid());
    unlink(tmp);
    effective[0] = '\0';
    rc = run_curl(ctx, url, tmp, max, effective, sizeof(effective), err);
    if (rc != 0) {
        unlink(tmp);
        return -1;
    }
    if (!https_url_ok(effective, effhost, sizeof(effhost)) ||
        !host_allowlisted(ctx, effhost)) {
        unlink(tmp);
        am_error_set(err, E_PERMISSION, "Redirect left the HTTPS allowlist");
        return -1;
    }
    if (lstat(tmp, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size <= 0 || (size_t)st.st_size > max) {
        unlink(tmp);
        am_error_set(err, E_HASH, "Downloaded artifact size is invalid");
        return -1;
    }
    if (chmod(tmp, 0600) != 0 || rename(tmp, dst) != 0) {
        unlink(tmp);
        am_error_set(err, E_IO, "Cannot commit downloaded file");
        return -1;
    }
    am_audit(ctx, "net.download", json_pack("{s:s,s:I}", "url", url,
                                            "size", (json_int_t)st.st_size));
    return 0;
}
