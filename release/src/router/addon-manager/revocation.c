#include "addon_manager.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define REVOCATION_DOMAIN "ASUSWRT-MERLIN-ADDONS/REVOCATIONS/V1\n"

static char *revocation_path(am_ctx *ctx, const char *line, const char *channel)
{
    char path[AM_MAX_PATH];
    if (!am_safe_component(line, 8) || !am_safe_component(channel, 16))
        return NULL;
    snprintf(path, sizeof(path), "%s/catalog/%s/%s/revocations.json",
             ctx->state_root, line, channel);
    return strdup(path);
}

static char *revocation_serial_path(am_ctx *ctx, const char *line,
                                    const char *channel)
{
    char path[AM_MAX_PATH];
    if (!am_safe_component(line, 8) || !am_safe_component(channel, 16))
        return NULL;
    snprintf(path, sizeof(path), "%s/serial/%s/%s-revocations.json",
             ctx->state_root, line, channel);
    return strdup(path);
}

static int verify_revocation_signature(am_ctx *ctx, json_t *doc, am_error *err)
{
    json_t *copy;
    const char *key_id = am_json_str(doc, "key_id");
    const char *sig = am_json_str(doc, "signature");
    unsigned char pub[32];
    unsigned char *sigraw = NULL;
    size_t siglen = 0;
    char *canon = NULL;
    size_t canonlen = 0, msglen;
    unsigned char *msg;
    int rc;

    if (!sig || !key_id || !am_key_lookup_public_role(ctx, key_id,
                                                     "revocations", pub)) {
        am_error_set(err, E_KEY, "Untrusted revocation signing key");
        return -1;
    }
    if (am_base64_decode(sig, &sigraw, &siglen) != 0 || siglen != 64) {
        free(sigraw);
        am_error_set(err, E_SIGNATURE, "Invalid revocation signature");
        return -1;
    }
    copy = json_deep_copy(doc);
    if (!copy) {
        free(sigraw);
        am_error_set(err, E_IO, "Out of memory");
        return -1;
    }
    json_object_del(copy, "signature");
    json_object_del(copy, "signatures");
    if (am_canonical_json(copy, &canon, &canonlen, err) != 0) {
        json_decref(copy);
        free(sigraw);
        return -1;
    }
    json_decref(copy);
    msglen = strlen(REVOCATION_DOMAIN) + canonlen;
    msg = malloc(msglen);
    if (!msg) {
        free(canon);
        free(sigraw);
        return -1;
    }
    memcpy(msg, REVOCATION_DOMAIN, strlen(REVOCATION_DOMAIN));
    memcpy(msg + strlen(REVOCATION_DOMAIN), canon, canonlen);
    rc = am_ed25519_verify_raw(pub, msg, msglen, sigraw, siglen);
    free(msg);
    free(canon);
    free(sigraw);
    if (rc != 0) {
        am_error_set(err, E_SIGNATURE, "Revocation signature verification failed");
        return -1;
    }
    return 0;
}

static int revocation_serial_ok(am_ctx *ctx, json_t *doc, am_error *err)
{
    const char *line = am_json_str(doc, "line");
    const char *channel = am_json_str(doc, "channel");
    char *path = revocation_serial_path(ctx, line, channel);
    json_t *old = NULL;
    long long serial, oldserial;
    char sha[65];

    if (!path) {
        am_error_set(err, E_INVALID, "Invalid revocation namespace");
        return -1;
    }
    am_error_clear(err);
    old = am_state_checked_read(path, err);
    if (!old) {
        if (am_path_exists(path)) {
            free(path);
            am_error_set(err, E_STATE_CORRUPT,
                         "Revocation serial state is corrupt");
            return -1;
        }
        am_error_clear(err);
        free(path);
        return 0;
    }
    serial = (long long)json_integer_value(json_object_get(doc, "serial"));
    oldserial = am_json_int_default(old, "serial", 0);
    if (serial < oldserial) {
        json_decref(old);
        free(path);
        am_error_set(err, E_INDEX_ROLLBACK, "Revocation feed would roll back");
        return -1;
    }
    if (serial == oldserial) {
        if (am_json_sha256_hex(doc, sha, err) != 0 ||
            !am_json_str(old, "sha256") || strcmp(sha, am_json_str(old, "sha256"))) {
            json_decref(old);
            free(path);
            am_error_set(err, E_INDEX_ROLLBACK,
                         "Revocation feed equivocation at same serial");
            return -1;
        }
    }
    json_decref(old);
    free(path);
    return 0;
}

int am_revocations_verify_bytes(am_ctx *ctx, const char *line,
                                const char *channel, const char *data,
                                size_t len, json_t **out, am_error *err)
{
    static const char *const keys[] = {
        "schema", "line", "channel", "serial", "generated", "expires",
        "key_id", "revocations", "signature", "signatures", NULL
    };
    json_t *doc;
    json_error_t jerr;
    time_t generated, expires, now;
    const char *s;
    json_t *revs;
    size_t i;

    if (!data || !len || len > 1024 * 1024) {
        am_error_set(err, E_INVALID, "Revocation feed size is invalid");
        return -1;
    }
    doc = json_loadb(data, len, JSON_REJECT_DUPLICATES, &jerr);
    if (!json_is_object(doc) || !am_json_has_only(doc, keys)) {
        if (doc)
            json_decref(doc);
        am_error_set(err, E_INVALID, "Invalid revocation feed JSON");
        return -1;
    }
    if (!json_is_integer(json_object_get(doc, "schema")) ||
        json_integer_value(json_object_get(doc, "schema")) != 1 ||
        !am_json_str(doc, "line") || strcmp(am_json_str(doc, "line"), line) ||
        !am_json_str(doc, "channel") ||
        strcmp(am_json_str(doc, "channel"), channel) ||
        !json_is_integer(json_object_get(doc, "serial")) ||
        json_integer_value(json_object_get(doc, "serial")) < 1) {
        json_decref(doc);
        am_error_set(err, E_INVALID, "Revocation envelope is invalid");
        return -1;
    }
    s = am_json_str(doc, "generated");
    if (!s || am_parse_iso(s, &generated) != 0) {
        json_decref(doc);
        am_error_set(err, E_INVALID, "Revocation generated timestamp is invalid");
        return -1;
    }
    s = am_json_str(doc, "expires");
    if (!s || am_parse_iso(s, &expires) != 0 || expires <= generated ||
        expires > generated + 90 * 86400) {
        json_decref(doc);
        am_error_set(err, E_INVALID, "Revocation expires timestamp is invalid");
        return -1;
    }
    now = time(NULL);
    if (now > expires) {
        json_decref(doc);
        am_error_set(err, E_INDEX_EXPIRED, "Revocation feed has expired");
        return -1;
    }
    revs = json_object_get(doc, "revocations");
    if (!json_is_array(revs) || json_array_size(revs) > 512) {
        json_decref(doc);
        am_error_set(err, E_INVALID, "Revocation list is invalid");
        return -1;
    }
    for (i = 0; i < json_array_size(revs); i++) {
        json_t *r = json_array_get(revs, i);
        const char *id = am_json_str(r, "id");
        const char *vers = am_json_str(r, "versions");
        const char *severity = am_json_str(r, "severity");
        const char *action = am_json_str(r, "action");
        (void)vers;
        if (!am_valid_addon_id(id) || !json_is_array(json_object_get(r, "versions")) ||
            !severity || (strcmp(severity, "low") && strcmp(severity, "medium") &&
                          strcmp(severity, "high") && strcmp(severity, "critical")) ||
            !action || (strcmp(action, "warn") && strcmp(action, "block_update") &&
                        strcmp(action, "block_install") && strcmp(action, "stop_and_block"))) {
            json_decref(doc);
            am_error_set(err, E_INVALID, "Revocation entry is invalid");
            return -1;
        }
    }
    if (verify_revocation_signature(ctx, doc, err) != 0 ||
        revocation_serial_ok(ctx, doc, err) != 0) {
        json_decref(doc);
        return -1;
    }
    *out = doc;
    return 0;
}

int am_revocations_store(am_ctx *ctx, json_t *doc, am_error *err)
{
    const char *line = am_json_str(doc, "line");
    const char *channel = am_json_str(doc, "channel");
    char *path = revocation_path(ctx, line, channel);
    char *spath = revocation_serial_path(ctx, line, channel);
    char *dump;
    char sha[65];
    json_t *serial;

    if (!path || !spath) {
        free(path);
        free(spath);
        am_error_set(err, E_INVALID, "Invalid revocation namespace");
        return -1;
    }
    dump = json_dumps(doc, JSON_COMPACT | JSON_SORT_KEYS);
    if (!dump || am_write_file_atomic(path, dump, strlen(dump), 0600) != 0) {
        free(dump);
        free(path);
        free(spath);
        am_error_set(err, E_IO, "Cannot store revocation feed");
        return -1;
    }
    free(dump);
    free(path);
    if (am_json_sha256_hex(doc, sha, err) != 0) {
        free(spath);
        return -1;
    }
    serial = json_pack("{s:s,s:s,s:I,s:s,s:s}", "line", line, "channel",
                       channel, "serial",
                       (json_int_t)json_integer_value(json_object_get(doc, "serial")),
                       "sha256", sha, "generated",
                       am_json_str(doc, "generated"));
    if (!serial) {
        free(spath);
        return -1;
    }
    if (am_state_checked_write(spath, serial, 0600, err) != 0) {
        json_decref(serial);
        free(spath);
        return -1;
    }
    json_decref(serial);
    free(spath);
    return 0;
}

json_t *am_revocations_load(am_ctx *ctx, const char *line, const char *channel,
                            am_error *err)
{
    char *path = revocation_path(ctx, line, channel);
    char *buf = NULL;
    size_t len = 0;
    json_t *doc;
    json_error_t jerr;

    if (!path) {
        am_error_set(err, E_INVALID, "Invalid revocation namespace");
        return NULL;
    }
    if (am_read_file(path, &buf, &len, 1024 * 1024) != 0) {
        free(path);
        if (errno != ENOENT)
            am_error_set(err, E_IO, "Cannot read revocation feed");
        return NULL;
    }
    free(path);
    doc = json_loadb(buf, len, JSON_REJECT_DUPLICATES, &jerr);
    free(buf);
    if (!json_is_object(doc)) {
        if (doc)
            json_decref(doc);
        am_error_set(err, E_STATE_CORRUPT, "Cached revocation feed is invalid");
        return NULL;
    }
    return doc;
}

int am_revocations_refresh(am_ctx *ctx, const char *line, const char *channel,
                           am_error *err)
{
    char path[AM_MAX_PATH];
    char *buf = NULL;
    size_t len = 0;
    json_t *doc = NULL;

    snprintf(path, sizeof(path), "%s/incoming/%s-%s-revocations.json",
             ctx->state_root, line, channel);
    if (am_read_file(path, &buf, &len, 1024 * 1024) != 0) {
        const char *url = getenv("ADDON_MANAGER_REVOCATIONS_URL");
        char default_url[256];
        if ((!url || !*url) && !ctx->host_test) {
            snprintf(default_url, sizeof(default_url),
                     "https://catalog.asuswrt-merlin.net/addons/%s/%s/revocations.json",
                     line, channel);
            url = default_url;
        }
        if (errno == ENOENT && url && *url) {
            am_error derr;
            am_error_clear(&derr);
            if (am_http_get_to_file(ctx, url, path, 1024 * 1024, &derr) != 0) {
                am_error_set(err, derr.set ? derr.code : E_IO, "%s",
                             derr.set ? derr.message : "Revocation download failed");
                return -1;
            }
            if (am_read_file(path, &buf, &len, 1024 * 1024) != 0) {
                am_error_set(err, E_IO, "Cannot read downloaded revocation feed");
                return -1;
            }
        } else if (errno == ENOENT) {
            return 0; /* revocation refresh is optional */
        } else {
            am_error_set(err, E_IO, "Cannot read staged revocation feed");
            return -1;
        }
    }
    if (am_revocations_verify_bytes(ctx, line, channel, buf, len, &doc, err) != 0) {
        free(buf);
        return -1;
    }
    free(buf);
    if (am_revocations_store(ctx, doc, err) != 0) {
        json_decref(doc);
        return -1;
    }
    json_decref(doc);
    am_audit(ctx, "revocations.refresh", json_pack("{s:s,s:s}", "line", line,
                                                   "channel", channel));
    return 0;
}

static int revocation_action_rank(const char *action)
{
    if (!action || !*action)
        return 3; /* fail closed on malformed entries */
    if (!strcmp(action, "warn"))
        return 0;
    if (!strcmp(action, "block_update"))
        return 1;
    if (!strcmp(action, "block_install"))
        return 2;
    if (!strcmp(action, "stop_and_block"))
        return 3;
    return 3;
}

int am_revocation_check_for(am_ctx *ctx, const char *id, const char *version,
                            am_revocation_context context, char *why,
                            size_t whylen, am_error *err)
{
    json_t *feed = am_revocations_load(ctx, ctx->line, ctx->settings.channel,
                                       err);
    json_t *revs;
    size_t i;
    int matched = 0;
    int strongest = -1;
    const char *strongest_sev = NULL;
    const char *strongest_act = NULL;

    if (!feed) {
        if (err && err->set)
            return -1;
        am_error_clear(err);
        return 0;
    }
    revs = json_object_get(feed, "revocations");
    for (i = 0; json_is_array(revs) && i < json_array_size(revs); i++) {
        json_t *r = json_array_get(revs, i);
        const char *rid = am_json_str(r, "id");
        json_t *versions;
        size_t j;
        int hit = 0;
        if (!rid || strcmp(rid, id))
            continue;
        versions = json_object_get(r, "versions");
        for (j = 0; json_is_array(versions) && j < json_array_size(versions); j++) {
            const char *v = json_string_value(json_array_get(versions, j));
            if (v && (!strcmp(v, "*") ||
                      (version && !strcmp(v, version)))) {
                hit = 1;
                break;
            }
        }
        if (hit) {
            const char *sev = am_json_str(r, "severity");
            const char *act = am_json_str(r, "action");
            int rank = revocation_action_rank(act);
            matched = 1;
            if (rank > strongest) {
                strongest = rank;
                strongest_sev = sev;
                strongest_act = act && *act ? act : "stop_and_block";
            }
        }
    }
    json_decref(feed);
    if (!matched) {
        am_error_clear(err);
        return 0;
    }
    if (why)
        snprintf(why, whylen, "%s (%s/%s)", id,
                 strongest_sev ? strongest_sev : "?",
                 strongest_act ? strongest_act : "?");
    /*
     * New installs of any listed version are blocked regardless of action.
     * Updates of any listed version are blocked too; action only controls
     * whether an already-installed service may keep running.
     */
    if (context == AM_REVOCATION_START && strongest < 3) {
        am_error_clear(err);
        return 0;
    }
    am_error_set(err, E_REVOKED, "Version %s of %s is revoked for %s",
                 version ? version : "(none)", id,
                 context == AM_REVOCATION_UPDATE ? "update" :
                 context == AM_REVOCATION_START ? "start" :
                 context == AM_REVOCATION_INSTALL ? "install" : "use");
    return -1;
}

int am_revocation_check(am_ctx *ctx, const char *id, const char *version,
                        char *why, size_t whylen, am_error *err)
{
    return am_revocation_check_for(ctx, id, version, AM_REVOCATION_FLAG,
                                   why, whylen, err);
}
