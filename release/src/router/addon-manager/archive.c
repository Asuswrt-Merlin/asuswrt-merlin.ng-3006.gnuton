#include "addon_manager.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <zlib.h>

#define TAR_BLOCK 512
#define MAX_FILES 8192
#define MAX_PATH_BYTES 255
#define MAX_TOTAL AM_MAX_ARTIFACT

struct tar_header {
    char name[100];
    char mode[8];
    char uid[8];
    char gid[8];
    char size[12];
    char mtime[12];
    char chksum[8];
    char typeflag;
    char linkname[100];
    char magic[6];
    char version[2];
    char uname[32];
    char gname[32];
    char devmajor[8];
    char devminor[8];
    char prefix[155];
    char padding[12];
};

static unsigned long long parse_octal(const char *s, size_t len)
{
    unsigned long long v = 0;
    size_t i = 0;
    while (i < len && (s[i] == ' ' || s[i] == '\0'))
        i++;
    for (; i < len && s[i] >= '0' && s[i] <= '7'; i++)
        v = (v << 3) + (unsigned)(s[i] - '0');
    return v;
}

static int header_checksum_ok(const struct tar_header *h)
{
    const unsigned char *p = (const unsigned char *)h;
    unsigned long sum = 0;
    unsigned long expected;
    size_t i;

    expected = (unsigned long)parse_octal(h->chksum, sizeof(h->chksum));
    for (i = 0; i < TAR_BLOCK; i++) {
        if (i >= offsetof(struct tar_header, chksum) &&
            i < offsetof(struct tar_header, chksum) + sizeof(h->chksum))
            sum += ' ';
        else
            sum += p[i];
    }
    return sum == expected;
}

static int gz_read_all(gzFile gz, void *buf, size_t len)
{
    unsigned char *p = buf;
    size_t left = len;
    while (left > 0) {
        int n = gzread(gz, p, (unsigned)left);
        if (n <= 0)
            return -1;
        p += n;
        left -= (size_t)n;
    }
    return 0;
}

int am_tar_check_name(const char *name, char *norm, size_t normlen, am_error *err)
{
    char tmp[AM_MAX_PATH];
    char *parts[64];
    int nparts = 0;
    char *p, *save = NULL;
    size_t outlen = 0;

    if (!name || !*name || strlen(name) > MAX_PATH_BYTES) {
        am_error_set(err, E_INVALID, "Tar path length is invalid");
        return -1;
    }
    if (name[0] == '/') {
        am_error_set(err, E_INVALID, "Tar path is absolute");
        return -1;
    }
    if (strchr(name, '\\')) {
        am_error_set(err, E_INVALID, "Tar path contains an unsafe character");
        return -1;
    }
    snprintf(tmp, sizeof(tmp), "%s", name);
    p = strtok_r(tmp, "/", &save);
    while (p) {
        if (!*p || !strcmp(p, ".") || !strcmp(p, "..")) {
            am_error_set(err, E_INVALID, "Tar path has an unsafe component");
            return -1;
        }
        if (nparts >= 64) {
            am_error_set(err, E_INVALID, "Tar path is too deep");
            return -1;
        }
        parts[nparts++] = p;
        p = strtok_r(NULL, "/", &save);
    }
    if (nparts == 0) {
        am_error_set(err, E_INVALID, "Tar path is empty");
        return -1;
    }
    if (strcmp(parts[0], "addon.json") && strcmp(parts[0], "files") &&
        strcmp(parts[0], "hooks") && strcmp(parts[0], "migrations")) {
        am_error_set(err, E_INVALID, "Tar top-level entry is not allowed");
        return -1;
    }
    for (p = (char *)name; *p; p++) {
        if (*p == '/' && p[1] == '/') {
            am_error_set(err, E_INVALID, "Tar path has an empty component");
            return -1;
        }
    }
    {
        int i;
        for (i = 0; i < nparts; i++) {
            size_t l = strlen(parts[i]);
            if (outlen + l + (i ? 1 : 0) + 1 > normlen) {
                am_error_set(err, E_INVALID, "Tar path is too long");
                return -1;
            }
            if (i)
                norm[outlen++] = '/';
            memcpy(norm + outlen, parts[i], l);
            outlen += l;
        }
        norm[outlen] = '\0';
    }
    return 0;
}

static int open_dir_under_root(int rootfd, const char *rel, int create)
{
    char tmp[AM_MAX_PATH];
    char *p, *save = NULL;
    int fd = dup(rootfd);

    if (fd < 0)
        return -1;
    if (!rel || !*rel)
        return fd;
    snprintf(tmp, sizeof(tmp), "%s", rel);
    p = strtok_r(tmp, "/", &save);
    while (p) {
        int nfd;
        if (create && mkdirat(fd, p, 0755) != 0 && errno != EEXIST) {
            close(fd);
            return -1;
        }
        nfd = openat(fd, p, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        close(fd);
        if (nfd < 0)
            return -1;
        fd = nfd;
        p = strtok_r(NULL, "/", &save);
    }
    return fd;
}

static int symlink_target_ok(const char *path, const char *target)
{
    char combined[AM_MAX_PATH];
    char *parts[64];
    int depth = 0, i;
    char *p, *save = NULL;
    const char *slash;

    if (!target || !*target || target[0] == '/' || strchr(target, '\\'))
        return 0;
    slash = strrchr(path, '/');
    if (slash) {
        if ((size_t)(slash - path) >= sizeof(combined))
            return 0;
        memcpy(combined, path, (size_t)(slash - path));
        combined[slash - path] = '/';
        snprintf(combined + (slash - path) + 1,
                 sizeof(combined) - (size_t)(slash - path) - 1, "%s", target);
    } else {
        snprintf(combined, sizeof(combined), "%s", target);
    }
    p = strtok_r(combined, "/", &save);
    while (p) {
        if (strcmp(p, ".") && strcmp(p, "..")) {
            if (depth >= (int)(sizeof(parts) / sizeof(parts[0])))
                return 0;
            parts[depth++] = p;
        } else if (!strcmp(p, "..")) {
            if (depth == 0)
                return 0;
            depth--;
        }
        p = strtok_r(NULL, "/", &save);
    }
    for (i = 0; i < depth; i++)
        (void)parts[i];
    return 1;
}

struct path_set {
    char **items;
    size_t count;
    size_t cap;
};

static int path_set_contains(struct path_set *set, const char *path)
{
    size_t i;
    for (i = 0; i < set->count; i++)
        if (!strcmp(set->items[i], path))
            return 1;
    return 0;
}

static int path_set_add(struct path_set *set, const char *path)
{
    char *copy;
    if (path_set_contains(set, path))
        return 1;
    if (set->count == set->cap) {
        size_t cap = set->cap ? set->cap * 2 : 64;
        char **tmp = realloc(set->items, cap * sizeof(*tmp));
        if (!tmp)
            return -1;
        set->items = tmp;
        set->cap = cap;
    }
    copy = strdup(path);
    if (!copy)
        return -1;
    set->items[set->count++] = copy;
    return 0;
}

static void path_set_free(struct path_set *set)
{
    size_t i;
    for (i = 0; i < set->count; i++)
        free(set->items[i]);
    free(set->items);
    memset(set, 0, sizeof(*set));
}

static int lower_copy(const char *path, char *out, size_t outlen)
{
    size_t i, len = strlen(path);
    if (len + 1 > outlen)
        return -1;
    for (i = 0; i < len; i++)
        out[i] = (char)tolower((unsigned char)path[i]);
    out[len] = '\0';
    return 0;
}

int am_tar_extract_gz(am_ctx *ctx, const char *src, const char *dst,
                      am_extract_result *res, am_error *err)
{
    int fd = -1, rootfd = -1;
    gzFile gz = NULL;
    struct path_set exact = {0}, folded = {0};
    unsigned long long total = 0;
    unsigned int files = 0, dirs = 0, symlinks = 0;
    int rc = -1;

    (void)ctx;
    if (res)
        memset(res, 0, sizeof(*res));
    fd = open(src, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        am_error_set(err, E_IO, "Cannot open archive: %s", strerror(errno));
        return -1;
    }
    gz = gzdopen(fd, "rb");
    if (!gz) {
        close(fd);
        am_error_set(err, E_IO, "Cannot initialize gzip");
        return -1;
    }
    fd = -1;

    if (mkdir(dst, 0700) != 0 && errno != EEXIST) {
        am_error_set(err, E_IO, "Cannot create extraction root");
        goto done;
    }
    rootfd = open(dst, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (rootfd < 0) {
        am_error_set(err, E_IO, "Cannot open extraction root");
        goto done;
    }

    for (;;) {
        struct tar_header h;
        char name[AM_MAX_PATH];
        char norm[AM_MAX_PATH];
        char lower[AM_MAX_PATH];
        unsigned long long size;
        mode_t mode;
        char type;
        int parentfd = -1;

        if (gz_read_all(gz, &h, TAR_BLOCK) != 0) {
            am_error_set(err, E_INVALID, "Truncated tar archive");
            goto done;
        }
        if (h.name[0] == '\0') {
            /* end marker; tolerate zero padding */
            break;
        }
        if (!header_checksum_ok(&h)) {
            am_error_set(err, E_INVALID, "Tar header checksum mismatch");
            goto done;
        }
        if ((unsigned char)h.size[0] & 0x80) {
            am_error_set(err, E_INVALID, "GNU base-256 tar sizes are not supported");
            goto done;
        }
        type = h.typeflag ? h.typeflag : '0';
        if (type == 'x' || type == 'g' || type == 'L' || type == 'K' ||
            type == 'S') {
            am_error_set(err, E_INVALID,
                         "PAX/GNU/sparse tar extensions are not supported");
            goto done;
        }
        if (type != '0' && type != '5' && type != '2') {
            am_error_set(err, E_INVALID,
                         "Tar entry type is not allowed (links/devices/FIFO)");
            goto done;
        }
        if (h.prefix[0]) {
            if (snprintf(name, sizeof(name), "%.*s/%.*s",
                         (int)strnlen(h.prefix, sizeof(h.prefix)),
                         h.prefix,
                         (int)strnlen(h.name, sizeof(h.name)), h.name) >=
                (int)sizeof(name)) {
                am_error_set(err, E_INVALID, "Tar path is too long");
                goto done;
            }
        } else {
            snprintf(name, sizeof(name), "%.*s",
                     (int)strnlen(h.name, sizeof(h.name)), h.name);
        }
        if (am_tar_check_name(name, norm, sizeof(norm), err) != 0)
            goto done;
        if (path_set_contains(&exact, norm)) {
            am_error_set(err, E_INVALID, "Duplicate tar path %s", norm);
            goto done;
        }
        if (lower_copy(norm, lower, sizeof(lower)) != 0 ||
            path_set_contains(&folded, lower)) {
            am_error_set(err, E_INVALID, "Case-folded duplicate tar path %s", norm);
            goto done;
        }
        if (path_set_add(&exact, norm) != 0 || path_set_add(&folded, lower) != 0) {
            am_error_set(err, E_IO, "Out of memory");
            goto done;
        }
        mode = (mode_t)parse_octal(h.mode, sizeof(h.mode));
        if (mode & (S_ISUID | S_ISGID)) {
            am_error_set(err, E_INVALID, "Setuid/setgid tar entry rejected");
            goto done;
        }
        size = parse_octal(h.size, sizeof(h.size));
        if (size > MAX_TOTAL || total + size > MAX_TOTAL) {
            am_error_set(err, E_DISK_FULL, "Archive exceeds size limit");
            goto done;
        }
        if (type == '5') {
            if (size != 0) {
                am_error_set(err, E_INVALID, "Directory entry has data");
                goto done;
            }
            parentfd = open_dir_under_root(rootfd, norm, 1);
            if (parentfd < 0) {
                am_error_set(err, E_INVALID, "Unsafe directory entry %s", norm);
                goto done;
            }
            close(parentfd);
            dirs++;
        } else if (type == '2') {
            char target[sizeof(h.linkname) + 1];
            char *slash;
            snprintf(target, sizeof(target), "%.*s",
                     (int)strnlen(h.linkname, sizeof(h.linkname)), h.linkname);
            if (!symlink_target_ok(norm, target)) {
                am_error_set(err, E_INVALID, "Unsafe symlink target in %s", norm);
                goto done;
            }
            {
                char parent[AM_MAX_PATH];
                snprintf(parent, sizeof(parent), "%s", norm);
                slash = strrchr(parent, '/');
                if (slash)
                    *slash = '\0';
                else
                    parent[0] = '\0';
                parentfd = open_dir_under_root(rootfd, parent, 1);
            }
            if (parentfd < 0) {
                am_error_set(err, E_INVALID, "Unsafe symlink parent %s", norm);
                goto done;
            }
            {
                const char *base = strrchr(norm, '/');
                base = base ? base + 1 : norm;
                if (symlinkat(target, parentfd, base) != 0) {
                    close(parentfd);
                    am_error_set(err, E_IO, "Cannot create symlink %s", norm);
                    goto done;
                }
            }
            close(parentfd);
            symlinks++;
            if (size != 0) {
                am_error_set(err, E_INVALID, "Symlink entry has data");
                goto done;
            }
        } else {
            char parent[AM_MAX_PATH];
            char *slash;
            const char *base;
            char buf[32768];
            unsigned long long left = size;
            int outfd;

            if (size == 0) {
                /* An empty regular file is valid. */
            }
            snprintf(parent, sizeof(parent), "%s", norm);
            slash = strrchr(parent, '/');
            if (slash)
                *slash = '\0';
            else
                parent[0] = '\0';
            parentfd = open_dir_under_root(rootfd, parent, 1);
            if (parentfd < 0) {
                am_error_set(err, E_INVALID, "Unsafe file parent %s", norm);
                goto done;
            }
            base = strrchr(norm, '/');
            base = base ? base + 1 : norm;
            outfd = openat(parentfd, base,
                           O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                           0600);
            close(parentfd);
            if (outfd < 0) {
                am_error_set(err, E_IO, "Cannot create %s: %s", norm, strerror(errno));
                goto done;
            }
            if (fchmod(outfd, (mode & 0111) ? 0755 : 0644) != 0) {
                close(outfd);
                am_error_set(err, E_IO, "Cannot set mode on %s", norm);
                goto done;
            }
            while (left > 0) {
                size_t chunk = left > sizeof(buf) ? sizeof(buf) : (size_t)left;
                if (gz_read_all(gz, buf, chunk) != 0) {
                    close(outfd);
                    am_error_set(err, E_INVALID, "Truncated tar data");
                    goto done;
                }
                {
                    size_t off = 0;
                    while (off < chunk) {
                        ssize_t w = write(outfd, buf + off, chunk - off);
                        if (w < 0) {
                            if (errno == EINTR)
                                continue;
                            close(outfd);
                            am_error_set(err, E_IO, "Cannot write %s", norm);
                            goto done;
                        }
                        off += (size_t)w;
                    }
                }
                left -= chunk;
            }
            if (fsync(outfd) != 0) {
                close(outfd);
                am_error_set(err, E_IO, "Cannot sync %s", norm);
                goto done;
            }
            close(outfd);
            files++;
            total += size;
        }
        {
            unsigned long long pad = (TAR_BLOCK - (size % TAR_BLOCK)) % TAR_BLOCK;
            char junk[TAR_BLOCK];
            if (pad && gz_read_all(gz, junk, (size_t)pad) != 0) {
                am_error_set(err, E_INVALID, "Truncated tar padding");
                goto done;
            }
        }
        if (files + dirs + symlinks > MAX_FILES) {
            am_error_set(err, E_DISK_FULL, "Too many archive entries");
            goto done;
        }
    }
    if (res) {
        res->bytes = total;
        res->files = files;
        res->dirs = dirs;
        res->symlinks = symlinks;
    }
    rc = 0;

done:
    if (rootfd >= 0)
        close(rootfd);
    if (gz)
        gzclose(gz);
    else if (fd >= 0)
        close(fd);
    path_set_free(&exact);
    path_set_free(&folded);
    return rc;
}
