#include "addon_manager.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/vfs.h>
#include <unistd.h>

#ifndef EXT2_SUPER_MAGIC
#define EXT2_SUPER_MAGIC 0xef53
#endif

char *am_serial_path(am_ctx *ctx, const char *line, const char *channel)
{
    char path[AM_MAX_PATH];
    if (!am_safe_component(line, 8) || !am_safe_component(channel, 16))
        return NULL;
    snprintf(path, sizeof(path), "%s/serial/%s/%s.json", ctx->state_root, line, channel);
    return strdup(path);
}

char *am_catalog_path(am_ctx *ctx, const char *line, const char *channel)
{
    char path[AM_MAX_PATH];
    if (!am_safe_component(line, 8) || !am_safe_component(channel, 16))
        return NULL;
    snprintf(path, sizeof(path), "%s/catalog/%s/%s/index.json", ctx->state_root, line, channel);
    return strdup(path);
}

char *am_installed_path(am_ctx *ctx, const char *id)
{
    char path[AM_MAX_PATH];
    if (!am_valid_addon_id(id))
        return NULL;
    snprintf(path, sizeof(path), "%s/installed/%s.json", ctx->state_root, id);
    return strdup(path);
}

char *am_manifest_path(am_ctx *ctx, const char *id)
{
    char path[AM_MAX_PATH];
    if (!am_valid_addon_id(id))
        return NULL;
    snprintf(path, sizeof(path), "%s/installed/%s.manifest", ctx->state_root, id);
    return strdup(path);
}

int am_state_checked_write(const char *path, json_t *value, mode_t mode, am_error *err)
{
    json_t *copy;
    char *dump;
    int rc;

    if (!json_is_object(value)) {
        am_error_set(err, E_INVALID, "State document must be an object");
        return -1;
    }
    copy = json_deep_copy(value);
    if (!copy) {
        am_error_set(err, E_IO, "Out of memory");
        return -1;
    }
    json_object_del(copy, "checksum");
    {
        char sum[65];
        if (am_json_checksum(copy, sum, err) != 0) {
            json_decref(copy);
            return -1;
        }
        if (json_object_set_new(copy, "checksum", json_string(sum)) != 0) {
            json_decref(copy);
            am_error_set(err, E_IO, "Out of memory");
            return -1;
        }
    }
    dump = json_dumps(copy, JSON_COMPACT | JSON_SORT_KEYS);
    json_decref(copy);
    if (!dump) {
        am_error_set(err, E_IO, "Cannot serialize state");
        return -1;
    }
    rc = am_write_file_atomic(path, dump, strlen(dump), mode);
    free(dump);
    if (rc != 0) {
        am_error_set(err, E_IO, "Cannot write %s: %s", path, strerror(errno));
        return -1;
    }
    return 0;
}

json_t *am_state_checked_read(const char *path, am_error *err)
{
    char *buf = NULL;
    size_t len = 0;
    json_t *doc;
    json_error_t jerr;
    const char *stored_sum = NULL;
    char actual[65];

    if (am_read_file(path, &buf, &len, 8u * 1024u * 1024u) != 0) {
        if (errno != ENOENT)
            am_error_set(err, E_IO, "Cannot read %s: %s", path, strerror(errno));
        return NULL;
    }
    doc = json_loadb(buf, len, JSON_REJECT_DUPLICATES, &jerr);
    free(buf);
    if (!json_is_object(doc)) {
        if (doc)
            json_decref(doc);
        am_error_set(err, E_STATE_CORRUPT, "Invalid JSON in %s: %s", path, jerr.text);
        return NULL;
    }
    if (json_unpack(doc, "{s:s}", "checksum", &stored_sum) != 0 ||
        !stored_sum || am_json_checksum(doc, actual, err) != 0 ||
        strcmp(stored_sum, actual) != 0) {
        json_decref(doc);
        am_error_set(err, E_STATE_CORRUPT, "Checksum mismatch in %s", path);
        return NULL;
    }
    return doc;
}

int am_state_ensure(am_ctx *ctx)
{
    const char *subdirs[] = {
        "", "/serial", "/installed", "/jobs", "/catalog", "/keys",
        "/cache", "/cache/icons", "/dnsmasq.d", "/diagnostics", "/incoming",
        "/external", NULL
    };
    char path[AM_MAX_PATH];
    int i;

    if (am_mkdir_p(ctx->state_root, 0700) != 0)
        return -1;
    for (i = 0; subdirs[i]; i++) {
        snprintf(path, sizeof(path), "%s%s", ctx->state_root, subdirs[i]);
        if (am_mkdir_p(path, 0700) != 0)
            return -1;
    }
    if (am_mkdir_p(ctx->storage_root, 0755) == 0) {
        const char *storedirs[] = {
            "/releases", "/current", "/data", "/cache", "/cache/artifacts",
            "/run", "/backups", "/logs", NULL
        };
        for (i = 0; storedirs[i]; i++) {
            snprintf(path, sizeof(path), "%s%s", ctx->storage_root, storedirs[i]);
            if (am_mkdir_p(path, 0755) != 0) {
                /* Degraded mode; storage-ready/install re-check later. */
                (void)0;
            }
        }
    }
    /* Degraded mode: /opt may be absent before USB mount. Gate/storage ops
     * report E_STORAGE_OFFLINE instead of refusing to start the daemon. */
    return 0;
}

static json_t *am_default_state(am_ctx *ctx)
{
    json_t *state = json_object();
    json_t *settings = am_settings_doc(ctx);
    if (!state || !settings) {
        if (state)
            json_decref(state);
        if (settings)
            json_decref(settings);
        return NULL;
    }
    json_object_set_new(state, "state_schema", json_integer(1));
    json_object_set_new(state, "generated", json_string(""));
    json_object_set_new(state, "settings", settings);
    json_object_set_new(state, "storage_identity", json_object());
    json_object_set_new(state, "entware", json_pack("{s:s}", "state", "unknown"));
    json_object_set_new(state, "last_catalog_check", json_null());
    return state;
}

json_t *am_state_load(am_ctx *ctx, am_error *err)
{
    char path[AM_MAX_PATH];
    json_t *doc;

    snprintf(path, sizeof(path), "%s/state.json", ctx->state_root);
    doc = am_state_checked_read(path, err);
    if (!doc) {
        if (err && err->set) {
            if (!strcmp(err->code, E_IO) && errno == ENOENT)
                am_error_clear(err);
            else
                return NULL;
        }
        doc = am_default_state(ctx);
        if (!doc) {
            am_error_set(err, E_IO, "Cannot allocate state");
            return NULL;
        }
        {
            char now[32];
            am_now_iso(now, sizeof(now));
            json_object_set_new(doc, "generated", json_string(now));
        }
        if (am_state_save(ctx, doc, err) != 0) {
            json_decref(doc);
            return NULL;
        }
        return doc;
    }
    if (!json_is_object(json_object_get(doc, "settings"))) {
        json_decref(doc);
        am_error_set(err, E_STATE_CORRUPT, "State has no settings object");
        return NULL;
    }
    am_settings_from_doc(ctx, json_object_get(doc, "settings"));
    return doc;
}

int am_state_save(am_ctx *ctx, json_t *state, am_error *err)
{
    char path[AM_MAX_PATH];
    json_t *settings = am_settings_doc(ctx);
    if (!settings) {
        am_error_set(err, E_IO, "Out of memory");
        return -1;
    }
    json_object_set_new(state, "settings", settings);
    snprintf(path, sizeof(path), "%s/state.json", ctx->state_root);
    return am_state_checked_write(path, state, 0600, err);
}

json_t *am_settings_doc(am_ctx *ctx)
{
    return json_pack("{s:s,s:s,s:b,s:b,s:b,s:i}",
                     "channel", ctx->settings.channel,
                     "auto_update", ctx->settings.auto_update,
                     "advanced", ctx->settings.advanced ? 1 : 0,
                     "allow_wan_exposure", ctx->settings.allow_wan_exposure ? 1 : 0,
                     "safe_mode", ctx->settings.safe_mode ? 1 : 0,
                     "refresh_hours", ctx->settings.refresh_hours);
}

void am_settings_from_doc(am_ctx *ctx, json_t *doc)
{
    const char *s;
    if (!json_is_object(doc))
        return;
    s = am_json_str(doc, "channel");
    if (s && (!strcmp(s, "stable") || !strcmp(s, "beta")))
        snprintf(ctx->settings.channel, sizeof(ctx->settings.channel), "%s", s);
    s = am_json_str(doc, "auto_update");
    if (s && (!strcmp(s, "off") || !strcmp(s, "security") || !strcmp(s, "all")))
        snprintf(ctx->settings.auto_update, sizeof(ctx->settings.auto_update), "%s", s);
    s = am_json_str(doc, "line");
    if (s && (!strcmp(s, "3006") || !strcmp(s, "3004")))
        snprintf(ctx->settings.line, sizeof(ctx->settings.line), "%s", s);
    ctx->settings.advanced = am_json_bool_default(doc, "advanced", 0);
    ctx->settings.allow_wan_exposure = am_json_bool_default(doc, "allow_wan_exposure", 0);
    ctx->settings.safe_mode = am_json_bool_default(doc, "safe_mode", 0);
    ctx->settings.refresh_hours = (int)am_json_int_default(doc, "refresh_hours", 24);
    if (ctx->settings.refresh_hours < 1 || ctx->settings.refresh_hours > 168)
        ctx->settings.refresh_hours = 24;
}

int am_settings_set(am_ctx *ctx, json_t *req, am_error *err)
{
    static const char *const allowed[] = {
        "channel", "auto_update", "advanced", "allow_wan_exposure",
        "safe_mode", "refresh_hours", "settings", "op", "request_id",
        "reauth_token", NULL
    };
    json_t *settings = req;
    json_t *state;
    const char *key;
    json_t *value;
    int wants_wan = 0;

    if (json_is_object(json_object_get(req, "settings")))
        settings = json_object_get(req, "settings");
    if (!am_json_has_only(req, allowed)) {
        am_error_set(err, E_INVALID, "Unknown settings.set field");
        return -1;
    }
    am_error_clear(err);
    state = am_state_load(ctx, err);
    if (!state)
        return -1;
    json_object_foreach(settings, key, value) {
        if (!strcmp(key, "channel")) {
            const char *v = json_string_value(value);
            if (!json_is_string(value) ||
                (strcmp(v, "stable") && strcmp(v, "beta"))) {
                am_error_set(err, E_INVALID, "channel must be stable or beta");
                goto fail;
            }
            snprintf(ctx->settings.channel, sizeof(ctx->settings.channel), "%s", v);
        } else if (!strcmp(key, "auto_update")) {
            const char *v = json_string_value(value);
            if (!json_is_string(value) ||
                (strcmp(v, "off") && strcmp(v, "security") && strcmp(v, "all"))) {
                am_error_set(err, E_INVALID, "auto_update must be off, security or all");
                goto fail;
            }
            snprintf(ctx->settings.auto_update, sizeof(ctx->settings.auto_update), "%s", v);
        } else if (!strcmp(key, "advanced")) {
            if (!json_is_boolean(value)) {
                am_error_set(err, E_INVALID, "advanced must be boolean");
                goto fail;
            }
            ctx->settings.advanced = json_is_true(value);
        } else if (!strcmp(key, "allow_wan_exposure")) {
            if (!json_is_boolean(value)) {
                am_error_set(err, E_INVALID, "allow_wan_exposure must be boolean");
                goto fail;
            }
            ctx->settings.allow_wan_exposure = json_is_true(value);
            wants_wan = json_is_true(value);
        } else if (!strcmp(key, "safe_mode")) {
            if (!json_is_boolean(value)) {
                am_error_set(err, E_INVALID, "safe_mode must be boolean");
                goto fail;
            }
            ctx->settings.safe_mode = json_is_true(value);
        } else if (!strcmp(key, "refresh_hours")) {
            if (!json_is_integer(value) || json_integer_value(value) < 1 ||
                json_integer_value(value) > 168) {
                am_error_set(err, E_INVALID, "refresh_hours must be 1..168");
                goto fail;
            }
            ctx->settings.refresh_hours = (int)json_integer_value(value);
        } else if (strcmp(key, "settings") && strcmp(key, "op") &&
                   strcmp(key, "request_id") && strcmp(key, "reauth_token")) {
            am_error_set(err, E_INVALID, "Unknown setting %s", key);
            goto fail;
        }
    }
    if (wants_wan) {
        const char *token = am_json_str(req, "reauth_token");
        if (!token || !*token) {
            am_error_set(err, E_PERMISSION,
                         "allow_wan_exposure requires re-auth");
            goto fail;
        }
        if (am_reauth_verify(ctx, token, "addons", err) != 0)
            goto fail;
    }
    if (am_state_save(ctx, state, err) != 0)
        goto fail;
    json_decref(state);
    return 0;

fail:
    json_decref(state);
    return -1;
}

json_t *am_serial_load(am_ctx *ctx, const char *line, const char *channel)
{
    char *path = am_serial_path(ctx, line, channel);
    json_t *doc = NULL;
    am_error err;
    am_error_clear(&err);
    if (!path)
        return NULL;
    doc = am_state_checked_read(path, &err);
    free(path);
    return doc;
}

int am_serial_save(am_ctx *ctx, const char *line, const char *channel, json_t *doc)
{
    char *path = am_serial_path(ctx, line, channel);
    am_error err;
    int rc;
    am_error_clear(&err);
    if (!path)
        return -1;
    {
        char dir[AM_MAX_PATH];
        snprintf(dir, sizeof(dir), "%s/serial/%s", ctx->state_root, line);
        am_mkdir_p(dir, 0700);
    }
    rc = am_state_checked_write(path, doc, 0600, &err);
    free(path);
    return rc;
}

json_t *am_installed_load(am_ctx *ctx, const char *id, am_error *err)
{
    char *path = am_installed_path(ctx, id);
    json_t *doc;
    if (!path) {
        am_error_set(err, E_INVALID, "Invalid add-on id");
        return NULL;
    }
    doc = am_state_checked_read(path, err);
    free(path);
    return doc;
}

int am_installed_save(am_ctx *ctx, const char *id, json_t *doc, am_error *err)
{
    char *path = am_installed_path(ctx, id);
    int rc;
    if (!path) {
        am_error_set(err, E_INVALID, "Invalid add-on id");
        return -1;
    }
    rc = am_state_checked_write(path, doc, 0600, err);
    free(path);
    return rc;
}

int am_installed_remove(am_ctx *ctx, const char *id, am_error *err)
{
    char *path = am_installed_path(ctx, id);
    char *manifest = am_manifest_path(ctx, id);
    int rc = 0;
    if (!path || !manifest) {
        free(path);
        free(manifest);
        am_error_set(err, E_INVALID, "Invalid add-on id");
        return -1;
    }
    if (unlink(path) != 0 && errno != ENOENT)
        rc = -1;
    if (unlink(manifest) != 0 && errno != ENOENT)
        rc = -1;
    free(path);
    free(manifest);
    if (rc != 0)
        am_error_set(err, E_IO, "Cannot remove installed record");
    return rc;
}

json_t *am_installed_list(am_ctx *ctx)
{
    char dirpath[AM_MAX_PATH];
    DIR *d;
    struct dirent *de;
    json_t *arr = json_array();

    if (!arr)
        return NULL;
    snprintf(dirpath, sizeof(dirpath), "%s/installed", ctx->state_root);
    d = opendir(dirpath);
    if (!d)
        return arr;
    while ((de = readdir(d)) != NULL) {
        size_t n = strlen(de->d_name);
        char id[AM_MAX_ID + 1];
        json_t *doc;
        am_error err;
        if (n < 6 || strcmp(de->d_name + n - 5, ".json"))
            continue;
        if (n - 5 > AM_MAX_ID)
            continue;
        memcpy(id, de->d_name, n - 5);
        id[n - 5] = '\0';
        if (!am_valid_addon_id(id))
            continue;
        am_error_clear(&err);
        doc = am_installed_load(ctx, id, &err);
        if (doc) {
            json_array_append_new(arr, doc);
        }
    }
    closedir(d);
    return arr;
}

int am_storage_mount_ready(am_ctx *ctx, char *why, size_t whylen)
{
    struct stat st;
    const char *root = ctx->storage_root;

    if (stat(root, &st) != 0 || !S_ISDIR(st.st_mode)) {
        if (why)
            snprintf(why, whylen, "storage root is unavailable");
        return 0;
    }
    if (!ctx->host_test && st.st_uid != 0) {
        if (why)
            snprintf(why, whylen, "storage root is not root-owned");
        return 0;
    }
#ifdef __linux__
    if (!ctx->host_test) {
        struct statfs fs;
        if (statfs(root, &fs) != 0 ||
            (unsigned long)fs.f_type != EXT2_SUPER_MAGIC) {
            if (why)
                snprintf(why, whylen,
                         "storage filesystem is not ext3/ext4 (ownership/symlinks required)");
            return 0;
        }
    }
#endif
    if (access(root, W_OK | X_OK) != 0) {
        if (why)
            snprintf(why, whylen, "storage root is not writable");
        return 0;
    }
    if (why)
        snprintf(why, whylen, "ready");
    return 1;
}

int am_storage_ready(am_ctx *ctx, char *why, size_t whylen)
{
    struct stat st;
    if (ctx->settings.safe_mode) {
        if (why)
            snprintf(why, whylen, "safe mode is enabled");
        return 0;
    }
    if (!am_storage_mount_ready(ctx, why, whylen))
        return 0;
    if (stat(ctx->storage_root, &st) != 0)
        return 0;
    /*
     * Storage identity is durable but not a trust root. If state says the
     * mount changed, fail closed and require the Add-ons change-storage /
     * adoption flow instead of auto-starting from a different USB device.
     */
    {
        char path[AM_MAX_PATH];
        json_t *state;
        json_t *identity;
        am_error ignore;
        snprintf(path, sizeof(path), "%s/state.json", ctx->state_root);
        am_error_clear(&ignore);
        state = am_state_checked_read(path, &ignore);
        if (!state && ignore.set && !strcmp(ignore.code, E_STATE_CORRUPT)) {
            if (why)
                snprintf(why, whylen, "state is corrupt: %s", ignore.message);
            return 0;
        }
        if (state) {
            identity = json_object_get(state, "storage_identity");
            if (json_is_object(identity) && json_object_size(identity) > 0) {
                long long olddev = am_json_int_default(identity, "dev", -1);
                long long oldino = am_json_int_default(identity, "ino", -1);
                if (olddev != (long long)st.st_dev ||
                    oldino != (long long)st.st_ino) {
                    json_decref(state);
                    if (why)
                        snprintf(why, whylen, "storage identity changed");
                    return 0;
                }
            }
            json_decref(state);
        }
    }
    if (why)
        snprintf(why, whylen, "ready");
    return 1;
}
