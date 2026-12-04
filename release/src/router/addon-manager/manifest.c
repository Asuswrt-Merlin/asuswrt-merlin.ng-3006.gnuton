#include "addon_manager.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int append_entry(json_t *files, const char *root, const char *rel,
                        const struct stat *st, am_error *err)
{
    json_t *entry;
    char full[AM_MAX_PATH];
    char digest[65] = "";

    if (snprintf(full, sizeof(full), "%s/%s", root, rel) >= (int)sizeof(full)) {
        am_error_set(err, E_INVALID, "Manifest path is too long");
        return -1;
    }
    if (S_ISREG(st->st_mode)) {
        unsigned char raw[32];
        unsigned long long size;
        if (am_sha256_file(full, raw, &size, err) != 0)
            return -1;
        if (size != (unsigned long long)st->st_size) {
            am_error_set(err, E_HASH, "File size changed while hashing %s", rel);
            return -1;
        }
        am_sha256_hex(raw, digest);
        entry = json_pack("{s:s,s:s,s:i,s:i,s:i,s:I,s:s}",
                          "path", rel,
                          "type", "regular",
                          "mode", (int)(st->st_mode & 07777),
                          "uid", (int)st->st_uid,
                          "gid", (int)st->st_gid,
                          "size", (json_int_t)st->st_size,
                          "sha256", digest);
    } else if (S_ISLNK(st->st_mode)) {
        char target[AM_MAX_PATH];
        ssize_t n = readlink(full, target, sizeof(target) - 1);
        if (n < 0) {
            am_error_set(err, E_IO, "Cannot read symlink %s", rel);
            return -1;
        }
        target[n] = '\0';
        entry = json_pack("{s:s,s:s,s:i,s:i,s:i,s:s,s:s}",
                          "path", rel,
                          "type", "symlink",
                          "mode", (int)(st->st_mode & 07777),
                          "uid", (int)st->st_uid,
                          "gid", (int)st->st_gid,
                          "target", target,
                          "sha256", "");
        if (!entry) {
            am_error_set(err, E_IO, "Out of memory");
            return -1;
        }
        json_array_append_new(files, entry);
        return 0;
    } else if (S_ISDIR(st->st_mode)) {
        entry = json_pack("{s:s,s:s,s:i,s:i,s:i,s:I,s:s}",
                          "path", rel,
                          "type", "directory",
                          "mode", (int)(st->st_mode & 07777),
                          "uid", (int)st->st_uid,
                          "gid", (int)st->st_gid,
                          "size", (json_int_t)0,
                          "sha256", "");
    } else {
        am_error_set(err, E_INVALID, "Unsupported file type in release: %s", rel);
        return -1;
    }
    if (!entry) {
        am_error_set(err, E_IO, "Out of memory");
        return -1;
    }
    json_array_append_new(files, entry);
    return 0;
}

static int walk_manifest(json_t *files, const char *root, const char *rel,
                         am_error *err)
{
    char dirpath[AM_MAX_PATH];
    DIR *d;
    struct dirent *de;

    snprintf(dirpath, sizeof(dirpath), "%s%s%s", root, rel[0] ? "/" : "", rel);
    d = opendir(dirpath);
    if (!d) {
        am_error_set(err, E_IO, "Cannot read release directory %s", rel);
        return -1;
    }
    while ((de = readdir(d)) != NULL) {
        char child[AM_MAX_PATH];
        struct stat st;
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        if (snprintf(child, sizeof(child), "%s%s%s", rel, rel[0] ? "/" : "",
                     de->d_name) >= (int)sizeof(child)) {
            closedir(d);
            am_error_set(err, E_INVALID, "Release path is too long");
            return -1;
        }
        {
            char full[AM_MAX_PATH];
            snprintf(full, sizeof(full), "%s/%s", root, child);
            if (lstat(full, &st) != 0) {
                closedir(d);
                am_error_set(err, E_IO, "Cannot stat %s", child);
                return -1;
            }
        }
        if (S_ISDIR(st.st_mode)) {
            if (append_entry(files, root, child, &st, err) != 0) {
                closedir(d);
                return -1;
            }
            if (walk_manifest(files, root, child, err) != 0) {
                closedir(d);
                return -1;
            }
        } else {
            if (append_entry(files, root, child, &st, err) != 0) {
                closedir(d);
                return -1;
            }
        }
    }
    closedir(d);
    return 0;
}

static int entry_cmp(const void *a, const void *b)
{
    json_t *ja = *(json_t *const *)a;
    json_t *jb = *(json_t *const *)b;
    return strcmp(am_json_str(ja, "path"), am_json_str(jb, "path"));
}

json_t *am_manifest_build(const char *root, const char *id, const char *version,
                          am_error *err)
{
    json_t *files = json_array();
    json_t *doc;
    size_t i, n;
    json_t **sorted;

    if (!files)
        return NULL;
    if (walk_manifest(files, root, "", err) != 0) {
        json_decref(files);
        return NULL;
    }
    n = json_array_size(files);
    sorted = calloc(n ? n : 1, sizeof(*sorted));
    if (!sorted) {
        json_decref(files);
        am_error_set(err, E_IO, "Out of memory");
        return NULL;
    }
    for (i = 0; i < n; i++)
        sorted[i] = json_array_get(files, i);
    qsort(sorted, n, sizeof(*sorted), entry_cmp);
    {
        json_t *ordered = json_array();
        if (!ordered) {
            free(sorted);
            json_decref(files);
            return NULL;
        }
        for (i = 0; i < n; i++)
            json_array_append(ordered, sorted[i]);
        json_decref(files);
        files = ordered;
    }
    free(sorted);
    doc = json_pack("{s:i,s:s,s:s,s:s,s:o}",
                    "schema", 1, "id", id, "version", version,
                    "generated", "", "files", files);
    if (!doc) {
        json_decref(files);
        am_error_set(err, E_IO, "Out of memory");
        return NULL;
    }
    {
        char now[32];
        am_now_iso(now, sizeof(now));
        json_object_set_new(doc, "generated", json_string(now));
    }
    return doc;
}

int am_manifest_write(am_ctx *ctx, const char *id, json_t *manifest, am_error *err)
{
    char *path = am_manifest_path(ctx, id);
    int rc;
    if (!path) {
        am_error_set(err, E_INVALID, "Invalid add-on id");
        return -1;
    }
    rc = am_state_checked_write(path, manifest, 0600, err);
    free(path);
    return rc;
}

json_t *am_manifest_load(am_ctx *ctx, const char *id, am_error *err)
{
    char *path = am_manifest_path(ctx, id);
    json_t *doc;
    if (!path) {
        am_error_set(err, E_INVALID, "Invalid add-on id");
        return NULL;
    }
    doc = am_state_checked_read(path, err);
    free(path);
    return doc;
}

int am_manifest_hash(json_t *manifest, char out[65], am_error *err)
{
    return am_json_sha256_hex(manifest, out, err);
}

static int manifest_path_ok(const char *path)
{
    char tmp[AM_MAX_PATH];
    char *p, *save = NULL;
    if (!path || !*path || path[0] == '/' || strlen(path) > 255 ||
        strchr(path, '\\'))
        return 0;
    snprintf(tmp, sizeof(tmp), "%s", path);
    p = strtok_r(tmp, "/", &save);
    while (p) {
        if (!strcmp(p, ".") || !strcmp(p, ".."))
            return 0;
        p = strtok_r(NULL, "/", &save);
    }
    return 1;
}

static int verify_entry(const char *root, json_t *entry, am_error *err)
{
    const char *path = am_json_str(entry, "path");
    const char *type = am_json_str(entry, "type");
    char full[AM_MAX_PATH];
    struct stat st;

    if (!manifest_path_ok(path)) {
        am_error_set(err, E_STATE_CORRUPT, "Manifest path is unsafe");
        return -1;
    }
    snprintf(full, sizeof(full), "%s/%s", root, path);
    if (lstat(full, &st) != 0) {
        am_error_set(err, E_HASH, "Installed file is missing: %s", path);
        return -1;
    }
    if (strcmp(type, "directory") == 0) {
        if (!S_ISDIR(st.st_mode)) {
            am_error_set(err, E_HASH, "Expected directory: %s", path);
            return -1;
        }
    } else if (strcmp(type, "regular") == 0) {
        unsigned char raw[32];
        char actual[65];
        if (!S_ISREG(st.st_mode)) {
            am_error_set(err, E_HASH, "Expected regular file: %s", path);
            return -1;
        }
        if ((long long)st.st_size != am_json_int_default(entry, "size", -1)) {
            am_error_set(err, E_HASH, "File size mismatch: %s", path);
            return -1;
        }
        if (am_sha256_file(full, raw, NULL, err) != 0)
            return -1;
        am_sha256_hex(raw, actual);
        if (strcmp(actual, am_json_str(entry, "sha256"))) {
            am_error_set(err, E_HASH, "File hash mismatch: %s", path);
            return -1;
        }
    } else if (strcmp(type, "symlink") == 0) {
        char target[AM_MAX_PATH];
        ssize_t n;
        if (!S_ISLNK(st.st_mode)) {
            am_error_set(err, E_HASH, "Expected symlink: %s", path);
            return -1;
        }
        n = readlink(full, target, sizeof(target) - 1);
        if (n < 0) {
            am_error_set(err, E_IO, "Cannot read symlink: %s", path);
            return -1;
        }
        target[n] = '\0';
        if (strcmp(target, am_json_str(entry, "target"))) {
            am_error_set(err, E_HASH, "Symlink target mismatch: %s", path);
            return -1;
        }
    } else {
        am_error_set(err, E_STATE_CORRUPT, "Unknown manifest entry type");
        return -1;
    }
    if ((int)(st.st_mode & 07777) != (int)am_json_int_default(entry, "mode", -1)) {
        am_error_set(err, E_HASH, "File mode mismatch: %s", path);
        return -1;
    }
    if ((int)st.st_uid != (int)am_json_int_default(entry, "uid", -1) ||
        (int)st.st_gid != (int)am_json_int_default(entry, "gid", -1)) {
        am_error_set(err, E_HASH, "File ownership mismatch: %s", path);
        return -1;
    }
    return 0;
}

int am_manifest_verify(const char *root, json_t *manifest, am_error *err)
{
    json_t *files;
    size_t i;

    if (!json_is_object(manifest) ||
        !json_is_array(json_object_get(manifest, "files"))) {
        am_error_set(err, E_STATE_CORRUPT, "Manifest structure is invalid");
        return -1;
    }
    files = json_object_get(manifest, "files");
    for (i = 0; i < json_array_size(files); i++) {
        if (verify_entry(root, json_array_get(files, i), err) != 0)
            return -1;
    }
    /*
     * Extra files in the release directory are treated as tampering. Data,
     * logs, and backups live outside releases/<id>/<version>.
     */
    {
        json_t *actual = am_manifest_build(root, "", "", err);
        size_t j, n;
        if (!actual)
            return -1;
        n = json_array_size(json_object_get(actual, "files"));
        for (j = 0; j < n; j++) {
            json_t *a = json_array_get(json_object_get(actual, "files"), j);
            const char *p = am_json_str(a, "path");
            int found = 0;
            for (i = 0; i < json_array_size(files); i++) {
                if (!strcmp(p, am_json_str(json_array_get(files, i), "path"))) {
                    found = 1;
                    break;
                }
            }
            if (!found) {
                json_decref(actual);
                am_error_set(err, E_HASH, "Unexpected file in release: %s", p);
                return -1;
            }
        }
        json_decref(actual);
    }
    return 0;
}
