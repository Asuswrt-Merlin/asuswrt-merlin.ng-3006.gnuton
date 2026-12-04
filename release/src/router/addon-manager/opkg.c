#include "addon_manager.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <zlib.h>

int am_opkg_status_ownership_check(const char *path, char *why, size_t whylen)
{
    struct stat st;
    if (lstat(path, &st) != 0) {
        if (why)
            snprintf(why, whylen, "opkg database is missing");
        return -1;
    }
    if (!S_ISREG(st.st_mode)) {
        if (why)
            snprintf(why, whylen, "opkg database is not a regular file");
        return -1;
    }
    if (st.st_uid != 0) {
        if (why)
            snprintf(why, whylen, "opkg database is not root-owned");
        return -1;
    }
    if (st.st_mode & (S_IWGRP | S_IWOTH)) {
        if (why)
            snprintf(why, whylen, "opkg database is group/world-writable");
        return -1;
    }
    if (why)
        snprintf(why, whylen, "ok");
    return 0;
}

static int parent_ownership_check(const char *path, char *why, size_t whylen)
{
    char dir[AM_MAX_PATH];
    char *slash;
    struct stat st;

    snprintf(dir, sizeof(dir), "%s", path);
    slash = strrchr(dir, '/');
    if (!slash) {
        snprintf(dir, sizeof(dir), ".");
    } else {
        *slash = '\0';
    }
    if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
        if (why)
            snprintf(why, whylen, "opkg lock directory is unavailable");
        return -1;
    }
    if (st.st_uid != 0 || (st.st_mode & (S_IWGRP | S_IWOTH))) {
        if (why)
            snprintf(why, whylen, "opkg lock directory is not root-owned/private");
        return -1;
    }
    return 0;
}

int am_opkg_check_trust(am_ctx *ctx, am_error *err)
{
    char why[256];
    struct stat st;

    if (ctx->settings.dry_run)
        return 0;
    if (parent_ownership_check(ctx->settings.opkg_status, why, sizeof(why)) != 0 ||
        am_opkg_status_ownership_check(ctx->settings.opkg_status, why, sizeof(why)) != 0) {
        am_error_set(err, E_PERMISSION, "%s", why);
        return -1;
    }
    if (lstat(ctx->settings.opkg_lock, &st) == 0) {
        if (st.st_uid != 0 || (st.st_mode & (S_IWGRP | S_IWOTH)) ||
            !S_ISREG(st.st_mode)) {
            am_error_set(err, E_PERMISSION,
                         "opkg lock is not trusted (root-owned, 0600 expected)");
            return -1;
        }
    } else if (errno != ENOENT ||
               parent_ownership_check(ctx->settings.opkg_lock, why, sizeof(why)) != 0) {
        am_error_set(err, E_PERMISSION, "%s", why);
        return -1;
    }
    return 0;
}

int am_opkg_lock(am_ctx *ctx, int *fdout, am_error *err)
{
    int fd;
    struct flock fl;

    if (!fdout) {
        am_error_set(err, E_INVALID, "Missing lock fd");
        return -1;
    }
    if (am_opkg_check_trust(ctx, err) != 0)
        return -1;
    fd = open(ctx->settings.opkg_lock,
              O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
        am_error_set(err, E_IO, "Cannot open opkg lock: %s", strerror(errno));
        return -1;
    }
    if (fchmod(fd, 0600) != 0) {
        close(fd);
        am_error_set(err, E_IO, "Cannot secure opkg lock");
        return -1;
    }
    /*
     * opkg implementations differ between flock and POSIX record locks. Take
     * both on the same file; the fcntl lock fails immediately if another
     * process holds it, so this never blocks the single-threaded daemon.
     */
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        am_error_set(err, E_BUSY, "opkg is busy (flock)");
        return -1;
    }
    memset(&fl, 0, sizeof(fl));
    fl.l_type = F_WRLCK;
    fl.l_whence = SEEK_SET;
    if (fcntl(fd, F_SETLK, &fl) != 0) {
        flock(fd, LOCK_UN);
        close(fd);
        am_error_set(err, E_BUSY, "opkg is busy (fcntl)");
        return -1;
    }
    *fdout = fd;
    return 0;
}

void am_opkg_unlock(int fd)
{
    struct flock fl;
    if (fd < 0)
        return;
    memset(&fl, 0, sizeof(fl));
    fl.l_type = F_UNLCK;
    fl.l_whence = SEEK_SET;
    fcntl(fd, F_SETLK, &fl);
    flock(fd, LOCK_UN);
    close(fd);
}

static int package_name_ok(const char *name)
{
    size_t i, len;
    if (!name)
        return 0;
    len = strlen(name);
    if (len == 0 || len > 64)
        return 0;
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)name[i];
        if (!(isalnum(c) || c == '+' || c == '.' || c == '-'))
            return 0;
    }
    return 1;
}

int am_opkg_command(am_ctx *ctx, char *const argv[], am_error *err)
{
    pid_t pid;
    int status;

    if (ctx->settings.dry_run) {
        am_audit(ctx, "opkg.dry_run", json_pack("{s:s}", "command",
                                                argv && argv[0] ? argv[0] : ""));
        return 0;
    }
    pid = fork();
    if (pid < 0) {
        am_error_set(err, E_IO, "Cannot fork opkg: %s", strerror(errno));
        return -1;
    }
    if (pid == 0) {
        setenv("PATH", "/opt/bin:/opt/sbin:/usr/sbin:/usr/bin:/sbin:/bin", 1);
        execv(argv[0], argv);
        _exit(127);
    }
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            am_error_set(err, E_IO, "waitpid failed");
            return -1;
        }
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        am_error_set(err, E_IO, "opkg exited with status %d",
                     WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        return -1;
    }
    return 0;
}

int am_opkg_install_local(am_ctx *ctx, const char *ipk, am_error *err)
{
    struct stat st;
    char *argv[5];
    int lockfd = -1;
    int rc;

    /*
     * TODO(catalog): shared-opkg closure installs should use a temporary opkg
     * config with no src/gz feeds and must compare the installed file list to
     * the signed lockfile. v1 installs a verified local .ipk and records that
     * it is not rollbackable; it never claims shared dependency rollback.
     */
    if (!ipk || ipk[0] != '/') {
        am_error_set(err, E_INVALID, "opkg install requires an absolute local path");
        return -1;
    }
    if (lstat(ipk, &st) != 0 || !S_ISREG(st.st_mode)) {
        am_error_set(err, E_IO, "Local .ipk is missing or not regular");
        return -1;
    }
    if (!ctx->host_test && st.st_uid != 0) {
        am_error_set(err, E_PERMISSION, "Local .ipk is not root-owned");
        return -1;
    }
    if (am_opkg_lock(ctx, &lockfd, err) != 0)
        return -1;
    argv[0] = ctx->settings.opkg_bin;
    argv[1] = "install";
    argv[2] = (char *)ipk;
    argv[3] = NULL;
    rc = am_opkg_command(ctx, argv, err);
    am_opkg_unlock(lockfd);
    if (rc == 0)
        am_audit(ctx, "opkg.install", json_pack("{s:s}", "ipk", ipk));
    return rc;
}

int am_opkg_remove(am_ctx *ctx, const char *package, am_error *err)
{
    char *argv[5];
    int lockfd = -1;
    int rc;

    if (!package_name_ok(package)) {
        am_error_set(err, E_INVALID, "Invalid package name");
        return -1;
    }
    if (am_opkg_lock(ctx, &lockfd, err) != 0)
        return -1;
    argv[0] = ctx->settings.opkg_bin;
    argv[1] = "remove";
    argv[2] = (char *)package;
    argv[3] = NULL;
    rc = am_opkg_command(ctx, argv, err);
    am_opkg_unlock(lockfd);
    if (rc == 0)
        am_audit(ctx, "opkg.remove", json_pack("{s:s}", "package", package));
    return rc;
}

/* ---- opkg status parsing, reverse dependencies, .ipk inspection ---- */

struct opkg_pkg {
    char name[128];
    char version[64];
    char status[256];
    char depends[1024];
    long long installed_size;
};

static void opkg_flush(json_t *arr, struct opkg_pkg *p)
{
    if (!p->name[0])
        return;
    json_array_append_new(arr, json_pack("{s:s,s:s,s:s,s:I}",
        "name", p->name, "version", p->version,
        "state", strstr(p->status, " installed") ? "installed" : p->status,
        "installed_size", (json_int_t)p->installed_size));
    memset(p, 0, sizeof(*p));
}

json_t *am_opkg_status_packages(am_ctx *ctx, am_error *err)
{
    char *buf = NULL;
    size_t len = 0;
    char *line, *next;
    struct opkg_pkg p;
    json_t *arr = json_array();

    if (!arr)
        return NULL;
    if (am_read_file(ctx->settings.opkg_status, &buf, &len, 8 * 1024 * 1024) != 0) {
        if (errno != ENOENT)
            am_error_set(err, E_IO, "Cannot read opkg status");
        return arr;
    }
    memset(&p, 0, sizeof(p));
    line = buf;
    while (line && *line) {
        next = strchr(line, '\n');
        if (next)
            *next++ = '\0';
        if (!*line) {
            opkg_flush(arr, &p);
        } else if (!strncmp(line, "Package: ", 9)) {
            snprintf(p.name, sizeof(p.name), "%s", line + 9);
        } else if (!strncmp(line, "Version: ", 9)) {
            snprintf(p.version, sizeof(p.version), "%s", line + 9);
        } else if (!strncmp(line, "Status: ", 8)) {
            snprintf(p.status, sizeof(p.status), "%s", line + 8);
        } else if (!strncmp(line, "Depends: ", 9)) {
            snprintf(p.depends, sizeof(p.depends), "%s", line + 9);
        } else if (!strncmp(line, "Installed-Size: ", 16)) {
            p.installed_size = strtoll(line + 16, NULL, 10);
        }
        line = next;
    }
    opkg_flush(arr, &p);
    free(buf);
    return arr;
}

json_t *am_opkg_find_package(am_ctx *ctx, const char *name, am_error *err)
{
    json_t *arr = am_opkg_status_packages(ctx, err);
    size_t i;
    if (!arr)
        return NULL;
    for (i = 0; i < json_array_size(arr); i++) {
        json_t *p = json_array_get(arr, i);
        if (!strcmp(am_json_str(p, "name"), name)) {
            json_incref(p);
            json_decref(arr);
            return p;
        }
    }
    json_decref(arr);
    return NULL;
}

static int depends_on(const char *depends, const char *name)
{
    const char *p = depends;
    size_t n = strlen(name);
    while (p && *p) {
        while (*p == ' ' || *p == ',')
            p++;
        if (!strncmp(p, name, n) &&
            (p[n] == '\0' || p[n] == ' ' || p[n] == ',' || p[n] == '(' ||
             p[n] == '|'))
            return 1;
        p = strchr(p, ',');
        if (p)
            p++;
    }
    return 0;
}

int am_opkg_reverse_dep_check(am_ctx *ctx, const char *name, am_error *err)
{
    char *buf = NULL;
    size_t len = 0;
    char *line, *next;
    char pkg[128] = "", deps[1024] = "";
    int conflict = 0;

    if (am_read_file(ctx->settings.opkg_status, &buf, &len, 8 * 1024 * 1024) != 0) {
        am_error_set(err, E_IO, "Cannot read opkg status");
        return -1;
    }
    line = buf;
    while (line && *line) {
        next = strchr(line, '\n');
        if (next)
            *next++ = '\0';
        if (!*line) {
            if (pkg[0] && strcmp(pkg, name) && depends_on(deps, name)) {
                am_error_set(err, E_CONFLICT,
                             "Package %s is required by %s", name, pkg);
                conflict = 1;
                break;
            }
            pkg[0] = '\0';
            deps[0] = '\0';
        } else if (!strncmp(line, "Package: ", 9)) {
            snprintf(pkg, sizeof(pkg), "%s", line + 9);
        } else if (!strncmp(line, "Depends: ", 9)) {
            snprintf(deps, sizeof(deps), "%s", line + 9);
        }
        line = next;
    }
    if (!conflict && pkg[0] && strcmp(pkg, name) && depends_on(deps, name)) {
        am_error_set(err, E_CONFLICT, "Package %s is required by %s", name, pkg);
        conflict = 1;
    }
    free(buf);
    return conflict ? -1 : 0;
}

int am_ipk_file_list(am_ctx *ctx, const char *ipk, json_t **files, am_error *err)
{
    char *buf = NULL;
    size_t len = 0;
    size_t off = 8;
    char tmp[AM_MAX_PATH];
    json_t *arr = json_array();
    int found = 0;
    gzFile gz = NULL;
    struct stat st;

    if (!arr)
        return -1;
    if (am_read_file(ipk, &buf, &len, AM_MAX_ARTIFACT) != 0) {
        json_decref(arr);
        am_error_set(err, E_IO, "Cannot read local .ipk");
        return -1;
    }
    while (off + 60 <= len) {
        char name[17], sizebuf[11];
        unsigned long long size;
        snprintf(name, sizeof(name), "%.16s", buf + off);
        snprintf(sizebuf, sizeof(sizebuf), "%.10s", buf + off + 48);
        size = strtoull(sizebuf, NULL, 10);
        off += 60;
        if (off + size > len)
            break;
        if (!strncmp(name, "data.tar.gz", 11)) {
            snprintf(tmp, sizeof(tmp), "%s/incoming/.ipk-data-%ld.gz",
                     ctx->state_root, (long)getpid());
            if (am_write_file(tmp, buf + off, size, 0600) != 0) {
                json_decref(arr);
                free(buf);
                am_error_set(err, E_IO, "Cannot stage ipk data archive");
                return -1;
            }
            found = 1;
            break;
        }
        if (!strncmp(name, "data.tar.xz", 11) || !strncmp(name, "data.tar.bz2", 12)) {
            json_decref(arr);
            free(buf);
            am_error_set(err, E_UNSUPPORTED, "Only gzip-compressed ipk data is supported");
            return -1;
        }
        off += (size + 1) & ~1UL;
    }
    free(buf);
    if (!found) {
        json_decref(arr);
        am_error_set(err, E_INVALID, "ipk has no data.tar.gz");
        return -1;
    }
    gz = gzopen(tmp, "rb");
    if (!gz) {
        unlink(tmp);
        json_decref(arr);
        am_error_set(err, E_IO, "Cannot open ipk data archive");
        return -1;
    }
    for (;;) {
        char hdr[512];
        char path[1024];
        unsigned long long size;
        char type;
        int n = gzread(gz, hdr, sizeof(hdr));
        if (n == 0)
            break;
        if (n != (int)sizeof(hdr)) {
            json_decref(arr);
            gzclose(gz);
            unlink(tmp);
            am_error_set(err, E_INVALID, "Truncated ipk tar");
            return -1;
        }
        if (hdr[0] == '\0')
            break;
        snprintf(path, sizeof(path), "%.100s", hdr);
        type = hdr[156];
        size = strtoull(hdr + 124, NULL, 8);
        if (hdr[345] != '\0' || type == 'x' || type == 'g' ||
            type == 'L' || type == 'K') {
            json_decref(arr);
            gzclose(gz);
            unlink(tmp);
            am_error_set(err, E_UNSUPPORTED,
                         "PAX/GNU extended tar headers are not supported in .ipk inspection");
            return -1;
        }
        if (type == '0' || type == '\0' || type == '1' || type == '2') {
            json_array_append_new(arr, json_string(path));
        }
        if (gzseek(gz, (z_off_t)((size + 511) & ~511ULL), SEEK_CUR) < 0)
            break;
    }
    gzclose(gz);
    unlink(tmp);
    *files = arr;
    (void)st;
    return 0;
}

static int ipk_path_has_init_script(const char *path, int *is_init)
{
    char tmp[AM_MAX_PATH];
    char *parts[64];
    char *p, *save = NULL;
    int n = 0;

    if (is_init)
        *is_init = 0;
    if (!path || !*path || path[0] == '/' || strlen(path) >= sizeof(tmp))
        return -1;
    snprintf(tmp, sizeof(tmp), "%s", path);
    p = strtok_r(tmp, "/", &save);
    while (p) {
        if (!strcmp(p, ".")) {
            /* Normalize away "." components. */
        } else if (!strcmp(p, "..")) {
            if (n == 0)
                return -1;
            n--;
        } else {
            if (n >= (int)(sizeof(parts) / sizeof(parts[0])))
                return -1;
            parts[n++] = p;
        }
        p = strtok_r(NULL, "/", &save);
    }
    if (n >= 4 && !strcmp(parts[0], "opt") && !strcmp(parts[1], "etc") &&
        !strcmp(parts[2], "init.d") && parts[3][0] == 'S' && is_init)
        *is_init = 1;
    return 0;
}

int am_ipk_has_init_scripts(am_ctx *ctx, const char *ipk, am_error *err)
{
    json_t *files = NULL;
    size_t i;
    int found = 0;

    if (am_ipk_file_list(ctx, ipk, &files, err) != 0)
        return -1;
    for (i = 0; i < json_array_size(files); i++) {
        const char *f = json_string_value(json_array_get(files, i));
        int is_init = 0;
        if (ipk_path_has_init_script(f, &is_init) != 0) {
            json_decref(files);
            am_error_set(err, E_INVALID, "Raw .ipk contains an unsafe path");
            return -1;
        }
        if (is_init)
            found = 1;
    }
    json_decref(files);
    return found;
}

static char *external_path(am_ctx *ctx, const char *name)
{
    char path[AM_MAX_PATH];
    if (!am_safe_component(name, 64))
        return NULL;
    snprintf(path, sizeof(path), "%s/external/%s.json", ctx->state_root, name);
    return strdup(path);
}

int am_opkg_external_manage(am_ctx *ctx, const char *name, am_error *err)
{
    json_t *pkg;
    char listpath[AM_MAX_PATH], dir[AM_MAX_PATH];
    char *list = NULL, *p;
    size_t len = 0;
    json_t *files = json_array();
    json_t *doc;
    char sha[65];
    unsigned char raw[32];

    if (!am_safe_component(name, 64)) {
        am_error_set(err, E_INVALID, "Invalid package name");
        return -1;
    }
    pkg = am_opkg_find_package(ctx, name, err);
    if (!pkg) {
        am_error_set(err, E_NOT_FOUND, "Package is not installed");
        return -1;
    }
    snprintf(dir, sizeof(dir), "%s", ctx->settings.opkg_status);
    p = strrchr(dir, '/');
    if (p)
        *p = '\0';
    snprintf(listpath, sizeof(listpath), "%s/info/%s.list", dir, name);
    if (am_read_file(listpath, &list, &len, 1024 * 1024) == 0) {
        char *line, *save = NULL;
        line = strtok_r(list, "\n", &save);
        while (line) {
            if (*line)
                json_array_append_new(files, json_string(line));
            line = strtok_r(NULL, "\n", &save);
        }
        am_sha256_buf(list, len, raw);
        am_sha256_hex(raw, sha);
        free(list);
    } else {
        sha[0] = '\0';
    }
    doc = json_pack("{s:s,s:s,s:s,s:s,s:s,s:o}", "name", name,
                    "version", am_json_str(pkg, "version"),
                    "managed_at", "", "list_sha256", sha, "package_status",
                    am_json_str(pkg, "state"), "files", files);
    json_decref(pkg);
    if (!doc) {
        am_error_set(err, E_IO, "Out of memory");
        return -1;
    }
    {
        char now[32];
        am_now_iso(now, sizeof(now));
        json_object_set_new(doc, "managed_at", json_string(now));
    }
    {
        char *path = external_path(ctx, name);
        char extdir[AM_MAX_PATH];
        snprintf(extdir, sizeof(extdir), "%s/external", ctx->state_root);
        am_mkdir_p(extdir, 0700);
        if (!path || am_state_checked_write(path, doc, 0600, err) != 0) {
            free(path);
            json_decref(doc);
            return -1;
        }
        free(path);
    }
    json_decref(doc);
    am_audit(ctx, "external.manage", json_pack("{s:s}", "package", name));
    return 0;
}

int am_opkg_external_unmanage(am_ctx *ctx, const char *name, am_error *err)
{
    char *path = external_path(ctx, name);
    if (!path) {
        am_error_set(err, E_INVALID, "Invalid package name");
        return -1;
    }
    if (unlink(path) != 0 && errno != ENOENT) {
        free(path);
        am_error_set(err, E_IO, "Cannot remove external baseline");
        return -1;
    }
    free(path);
    am_audit(ctx, "external.unmanage", json_pack("{s:s}", "package", name));
    return 0;
}

json_t *am_opkg_external_list(am_ctx *ctx)
{
    char dirpath[AM_MAX_PATH];
    DIR *d;
    struct dirent *de;
    json_t *arr = json_array();
    snprintf(dirpath, sizeof(dirpath), "%s/external", ctx->state_root);
    if (!arr)
        return NULL;
    d = opendir(dirpath);
    if (!d)
        return arr;
    while ((de = readdir(d)) != NULL) {
        size_t n = strlen(de->d_name);
        char path[AM_MAX_PATH];
        json_t *doc;
        am_error err;
        if (n < 6 || strcmp(de->d_name + n - 5, ".json"))
            continue;
        snprintf(path, sizeof(path), "%s/%s", dirpath, de->d_name);
        am_error_clear(&err);
        doc = am_state_checked_read(path, &err);
        if (doc)
            json_array_append_new(arr, doc);
    }
    closedir(d);
    return arr;
}
