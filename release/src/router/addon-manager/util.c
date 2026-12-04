#include "addon_manager.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

#include <openssl/evp.h>

void am_error_clear(am_error *err)
{
    if (!err)
        return;
    err->set = 0;
    err->code[0] = '\0';
    err->message[0] = '\0';
}

void am_error_set(am_error *err, const char *code, const char *fmt, ...)
{
    va_list ap;
    if (!err)
        return;
    err->set = 1;
    snprintf(err->code, sizeof(err->code), "%s", code ? code : E_INVALID);
    if (fmt) {
        va_start(ap, fmt);
        vsnprintf(err->message, sizeof(err->message), fmt, ap);
        va_end(ap);
    } else {
        err->message[0] = '\0';
    }
}

static int am_copy_string(char *dst, size_t dstlen, const char *src)
{
    if (!dst || dstlen == 0)
        return -1;
    if (!src)
        src = "";
    if (strlen(src) >= dstlen)
        return -1;
    snprintf(dst, dstlen, "%s", src);
    return 0;
}

static const char *am_env_or(const char *name, const char *def)
{
    const char *v = getenv(name);
    return (v && *v) ? v : def;
}

int am_ctx_init(am_ctx *ctx, const char *state_root, const char *storage_root,
                const char *socket_path, int host_test)
{
    memset(ctx, 0, sizeof(*ctx));
    ctx->host_test = host_test;
    ctx->host_uid = (host_test ? (int)geteuid() : 0);
    ctx->started = time(NULL);

    if (am_copy_string(ctx->state_root, sizeof(ctx->state_root),
                       state_root ? state_root : am_env_or("ADDON_MANAGER_ROOT",
                                                           "/jffs/addons/.manager")) != 0)
        return -1;
    if (am_copy_string(ctx->storage_root, sizeof(ctx->storage_root),
                       storage_root ? storage_root : am_env_or("ADDON_MANAGER_STORAGE",
                                                               "/opt/.merlin-addons")) != 0)
        return -1;
    if (am_copy_string(ctx->socket_path, sizeof(ctx->socket_path),
                       socket_path ? socket_path : am_env_or("ADDON_MANAGER_SOCKET",
                                                             "/var/run/addon-manager.sock")) != 0)
        return -1;

    am_copy_string(ctx->line, sizeof(ctx->line), AM_FW_LINE);
    snprintf(ctx->server_secret_path, sizeof(ctx->server_secret_path),
             "%s/httpd-csrf.key", ctx->state_root);

    memset(&ctx->settings, 0, sizeof(ctx->settings));
    am_copy_string(ctx->settings.line, sizeof(ctx->settings.line), AM_FW_LINE);
    am_copy_string(ctx->settings.channel, sizeof(ctx->settings.channel), "stable");
    am_copy_string(ctx->settings.auto_update, sizeof(ctx->settings.auto_update), "security");
    ctx->settings.refresh_hours = 24;
    am_copy_string(ctx->settings.trusted_key_dir, sizeof(ctx->settings.trusted_key_dir),
                   host_test ? "./trusted-keys" : "/rom/addons/trusted-keys");
    am_copy_string(ctx->settings.storage_root, sizeof(ctx->settings.storage_root),
                   ctx->storage_root);
    am_copy_string(ctx->settings.opkg_status, sizeof(ctx->settings.opkg_status),
                   host_test ? "/opt/lib/opkg/status" : "/opt/lib/opkg/status");
    am_copy_string(ctx->settings.opkg_lock, sizeof(ctx->settings.opkg_lock),
                   host_test ? "/opt/lib/opkg/lock" : "/opt/lib/opkg/lock");
    am_copy_string(ctx->settings.opkg_bin, sizeof(ctx->settings.opkg_bin),
                   host_test ? "opkg" : "/opt/bin/opkg");
    am_copy_string(ctx->settings.iptables_bin, sizeof(ctx->settings.iptables_bin),
                   "/usr/sbin/iptables");
    am_copy_string(ctx->settings.ip6tables_bin, sizeof(ctx->settings.ip6tables_bin),
                   "/usr/sbin/ip6tables");
    am_copy_string(ctx->settings.dnsmasq_bin, sizeof(ctx->settings.dnsmasq_bin),
                   host_test ? "dnsmasq" : "/usr/sbin/dnsmasq");
    am_copy_string(ctx->settings.dnsmasq_conf, sizeof(ctx->settings.dnsmasq_conf),
                   host_test ? "/etc/dnsmasq.conf" : "/etc/dnsmasq.conf");
    snprintf(ctx->settings.dns_include_dir, sizeof(ctx->settings.dns_include_dir),
             "%s/dnsmasq.d", ctx->state_root);
    /*
     * Safe v1 default. Deployments can narrow or replace this through the
     * environment; an explicitly empty value is not treated as "allow any".
     */
    if (!getenv("ADDON_MANAGER_ALLOWED_HOSTS"))
        setenv("ADDON_MANAGER_ALLOWED_HOSTS",
               "catalog.asuswrt-merlin.net,github.com,objects.githubusercontent.com,raw.githubusercontent.com",
               1);
    return 0;
}

int am_mkdir_p(const char *path, mode_t mode)
{
    char tmp[AM_MAX_PATH];
    size_t len;
    char *p;

    if (!path || !*path)
        return -1;
    if (strlen(path) >= sizeof(tmp)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    snprintf(tmp, sizeof(tmp), "%s", path);
    len = strlen(tmp);
    while (len > 1 && tmp[len - 1] == '/')
        tmp[--len] = '\0';
    for (p = tmp + 1; *p; p++) {
        if (*p != '/')
            continue;
        *p = '\0';
        if (mkdir(tmp, mode) != 0 && errno != EEXIST)
            return -1;
        *p = '/';
    }
    if (mkdir(tmp, mode) != 0 && errno != EEXIST)
        return -1;
    return 0;
}

int am_mkdir_p_at(int basefd, const char *rel, mode_t mode)
{
    char tmp[AM_MAX_PATH];
    char *p;
    int fd;

    if (!rel || !*rel || strlen(rel) >= sizeof(tmp))
        return -1;
    snprintf(tmp, sizeof(tmp), "%s", rel);
    for (p = tmp; *p; p++) {
        if (*p != '/')
            continue;
        *p = '\0';
        if (*tmp && mkdirat(basefd, tmp, mode) != 0 && errno != EEXIST)
            return -1;
        *p = '/';
    }
    if (*tmp && mkdirat(basefd, tmp, mode) != 0 && errno != EEXIST)
        return -1;
    fd = openat(basefd, tmp, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    return fd;
}

int am_write_file(const char *path, const void *buf, size_t len, mode_t mode)
{
    int fd;
    const unsigned char *p = buf;
    size_t left = len;

    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, mode);
    if (fd < 0)
        return -1;
    if (fchmod(fd, mode) != 0) {
        close(fd);
        return -1;
    }
    while (left > 0) {
        ssize_t n = write(fd, p, left);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            close(fd);
            return -1;
        }
        p += n;
        left -= (size_t)n;
    }
    if (fsync(fd) != 0) {
        close(fd);
        return -1;
    }
    if (close(fd) != 0)
        return -1;
    return 0;
}

int am_fsync_dir(const char *path)
{
    int fd;
    int rc;

    fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    rc = fsync(fd);
    if (rc != 0 && (errno == EINVAL || errno == ENOTSUP))
        rc = 0;
    close(fd);
    return rc;
}

int am_write_file_atomic(const char *path, const void *buf, size_t len, mode_t mode)
{
    char tmp[AM_MAX_PATH];
    char dir[AM_MAX_PATH];
    char *slash;
    int rc;

    if (!path || strlen(path) + 32 >= sizeof(tmp)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    snprintf(dir, sizeof(dir), "%s", path);
    slash = strrchr(dir, '/');
    if (slash)
        *slash = '\0';
    else
        snprintf(dir, sizeof(dir), ".");
    snprintf(tmp, sizeof(tmp), "%s/.tmp.%ld.%u", dir, (long)getpid(), (unsigned)rand());
    if (am_write_file(tmp, buf, len, mode) != 0) {
        unlink(tmp);
        return -1;
    }
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    rc = am_fsync_dir(dir);
    return rc;
}

int am_read_fd_all(int fd, char **buf, size_t *len, size_t max)
{
    size_t cap = 4096;
    size_t used = 0;
    char *out;

    if (!buf || !len) {
        errno = EINVAL;
        return -1;
    }
    out = malloc(cap + 1);
    if (!out)
        return -1;
    for (;;) {
        ssize_t n;
        if (used == cap) {
            char *tmp;
            if (cap >= max) {
                free(out);
                errno = EFBIG;
                return -1;
            }
            cap *= 2;
            if (cap > max)
                cap = max;
            tmp = realloc(out, cap + 1);
            if (!tmp) {
                free(out);
                return -1;
            }
            out = tmp;
        }
        n = read(fd, out + used, cap - used);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            free(out);
            return -1;
        }
        if (n == 0)
            break;
        used += (size_t)n;
        if (used > max) {
            free(out);
            errno = EFBIG;
            return -1;
        }
    }
    out[used] = '\0';
    *buf = out;
    *len = used;
    return 0;
}

int am_read_file(const char *path, char **buf, size_t *len, size_t max)
{
    int fd;
    int rc;

    fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return -1;
    rc = am_read_fd_all(fd, buf, len, max);
    close(fd);
    return rc;
}

int am_unlink_if_exists(const char *path)
{
    if (unlink(path) == 0 || errno == ENOENT)
        return 0;
    return -1;
}

int am_rm_rf(const char *path)
{
    struct stat st;
    DIR *d;
    struct dirent *de;
    int rc = 0;

    if (lstat(path, &st) != 0)
        return errno == ENOENT ? 0 : -1;
    if (!S_ISDIR(st.st_mode))
        return unlink(path);
    d = opendir(path);
    if (!d)
        return -1;
    while ((de = readdir(d)) != NULL) {
        char child[AM_MAX_PATH];
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        if (snprintf(child, sizeof(child), "%s/%s", path, de->d_name) >= (int)sizeof(child)) {
            rc = -1;
            continue;
        }
        if (am_rm_rf(child) != 0)
            rc = -1;
    }
    closedir(d);
    if (rmdir(path) != 0)
        rc = -1;
    return rc;
}

int am_copy_file(const char *src, const char *dst, mode_t mode)
{
    int in = -1, out = -1;
    char buf[32768];
    int rc = -1;

    in = open(src, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (in < 0)
        goto done;
    out = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, mode);
    if (out < 0)
        goto done;
    if (fchmod(out, mode) != 0)
        goto done;
    for (;;) {
        ssize_t n = read(in, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR)
                continue;
            goto done;
        }
        if (n == 0)
            break;
        {
            ssize_t off = 0;
            while (off < n) {
                ssize_t w = write(out, buf + off, (size_t)(n - off));
                if (w < 0) {
                    if (errno == EINTR)
                        continue;
                    goto done;
                }
                off += w;
            }
        }
    }
    if (fsync(out) != 0)
        goto done;
    rc = 0;
done:
    if (in >= 0)
        close(in);
    if (out >= 0)
        close(out);
    if (rc != 0)
        unlink(dst);
    return rc;
}

int am_path_exists(const char *path)
{
    struct stat st;
    return lstat(path, &st) == 0;
}

int am_is_dir(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

int am_safe_component(const char *s, size_t max)
{
    size_t i;
    if (!s || !*s)
        return 0;
    if (strlen(s) > max)
        return 0;
    for (i = 0; s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!(isalnum(c) || c == '.' || c == '_' || c == '-' || c == '+'))
            return 0;
    }
    if (!strcmp(s, ".") || !strcmp(s, ".."))
        return 0;
    return 1;
}

int am_valid_addon_id(const char *id)
{
    size_t len, labels = 1, label_len = 0;
    size_t i;

    if (!id)
        return 0;
    len = strlen(id);
    if (len == 0 || len > AM_MAX_ID)
        return 0;
    if (!(id[0] >= 'a' && id[0] <= 'z'))
        return 0;
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)id[i];
        if (c == '.') {
            if (label_len == 0 || label_len > 32)
                return 0;
            if (id[i - 1] == '-')
                return 0;
            labels++;
            label_len = 0;
            if (labels > 3 || i + 1 >= len)
                return 0;
            if (!(id[i + 1] >= 'a' && id[i + 1] <= 'z'))
                return 0;
            continue;
        }
        if (!(c >= 'a' && c <= 'z') && !isdigit(c) && c != '-')
            return 0;
        if (label_len == 0 && c == '-')
            return 0;
        label_len++;
        if (label_len > 32)
            return 0;
    }
    if (label_len == 0 || id[len - 1] == '-')
        return 0;
    return labels >= 2 && labels <= 3;
}

int am_valid_version(const char *v)
{
    size_t len, i;
    int dots = 0;
    if (!v)
        return 0;
    len = strlen(v);
    if (len == 0 || len > AM_MAX_VERSION)
        return 0;
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)v[i];
        if (isdigit(c))
            continue;
        if (c == '.' || c == '-' || c == '+' || c == '~' || isalpha(c))
            continue;
        return 0;
    }
    for (i = 0; i < len; i++) {
        if (!isdigit((unsigned char)v[i]))
            break;
        if (i + 1 < len && v[i + 1] == '.')
            dots++;
    }
    return dots >= 1;
}

int am_valid_hex64(const char *s)
{
    size_t i;
    if (!s || strlen(s) != 64)
        return 0;
    for (i = 0; i < 64; i++)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f')))
            return 0;
    return 1;
}

int am_valid_key_id(const char *s)
{
    size_t i, len;
    if (!s)
        return 0;
    len = strlen(s);
    if (len < 1 || len > 64)
        return 0;
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!(isalnum(c) || c == '.' || c == '_' || c == '-'))
            return 0;
    }
    return 1;
}

int am_hex_encode(const unsigned char *in, size_t len, char *out, size_t outlen)
{
    static const char hex[] = "0123456789abcdef";
    size_t i;
    if (outlen < len * 2 + 1)
        return -1;
    for (i = 0; i < len; i++) {
        out[i * 2] = hex[in[i] >> 4];
        out[i * 2 + 1] = hex[in[i] & 0xf];
    }
    out[len * 2] = '\0';
    return 0;
}

int am_sha256_buf(const void *buf, size_t len, unsigned char out[32])
{
    return EVP_Digest(buf, len, out, NULL, EVP_sha256(), NULL) == 1 ? 0 : -1;
}

int am_sha256_fd(int fd, unsigned char out[32], unsigned long long *size)
{
    EVP_MD_CTX *md;
    char buf[65536];
    unsigned int mdlen = 0;
    unsigned long long total = 0;

    md = EVP_MD_CTX_new();
    if (!md)
        return -1;
    if (EVP_DigestInit_ex(md, EVP_sha256(), NULL) != 1 ||
        lseek(fd, 0, SEEK_SET) < 0) {
        EVP_MD_CTX_free(md);
        return -1;
    }
    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR)
                continue;
            EVP_MD_CTX_free(md);
            return -1;
        }
        if (n == 0)
            break;
        if (EVP_DigestUpdate(md, buf, (size_t)n) != 1) {
            EVP_MD_CTX_free(md);
            return -1;
        }
        total += (unsigned long long)n;
    }
    if (EVP_DigestFinal_ex(md, out, &mdlen) != 1 || mdlen != 32) {
        EVP_MD_CTX_free(md);
        return -1;
    }
    EVP_MD_CTX_free(md);
    if (size)
        *size = total;
    return 0;
}

int am_sha256_file(const char *path, unsigned char out[32], unsigned long long *size,
                   am_error *err)
{
    int fd;
    int rc;
    struct stat st;

    fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        am_error_set(err, E_IO, "Cannot open %s: %s", path, strerror(errno));
        return -1;
    }
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        am_error_set(err, E_HASH, "Artifact is not a regular file");
        return -1;
    }
    rc = am_sha256_fd(fd, out, size);
    close(fd);
    if (rc != 0) {
        am_error_set(err, E_IO, "Cannot hash %s", path);
        return -1;
    }
    return 0;
}

void am_sha256_hex(const unsigned char in[32], char out[65])
{
    am_hex_encode(in, 32, out, 65);
}

int am_random_bytes(unsigned char *buf, size_t len)
{
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    size_t off = 0;

    if (fd < 0)
        return -1;
    while (off < len) {
        ssize_t n = read(fd, buf + off, len - off);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            close(fd);
            return -1;
        }
        if (n == 0)
            break;
        off += (size_t)n;
    }
    close(fd);
    return off == len ? 0 : -1;
}

void am_now_iso(char *out, size_t outlen)
{
    struct tm tm;
    time_t now = time(NULL);
    gmtime_r(&now, &tm);
    strftime(out, outlen, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

int am_parse_iso(const char *s, time_t *out)
{
    struct tm tm;
    char *end;

    if (!s || !*s)
        return -1;
    memset(&tm, 0, sizeof(tm));
    end = strptime(s, "%Y-%m-%dT%H:%M:%SZ", &tm);
    if (!end || *end != '\0')
        return -1;
    *out = timegm(&tm);
    return 0;
}

int am_sleep_ms(int ms)
{
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    return nanosleep(&ts, NULL);
}

long long am_now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (long long)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

char *am_trim(char *s)
{
    char *end;
    if (!s)
        return NULL;
    while (*s && isspace((unsigned char)*s))
        s++;
    end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1]))
        *--end = '\0';
    return s;
}

int am_json_has_only(json_t *obj, const char *const *keys)
{
    const char *key;
    json_t *value;

    if (!json_is_object(obj))
        return 0;
    json_object_foreach(obj, key, value) {
        int found = 0;
        size_t i;
        for (i = 0; keys[i]; i++) {
            if (!strcmp(key, keys[i])) {
                found = 1;
                break;
            }
        }
        if (!found)
            return 0;
        (void)value;
    }
    return 1;
}

const char *am_json_str(json_t *obj, const char *key)
{
    json_t *v;
    if (!json_is_object(obj))
        return NULL;
    v = json_object_get(obj, key);
    return json_is_string(v) ? json_string_value(v) : NULL;
}

int am_json_bool_default(json_t *obj, const char *key, int def)
{
    json_t *v;
    if (!json_is_object(obj))
        return def;
    v = json_object_get(obj, key);
    if (json_is_boolean(v))
        return json_is_true(v) ? 1 : 0;
    return def;
}

long long am_json_int_default(json_t *obj, const char *key, long long def)
{
    json_t *v;
    if (!json_is_object(obj))
        return def;
    v = json_object_get(obj, key);
    return json_is_integer(v) ? (long long)json_integer_value(v) : def;
}
