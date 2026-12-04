#include "addon_manager.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <openssl/pem.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define INDEX_DOMAIN "ASUSWRT-MERLIN-ADDONS/INDEX/V1\n"

static int semver_ok(const char *s){
    int a, b, c;
    char tail;
    if (!s)
        return 0;
    return sscanf(s, "%d.%d.%d%c", &a, &b, &c, &tail) == 3 &&
           a >= 0 && b >= 0 && c >= 0;
}

static int version_cmp(const char *a, const char *b)
{
    int a1 = 0, a2 = 0, a3 = 0, b1 = 0, b2 = 0, b3 = 0;
    sscanf(a, "%d.%d.%d", &a1, &a2, &a3);
    sscanf(b, "%d.%d.%d", &b1, &b2, &b3);
    if (a1 != b1)
        return a1 < b1 ? -1 : 1;
    if (a2 != b2)
        return a2 < b2 ? -1 : 1;
    if (a3 != b3)
        return a3 < b3 ? -1 : 1;
    return 0;
}

/* Parse the numeric firmware ordering used by the design. */
static int fw_cmp(const char *a, const char *b)
{
    int al, am, ab, bl, bm, bb;
    if (!a || !b)
        return 0;
    if (sscanf(a, "%d.%d.%d", &al, &am, &ab) != 3 ||
        sscanf(b, "%d.%d.%d", &bl, &bm, &bb) != 3)
        return strcmp(a, b);
    if (al != bl)
        return al < bl ? -1 : 1;
    if (am != bm)
        return am < bm ? -1 : 1;
    if (ab != bb)
        return ab < bb ? -1 : 1;
    return 0;
}

static int load_public_key_file(const char *path, unsigned char out[32])
{
    char *buf = NULL;
    size_t len = 0;
    char *p, *end;
    unsigned char *raw = NULL;
    size_t rawlen = 0;
    int rc = -1;

    if (strstr(path, ".pem")) {
        FILE *fp = fopen(path, "r");
        EVP_PKEY *pkey;
        size_t outlen = 32;
        if (!fp)
            return -1;
        pkey = PEM_read_PUBKEY(fp, NULL, NULL, NULL);
        fclose(fp);
        if (!pkey)
            return -1;
        if (EVP_PKEY_id(pkey) == EVP_PKEY_ED25519 &&
            EVP_PKEY_get_raw_public_key(pkey, out, &outlen) == 1 &&
            outlen == 32)
            rc = 0;
        EVP_PKEY_free(pkey);
        return rc;
    }
    if (am_read_file(path, &buf, &len, 16384) != 0)
        return -1;
    p = am_trim(buf);
    if (*p == '{') {
        json_t *doc = json_loads(p, JSON_REJECT_DUPLICATES, NULL);
        const char *b64 = am_json_str(doc, "public_key");
        if (!b64) {
            json_decref(doc);
            free(buf);
            return -1;
        }
        rc = am_base64_decode(b64, &raw, &rawlen);
        if (rc == 0 && rawlen == 32)
            memcpy(out, raw, 32);
        else
            rc = -1;
        free(raw);
        json_decref(doc);
        free(buf);
        return rc;
    }
    /* Strip trailing newline; a .pub file is one base64 raw key. */
    end = p + strlen(p);
    while (end > p && isspace((unsigned char)end[-1]))
        *--end = '\0';
    rc = am_base64_decode(p, &raw, &rawlen);
    if (rc == 0 && rawlen == 32)
        memcpy(out, raw, 32);
    else
        rc = -1;
    free(raw);
    free(buf);
    return rc;
}

static int json_key_allowed(const char *path, const char *role)
{
    char *buf = NULL;
    size_t len = 0;
    json_t *doc;
    json_error_t jerr;
    json_t *roles;
    const char *s;
    time_t now = time(NULL), t;
    int ok = 1;

    /*
     * Raw .pub keys are role-less for compatibility. JSON key files may add
     * roles/validity; when present they are enforced. Key rotation records and
     * revocation feeds still need the root-signature verifier (TODO).
     */
    if (!strstr(path, ".json") || am_read_file(path, &buf, &len, 65536) != 0)
        return 1;
    doc = json_loadb(buf, len, JSON_REJECT_DUPLICATES, &jerr);
    free(buf);
    if (!json_is_object(doc))
        return 0;
    roles = json_object_get(doc, "roles");
    if (roles) {
        size_t i;
        ok = 0;
        for (i = 0; json_is_array(roles) && i < json_array_size(roles); i++) {
            s = json_string_value(json_array_get(roles, i));
            if (s && role && !strcmp(s, role)) {
                ok = 1;
                break;
            }
        }
    }
    s = am_json_str(doc, "not_before");
    if (s && am_parse_iso(s, &t) == 0 && now < t)
        ok = 0;
    s = am_json_str(doc, "not_after");
    if (s && am_parse_iso(s, &t) == 0 && now > t)
        ok = 0;
    json_decref(doc);
    return ok;
}

static int key_is_trusted_role(am_ctx *ctx, const char *key_id,
                               const char *role, unsigned char pub[32])
{
    char path[AM_MAX_PATH];
    const char *dirs[2];
    int i;

    if (!am_valid_key_id(key_id))
        return 0;
    dirs[0] = ctx->settings.trusted_key_dir;
    dirs[1] = ctx->state_root;
    for (i = 0; i < 2; i++) {
        const char *names[3] = { ".pub", ".pem", ".json" };
        int n;
        for (n = 0; n < 3; n++) {
            if (i == 1)
                snprintf(path, sizeof(path), "%s/keys/%s%s", dirs[i], key_id,
                         names[n]);
            else
                snprintf(path, sizeof(path), "%s/%s%s", dirs[i], key_id,
                         names[n]);
            if (load_public_key_file(path, pub) == 0)
                return json_key_allowed(path, role);
        }
    }
    return 0;
}

static int key_is_trusted(am_ctx *ctx, const char *key_id, unsigned char pub[32])
{
    return key_is_trusted_role(ctx, key_id, NULL, pub);
}

int am_key_lookup_public(am_ctx *ctx, const char *key_id, unsigned char pub[32])
{
    return key_is_trusted(ctx, key_id, pub);
}

int am_key_lookup_public_role(am_ctx *ctx, const char *key_id,
                              const char *role, unsigned char pub[32])
{
    return key_is_trusted_role(ctx, key_id, role, pub);
}

static int verify_one_signature(am_ctx *ctx, json_t *canonical_doc,
                                const char *key_id, const char *alg,
                                const char *value, am_error *err)
{
    unsigned char pub[32];
    unsigned char *sig = NULL;
    size_t siglen = 0;
    char *canon = NULL;
    size_t canonlen = 0;
    char *msg = NULL;
    size_t msglen;
    int rc;

    if (!key_id || !am_valid_key_id(key_id)) {
        am_error_set(err, E_SIGNATURE, "Invalid or missing signature key_id");
        return -1;
    }
    if (!alg || strcmp(alg, "Ed25519")) {
        am_error_set(err, E_SIGNATURE, "Only Ed25519 is supported");
        return -1;
    }
    if (!key_is_trusted_role(ctx, key_id, "index", pub)) {
        am_error_set(err, E_KEY, "Untrusted or role-invalid signing key %s", key_id);
        return -1;
    }
    if (am_base64_decode(value, &sig, &siglen) != 0 || siglen != 64) {
        free(sig);
        am_error_set(err, E_SIGNATURE, "Invalid Ed25519 signature encoding");
        return -1;
    }
    /* Canonicalization still includes key_id/signature metadata only where
     * those are ordinary data; top-level signature members were removed. */
    if (am_canonical_json(canonical_doc, &canon, &canonlen, err) != 0) {
        free(sig);
        return -1;
    }
    msglen = strlen(INDEX_DOMAIN) + canonlen;
    msg = malloc(msglen + 1);
    if (!msg) {
        free(sig);
        free(canon);
        am_error_set(err, E_IO, "Out of memory");
        return -1;
    }
    memcpy(msg, INDEX_DOMAIN, strlen(INDEX_DOMAIN));
    memcpy(msg + strlen(INDEX_DOMAIN), canon, canonlen);
    rc = am_ed25519_verify_raw(pub, (unsigned char *)msg, msglen,
                               sig, siglen);
    free(msg);
    free(canon);
    free(sig);
    if (rc != 0) {
        am_error_set(err, E_SIGNATURE, "Index signature verification failed");
        return -1;
    }
    return 0;
}

static int envelope_signature_ok(am_ctx *ctx, json_t *doc, am_error *err)
{
    json_t *copy;
    const char *key_id = am_json_str(doc, "key_id");
    const char *sig = am_json_str(doc, "signature");
    json_t *extra;
    size_t i;
    int ok = 0;

    if (!sig || !key_id) {
        am_error_set(err, E_SIGNATURE, "Index signature and key_id are required");
        return -1;
    }
    copy = json_deep_copy(doc);
    if (!copy) {
        am_error_set(err, E_IO, "Out of memory");
        return -1;
    }
    json_object_del(copy, "signature");
    json_object_del(copy, "signatures");
    if (verify_one_signature(ctx, copy, key_id, "Ed25519", sig, err) == 0)
        ok = 1;
    else
        am_error_clear(err);
    extra = json_object_get(doc, "signatures");
    if (!ok && extra && json_is_array(extra)) {
        if (json_array_size(extra) > 4) {
            json_decref(copy);
            am_error_set(err, E_SIGNATURE, "Too many rotation signatures");
            return -1;
        }
        for (i = 0; i < json_array_size(extra); i++) {
            json_t *s = json_array_get(extra, i);
            const char *kid = am_json_str(s, "key_id");
            const char *val = am_json_str(s, "value");
            const char *alg = am_json_str(s, "alg");
            if (verify_one_signature(ctx, copy, kid, alg, val, err) == 0) {
                ok = 1;
                am_error_clear(err);
                break;
            }
            am_error_clear(err);
        }
    }
    json_decref(copy);
    if (!ok) {
        am_error_set(err, E_SIGNATURE, "No trusted index signature verified");
        return -1;
    }
    return 0;
}

static int json_depth_check(json_t *value, int depth)
{
    size_t i;
    if (depth > 16)
        return 0;
    if (json_is_object(value)) {
        json_t *child;
        const char *key;
        json_object_foreach(value, key, child) {
            (void)key;
            if (!json_depth_check(child, depth + 1))
                return 0;
        }
    } else if (json_is_array(value)) {
        for (i = 0; i < json_array_size(value); i++)
            if (!json_depth_check(json_array_get(value, i), depth + 1))
                return 0;
    }
    return 1;
}

static int validate_envelope(am_ctx *ctx, json_t *doc, const char *line,
                             const char *channel, int check_time, am_error *err)
{
    static const char *const top_keys[] = {
        "schema", "line", "channel", "serial", "generated", "expires",
        "min_manager", "key_id", "signature", "signatures", "addons", NULL
    };
    const char *v;
    json_t *j;
    time_t generated, expires, now;

    if (!json_is_object(doc)) {
        am_error_set(err, E_INVALID, "Index is not a JSON object");
        return -1;
    }
    if (!json_depth_check(doc, 0)) {
        am_error_set(err, E_INVALID, "Index nesting exceeds 16");
        return -1;
    }
    if (!am_json_has_only(doc, top_keys)) {
        am_error_set(err, E_INVALID, "Unknown top-level index field");
        return -1;
    }
    j = json_object_get(doc, "schema");
    if (!json_is_integer(j) || json_integer_value(j) != 1) {
        am_error_set(err, E_UNSUPPORTED, "Unsupported catalog schema");
        return -1;
    }
    v = am_json_str(doc, "line");
    if (!v || strcmp(v, line) || strcmp(v, ctx->line)) {
        am_error_set(err, E_INVALID, "Catalog line mismatch");
        return -1;
    }
    v = am_json_str(doc, "channel");
    if (!v || strcmp(v, channel)) {
        am_error_set(err, E_INVALID, "Catalog channel mismatch");
        return -1;
    }
    j = json_object_get(doc, "serial");
    if (!json_is_integer(j) || json_integer_value(j) < 1) {
        am_error_set(err, E_INVALID, "Invalid catalog serial");
        return -1;
    }
    v = am_json_str(doc, "generated");
    if (!v || am_parse_iso(v, &generated) != 0) {
        am_error_set(err, E_INVALID, "Invalid generated timestamp");
        return -1;
    }
    v = am_json_str(doc, "expires");
    if (!v || am_parse_iso(v, &expires) != 0 || expires <= generated ||
        expires > generated + 90 * 86400) {
        am_error_set(err, E_INVALID, "Invalid expires timestamp");
        return -1;
    }
    v = am_json_str(doc, "min_manager");
    if (!semver_ok(v)) {
        am_error_set(err, E_INVALID, "Invalid min_manager");
        return -1;
    }
    if (version_cmp(v, AM_VERSION) > 0) {
        am_error_set(err, E_UNSUPPORTED, "Manager %s is older than required %s",
                     AM_VERSION, v);
        return -1;
    }
    if (!am_valid_key_id(am_json_str(doc, "key_id"))) {
        am_error_set(err, E_SIGNATURE, "Invalid index key_id");
        return -1;
    }
    if (!json_is_string(json_object_get(doc, "signature"))) {
        am_error_set(err, E_SIGNATURE, "Index signature is required");
        return -1;
    }
    if (check_time) {
        now = time(NULL);
        if (now < generated - 86400) {
            am_error_set(err, E_CLOCK, "Router clock is before catalog generation");
            return -1;
        }
        if (now > expires) {
            am_error_set(err, E_INDEX_EXPIRED, "Catalog index has expired");
            return -1;
        }
    }
    if (!json_is_array(json_object_get(doc, "addons"))) {
        am_error_set(err, E_INVALID, "Index addons must be an array");
        return -1;
    }
    return 0;
}

int am_index_check_serial(am_ctx *ctx, json_t *doc, am_error *err)
{
    const char *line = am_json_str(doc, "line");
    const char *channel = am_json_str(doc, "channel");
    json_t *stored;
    long long new_serial, old_serial;
    char sha[65];
    const char *old_sha = NULL;
    time_t generated, old_generated;

    new_serial = (long long)json_integer_value(json_object_get(doc, "serial"));
    stored = am_serial_load(ctx, line, channel);
    if (!stored) {
        char path[AM_MAX_PATH];
        snprintf(path, sizeof(path), "%s/serial/%s/%s.json", ctx->state_root,
                 line, channel);
        if (am_path_exists(path)) {
            am_error_set(err, E_STATE_CORRUPT,
                         "Serial record exists but cannot be read");
            return -1;
        }
        return 0;
    }
    old_serial = am_json_int_default(stored, "serial", 0);
    old_sha = am_json_str(stored, "sha256");
    if (new_serial < old_serial) {
        json_decref(stored);
        am_error_set(err, E_INDEX_ROLLBACK, "Catalog serial would go backwards");
        return -1;
    }
    if (new_serial == old_serial) {
        if (am_json_sha256_hex(doc, sha, err) != 0) {
            json_decref(stored);
            return -1;
        }
        if (!old_sha || strcmp(sha, old_sha)) {
            json_decref(stored);
            am_error_set(err, E_INDEX_ROLLBACK, "Catalog equivocation at same serial");
            return -1;
        }
    } else {
        if (am_parse_iso(am_json_str(doc, "generated"), &generated) == 0 &&
            am_parse_iso(am_json_str(stored, "generated"), &old_generated) == 0 &&
            generated < old_generated) {
            json_decref(stored);
            am_error_set(err, E_INDEX_ROLLBACK,
                         "New catalog generated timestamp is older");
            return -1;
        }
    }
    json_decref(stored);
    return 0;
}

int am_index_verify_bytes(am_ctx *ctx, const char *line, const char *channel,
                          const char *data, size_t len, json_t **out, am_error *err)
{
    json_t *doc;
    json_error_t jerr;

    if (!data || !len || len > AM_MAX_INDEX) {
        am_error_set(err, E_INVALID, "Index size is invalid");
        return -1;
    }
    memset(&jerr, 0, sizeof(jerr));
    doc = json_loadb(data, len, JSON_REJECT_DUPLICATES, &jerr);
    if (!doc) {
        am_error_set(err, E_INVALID, "Invalid catalog JSON: %s", jerr.text);
        return -1;
    }
    if (validate_envelope(ctx, doc, line, channel, 1, err) != 0 ||
        envelope_signature_ok(ctx, doc, err) != 0 ||
        am_index_check_serial(ctx, doc, err) != 0 ||
        am_index_validate_addons(ctx, doc, err) != 0) {
        json_decref(doc);
        return -1;
    }
    *out = doc;
    return 0;
}

int am_index_verify_file(am_ctx *ctx, const char *line, const char *channel,
                         const char *path, json_t **out, am_error *err)
{
    char *buf = NULL;
    size_t len = 0;
    int rc;
    if (am_read_file(path, &buf, &len, AM_MAX_INDEX) != 0) {
        am_error_set(err, E_IO, "Cannot read index %s: %s", path, strerror(errno));
        return -1;
    }
    rc = am_index_verify_bytes(ctx, line, channel, buf, len, out, err);
    free(buf);
    return rc;
}

static int addon_id_seen(json_t *addons, size_t upto, const char *id)
{
    size_t i;
    for (i = 0; i < upto; i++) {
        const char *other = am_json_str(json_array_get(addons, i), "id");
        if (other && !strcmp(other, id))
            return 1;
    }
    return 0;
}

static int version_seen(json_t *versions, size_t upto, const char *v)
{
    size_t i;
    for (i = 0; i < upto; i++) {
        const char *other = am_json_str(json_array_get(versions, i), "version");
        if (other && !strcmp(other, v))
            return 1;
    }
    return 0;
}

static int url_ok(const char *url)
{
    const char *p;
    if (!url || strncmp(url, "https://", 8) != 0 || strlen(url) > 2048)
        return 0;
    if (strchr(url, '@'))
        return 0;
    p = url + 8;
    if (!*p || *p == '/' || *p == '.')
        return 0;
    if (strstr(url, "/../") || strstr(url, "/./") || strstr(url, "%2f") ||
        strstr(url, "%2F") || strstr(url, "%5c") || strstr(url, "%5C"))
        return 0;
    return 1;
}

static int service_exec_ok(const char *exec)
{
    const char *p;
    if (!exec || !*exec || *exec == '/' || strstr(exec, "..") ||
        strstr(exec, "/opt/etc/init.d/"))
        return 0;
    for (p = exec; *p; p++) {
        if (strchr(";&|`$<>\\\"'\n\r\t", *p))
            return 0;
    }
    return 1;
}

static int check_string_field(json_t *obj, const char *key, size_t minlen,
                              size_t maxlen)
{
    json_t *v = json_object_get(obj, key);
    size_t len;
    if (!json_is_string(v))
        return 0;
    len = strlen(json_string_value(v));
    return len >= minlen && len <= maxlen;
}

static int validate_version(am_ctx *ctx, json_t *addon, json_t *ver,
                            const char *trust, am_error *err)
{
    /*
     * v1 validates the install-relevant subset of catalog-schema.md and
     * rejects unknown version keys. It does not yet implement every typed
     * permission cross-reference, dependency-closure hash check, revocation
     * severity table, or icon PNG parser; those remain explicit TODOs.
     */
    static const char *const version_keys[] = {
        "version", "released", "min_fw", "max_fw", "models", "arch", "compat",
        "artifact_type", "dependency_mode", "url", "sha256", "size",
        "signature", "key_id", "dependencies", "dependency_lock", "conflicts",
        "provides", "permissions", "service", "config_schema", "firewall",
        "dns", "hooks", "backup_paths", "update_policy", "breaking",
        "manual_update", "security", "changelog", "locales", NULL
    };
    const char *v = am_json_str(ver, "version");
    const char *text;
    json_t *j;
    time_t released, now;

    (void)addon;
    if (!am_valid_version(v) || version_seen(json_object_get(addon, "versions"),
                                             0, v)) {
        /* duplicate check happens in caller with an index; here only syntax */
        am_error_set(err, E_INVALID, "Invalid version string");
        return -1;
    }
    if (!am_json_has_only(ver, version_keys)) {
        am_error_set(err, E_INVALID, "Unknown version field in %s", v);
        return -1;
    }
    text = am_json_str(ver, "released");
    if (!text || strlen(text) != 10 ||
        am_parse_iso(text, &released) != 0) {
        /* Dates use YYYY-MM-DD; append time for the shared parser. */
        char tmp[32];
        if (!text || strlen(text) != 10)
            goto bad_release;
        snprintf(tmp, sizeof(tmp), "%sT00:00:00Z", text);
        if (am_parse_iso(tmp, &released) != 0)
            goto bad_release;
    }
    now = time(NULL);
    if (released > now + 86400) {
        am_error_set(err, E_INVALID, "Version release date is in the future");
        return -1;
    }
    if (!check_string_field(ver, "min_fw", 1, 64)) {
        am_error_set(err, E_INVALID, "Version min_fw missing");
        return -1;
    }
    j = json_object_get(ver, "models");
    if (!json_is_array(j) || json_array_size(j) < 1 || json_array_size(j) > 64) {
        am_error_set(err, E_INVALID, "Version models array invalid");
        return -1;
    }
    j = json_object_get(ver, "arch");
    if (!json_is_array(j) || json_array_size(j) != 1) {
        am_error_set(err, E_INVALID, "Version arch must have one entry");
        return -1;
    }
    text = am_json_str(ver, "artifact_type");
    if (!text || (strcmp(text, "bundle") && strcmp(text, "ipk"))) {
        am_error_set(err, E_INVALID, "Invalid artifact_type");
        return -1;
    }
    text = am_json_str(ver, "dependency_mode");
    if (!text || (strcmp(text, "private-bundle") && strcmp(text, "shared-opkg"))) {
        am_error_set(err, E_INVALID, "Invalid dependency_mode");
        return -1;
    }
    if (!url_ok(am_json_str(ver, "url"))) {
        am_error_set(err, E_INVALID, "Artifact URL is not an allowlisted HTTPS URL");
        return -1;
    }
    if (!am_valid_hex64(am_json_str(ver, "sha256"))) {
        am_error_set(err, E_INVALID, "Artifact sha256 invalid");
        return -1;
    }
    j = json_object_get(ver, "size");
    if (!json_is_integer(j) || json_integer_value(j) < 1 ||
        (unsigned long long)json_integer_value(j) > AM_MAX_ARTIFACT) {
        am_error_set(err, E_INVALID, "Artifact size invalid");
        return -1;
    }
    if (!strcmp(trust, "verified") || !strcmp(trust, "community")) {
        if (!am_json_str(ver, "signature") || !am_json_str(ver, "key_id")) {
            am_error_set(err, E_SIGNATURE,
                         "Verified/community artifacts require signatures");
            return -1;
        }
    }
    j = json_object_get(ver, "permissions");
    if (j && (!json_is_array(j) || json_array_size(j) > 32)) {
        am_error_set(err, E_INVALID, "Permissions array invalid");
        return -1;
    }
    j = json_object_get(ver, "service");
    if (j) {
        const char *exec = am_json_str(j, "exec");
        if (!service_exec_ok(exec)) {
            am_error_set(err, E_INVALID, "Service exec path is unsafe");
            return -1;
        }
        text = am_json_str(j, "type");
        if (!text || (strcmp(text, "supervised") && strcmp(text, "init"))) {
            am_error_set(err, E_INVALID, "Invalid service type");
            return -1;
        }
        text = am_json_str(j, "user");
        if (!text || (strcmp(text, "addon") && strcmp(text, "root"))) {
            am_error_set(err, E_INVALID, "Invalid service user");
            return -1;
        }
    }
    if (!check_string_field(ver, "changelog", 1, 8192)) {
        am_error_set(err, E_INVALID, "Version changelog missing");
        return -1;
    }
    return 0;

bad_release:
    am_error_set(err, E_INVALID, "Invalid version released date");
    return -1;
}

int am_index_validate_addons(am_ctx *ctx, json_t *doc, am_error *err)
{
    json_t *addons = json_object_get(doc, "addons");
    size_t i, n;
    const char *channel = am_json_str(doc, "channel");

    if (!json_is_array(addons))
        return -1;
    n = json_array_size(addons);
    if (n > 512) {
        am_error_set(err, E_INVALID, "Too many add-ons in catalog");
        return -1;
    }
    for (i = 0; i < n; i++) {
        json_t *addon = json_array_get(addons, i);
        const char *id = am_json_str(addon, "id");
        const char *trust;
        json_t *versions;
        size_t j;
        static const char *const addon_keys[] = {
            "id", "publisher", "name", "summary", "description", "category",
            "license", "source", "support", "trust", "icon", "ui", "locales",
            "versions", NULL
        };
        if (!json_is_object(addon) || !am_json_has_only(addon, addon_keys)) {
            am_error_set(err, E_INVALID, "Invalid add-on object");
            return -1;
        }
        if (!am_valid_addon_id(id) || addon_id_seen(addons, i, id)) {
            am_error_set(err, E_INVALID, "Invalid or duplicate add-on id");
            return -1;
        }
        if (!check_string_field(addon, "publisher", 1, 64) ||
            !check_string_field(addon, "name", 1, 64) ||
            !check_string_field(addon, "summary", 1, 160) ||
            !check_string_field(addon, "description", 1, 8192)) {
            am_error_set(err, E_INVALID, "Add-on display fields invalid for %s", id);
            return -1;
        }
        trust = am_json_str(json_object_get(addon, "trust"), "level");
        if (!trust || (strcmp(trust, "verified") && strcmp(trust, "community") &&
                       strcmp(trust, "unverified"))) {
            am_error_set(err, E_INVALID, "Add-on trust level invalid for %s", id);
            return -1;
        }
        if (channel && !strcmp(channel, "stable") && strcmp(trust, "verified")) {
            am_error_set(err, E_INVALID, "Stable catalog contains non-verified add-on");
            return -1;
        }
        versions = json_object_get(addon, "versions");
        if (!json_is_array(versions) || json_array_size(versions) < 1 ||
            json_array_size(versions) > 40) {
            am_error_set(err, E_INVALID, "Add-on versions invalid for %s", id);
            return -1;
        }
        for (j = 0; j < json_array_size(versions); j++) {
            json_t *ver = json_array_get(versions, j);
            const char *v = am_json_str(ver, "version");
            if (j > 0 && version_seen(versions, j, v)) {
                am_error_set(err, E_INVALID, "Duplicate version %s in %s", v, id);
                return -1;
            }
            if (validate_version(ctx, addon, ver, trust, err) != 0)
                return -1;
        }
    }
    return 0;
}

int am_catalog_store(am_ctx *ctx, json_t *doc, am_error *err)
{
    const char *line = am_json_str(doc, "line");
    const char *channel = am_json_str(doc, "channel");
    char *path;
    char *dump;
    char sha[65];
    json_t *serial;

    path = am_catalog_path(ctx, line, channel);
    if (!path) {
        am_error_set(err, E_INVALID, "Invalid catalog namespace");
        return -1;
    }
    {
        char dir[AM_MAX_PATH];
        snprintf(dir, sizeof(dir), "%s/catalog/%s/%s", ctx->state_root, line, channel);
        if (am_mkdir_p(dir, 0700) != 0) {
            free(path);
            am_error_set(err, E_IO, "Cannot create catalog directory");
            return -1;
        }
    }
    dump = json_dumps(doc, JSON_COMPACT | JSON_SORT_KEYS);
    if (!dump) {
        free(path);
        am_error_set(err, E_IO, "Cannot serialize catalog");
        return -1;
    }
    if (am_write_file_atomic(path, dump, strlen(dump), 0600) != 0) {
        free(dump);
        free(path);
        am_error_set(err, E_IO, "Cannot store catalog");
        return -1;
    }
    if (am_json_sha256_hex(doc, sha, err) != 0) {
        free(dump);
        free(path);
        return -1;
    }
    free(dump);
    free(path);
    serial = json_pack("{s:s,s:s,s:I,s:s,s:s,s:s}",
                       "line", line, "channel", channel,
                       "serial", (json_int_t)json_integer_value(json_object_get(doc, "serial")),
                       "sha256", sha,
                       "generated", am_json_str(doc, "generated"),
                       "key_id", am_json_str(doc, "key_id"));
    if (!serial) {
        am_error_set(err, E_IO, "Out of memory");
        return -1;
    }
    if (am_serial_save(ctx, line, channel, serial) != 0) {
        json_decref(serial);
        am_error_set(err, E_IO, "Cannot store catalog serial");
        return -1;
    }
    json_decref(serial);
    return 0;
}

/* Load and re-verify a cached index signature without enforcing freshness. */
static json_t *load_cached(am_ctx *ctx, const char *line, const char *channel,
                           int *stale, am_error *err)
{
    char *path = am_catalog_path(ctx, line, channel);
    char *buf = NULL;
    size_t len = 0;
    json_t *doc;
    json_error_t jerr;
    time_t expires;

    if (!path) {
        am_error_set(err, E_INVALID, "Invalid catalog namespace");
        return NULL;
    }
    if (am_read_file(path, &buf, &len, AM_MAX_INDEX) != 0) {
        free(path);
        if (errno != ENOENT)
            am_error_set(err, E_IO, "Cannot read cached catalog");
        return NULL;
    }
    free(path);
    doc = json_loadb(buf, len, JSON_REJECT_DUPLICATES, &jerr);
    free(buf);
    if (!doc) {
        am_error_set(err, E_STATE_CORRUPT, "Cached catalog JSON is invalid");
        return NULL;
    }
    if (validate_envelope(ctx, doc, line, channel, 0, err) != 0 ||
        envelope_signature_ok(ctx, doc, err) != 0) {
        json_decref(doc);
        return NULL;
    }
    if (stale) {
        *stale = 0;
        if (am_parse_iso(am_json_str(doc, "expires"), &expires) == 0 &&
            time(NULL) > expires)
            *stale = 1;
    }
    return doc;
}

json_t *am_catalog_load(am_ctx *ctx, const char *line, const char *channel,
                        am_error *err)
{
    return load_cached(ctx, line, channel, NULL, err);
}

int am_catalog_refresh(am_ctx *ctx, json_t *request, am_error *err)
{
    char path[AM_MAX_PATH];
    json_t *doc = NULL;
    json_t *state;
    const char *channel = ctx->settings.channel;

    /*
     * v1 refresh consumes a root-staged file. A CLI-only "url" field can
     * download it with the HTTPS net helper; addons.cgi rejects arbitrary
     * URLs, so the browser can never choose a catalog source.
     */
    snprintf(path, sizeof(path), "%s/incoming/%s-%s-index.json",
             ctx->state_root, ctx->line, channel);
    if (!am_path_exists(path)) {
        const char *url = am_json_str(request, "url");
        if (!url) {
            am_error_set(err, E_NOT_FOUND,
                         "No staged catalog index; use catalog.refresh --url or --file");
            return -1;
        }
        if (am_http_get_to_file(ctx, url, path, AM_MAX_INDEX, err) != 0)
            return -1;
    }
    if (am_index_verify_file(ctx, ctx->line, channel, path, &doc, err) != 0)
        return -1;
    if (am_catalog_store(ctx, doc, err) != 0) {
        json_decref(doc);
        return -1;
    }
    json_decref(doc);
    if (am_revocations_refresh(ctx, ctx->line, channel, err) != 0)
        return -1;
    state = am_state_load(ctx, err);
    if (state) {
        char now[32];
        am_now_iso(now, sizeof(now));
        json_object_set_new(state, "last_catalog_check", json_string(now));
        am_state_save(ctx, state, err);
        json_decref(state);
    }
    am_audit(ctx, "catalog.refresh", json_pack("{s:s,s:s}", "line", ctx->line,
                                               "channel", channel));
    return 0;
}

json_t *am_catalog_find_addon(json_t *catalog, const char *id)
{
    json_t *addons;
    size_t i;
    if (!json_is_object(catalog))
        return NULL;
    addons = json_object_get(catalog, "addons");
    if (!json_is_array(addons))
        return NULL;
    for (i = 0; i < json_array_size(addons); i++) {
        json_t *addon = json_array_get(addons, i);
        const char *aid = am_json_str(addon, "id");
        if (aid && !strcmp(aid, id))
            return addon;
    }
    return NULL;
}

json_t *am_catalog_find_version(json_t *addon, const char *version)
{
    json_t *versions;
    size_t i;
    if (!json_is_object(addon))
        return NULL;
    versions = json_object_get(addon, "versions");
    if (!json_is_array(versions))
        return NULL;
    for (i = 0; i < json_array_size(versions); i++) {
        json_t *v = json_array_get(versions, i);
        const char *s = am_json_str(v, "version");
        if (s && !strcmp(s, version))
            return v;
    }
    return NULL;
}

int am_version_compatible(am_ctx *ctx, json_t *ver, char *why, size_t whylen)
{
    const char *fw = getenv("ADDON_MANAGER_FW");
    const char *model = getenv("ADDON_MANAGER_MODEL");
    const char *arch = getenv("ADDON_MANAGER_ARCH");
    const char *min_fw = am_json_str(ver, "min_fw");
    const char *max_fw = am_json_str(ver, "max_fw");
    json_t *models = json_object_get(ver, "models");
    json_t *archs = json_object_get(ver, "arch");
    size_t i;
    int found = 0;

    if (!fw || !*fw)
        fw = "3006.102.9_1-gnuton1";
    if (!arch || !*arch)
        arch = "aarch64";
    if (min_fw && fw_cmp(fw, min_fw) < 0) {
        if (why)
            snprintf(why, whylen, "firmware is older than min_fw");
        return 0;
    }
    if (max_fw && fw_cmp(fw, max_fw) > 0) {
        if (why)
            snprintf(why, whylen, "firmware is newer than max_fw");
        return 0;
    }
    if (json_is_array(models) && model && *model) {
        for (i = 0; i < json_array_size(models); i++) {
            const char *m = json_string_value(json_array_get(models, i));
            if (m && (!strcmp(m, "*") || !strcmp(m, model))) {
                found = 1;
                break;
            }
        }
        if (!found) {
            if (why)
                snprintf(why, whylen, "model %s is not supported", model);
            return 0;
        }
    }
    found = 0;
    if (json_is_array(archs)) {
        for (i = 0; i < json_array_size(archs); i++) {
            const char *a = json_string_value(json_array_get(archs, i));
            if (a && (!strcmp(a, arch) || (!strcmp(a, "armv7") && !strcmp(arch, "armv7l")))) {
                found = 1;
                break;
            }
        }
        if (!found) {
            if (why)
                snprintf(why, whylen, "architecture %s is not supported", arch);
            return 0;
        }
    }
    if (why)
        snprintf(why, whylen, "compatible");
    return 1;
}

json_t *am_catalog_addon_summary(am_ctx *ctx, json_t *catalog, am_error *err)
{
    json_t *arr = json_array();
    json_t *addons = json_object_get(catalog, "addons");
    size_t i;

    (void)ctx;
    (void)err;
    if (!arr)
        return NULL;
    for (i = 0; json_is_array(addons) && i < json_array_size(addons); i++) {
        json_t *addon = json_array_get(addons, i);
        json_t *versions = json_object_get(addon, "versions");
        json_t *latest = NULL;
        json_t *item;
        const char *trust = am_json_str(json_object_get(addon, "trust"), "level");
        size_t j;
        for (j = 0; json_is_array(versions) && j < json_array_size(versions); j++) {
            json_t *v = json_array_get(versions, j);
            if (!latest || version_cmp(am_json_str(v, "version"),
                                       am_json_str(latest, "version")) > 0)
                latest = v;
        }
        item = json_pack("{s:s,s:s,s:s,s:s,s:s,s:s,s:b,s:b,s:b}",
                         "id", am_json_str(addon, "id"),
                         "name", am_json_str(addon, "name"),
                         "summary", am_json_str(addon, "summary"),
                         "trust", trust ? trust : "unverified",
                         "category", am_json_str(addon, "category"),
                         "version", latest ? am_json_str(latest, "version") : "",
                         "installed", 0, "compatible", 1, "revoked", 0);
        if (item) {
            static const char *const copy_fields[] = {
                "publisher", "license", "source", "support", "icon", "ui",
                "locales", NULL
            };
            static const char *const ver_fields[] = {
                "released", "min_fw", "max_fw", "models", "arch", "breaking",
                "manual_update", "security", "update_policy", "size", NULL
            };
            size_t k;
            for (k = 0; copy_fields[k]; k++) {
                json_t *v = json_object_get(addon, copy_fields[k]);
                if (v)
                    json_object_set(item, copy_fields[k], v);
            }
            for (k = 0; latest && ver_fields[k]; k++) {
                json_t *v = json_object_get(latest, ver_fields[k]);
                if (v)
                    json_object_set(item, ver_fields[k], v);
            }
            {
                am_error e;
                json_t *inst;
                am_error_clear(&e);
                inst = am_installed_load(ctx, am_json_str(addon, "id"), &e);
                json_object_set_new(item, "installed", json_boolean(inst != NULL));
                if (inst)
                    json_decref(inst);
            }
            if (latest)
                json_object_set_new(item, "compatible",
                                    json_boolean(am_version_compatible(ctx, latest,
                                                                       NULL, 0)));
            {
                am_error e;
                am_error_clear(&e);
                json_object_set_new(item, "revoked",
                                    json_boolean(am_revocation_check(
                                        ctx, am_json_str(addon, "id"),
                                        latest ? am_json_str(latest, "version") : "",
                                        NULL, 0, &e) != 0 &&
                                        !strcmp(e.code, E_REVOKED)));
            }
            json_array_append_new(arr, item);
        }
    }
    return arr;
}

json_t *am_catalog_detail(am_ctx *ctx, const char *id, const char *version,
                          am_error *err)
{
    int stale = 0;
    json_t *doc = load_cached(ctx, ctx->line, ctx->settings.channel, &stale, err);
    json_t *addon;
    json_t *ver = NULL;
    json_t *out;

    if (!doc)
        return NULL;
    addon = am_catalog_find_addon(doc, id);
    if (!addon) {
        json_decref(doc);
        am_error_set(err, E_NOT_FOUND, "Add-on is not in the catalog");
        return NULL;
    }
    if (version)
        ver = am_catalog_find_version(addon, version);
    else {
        json_t *versions = json_object_get(addon, "versions");
        size_t i;
        for (i = 0; json_is_array(versions) && i < json_array_size(versions); i++) {
            json_t *v = json_array_get(versions, i);
            if (!ver || strcmp(am_json_str(v, "version"),
                               am_json_str(ver, "version")) > 0)
                ver = v;
        }
    }
    if (!ver) {
        json_decref(doc);
        am_error_set(err, E_NOT_FOUND, "Version is not in the catalog");
        return NULL;
    }
    out = json_pack("{s:s,s:b,s:O,s:O}", "id", id, "stale", stale,
                    "addon", addon, "version", ver);
    if (out) {
        am_error e;
        json_t *installed;
        int revoked = 0;
        char phash[65];
        json_t *perms = json_object_get(ver, "permissions");
        json_t *empty_perms = NULL;
        if (!perms) {
            empty_perms = json_array();
            perms = empty_perms;
        }
        am_error_clear(&e);
        if (am_json_sha256_hex(perms, phash, &e) == 0)
            json_object_set_new(out, "permissions_hash", json_string(phash));
        if (empty_perms)
            json_decref(empty_perms);
        json_object_set_new(out, "manifest_hash",
                            json_string(am_json_str(ver, "sha256") ?
                                        am_json_str(ver, "sha256") : ""));
        am_error_clear(&e);
        installed = am_installed_load(ctx, id, &e);
        json_object_set_new(out, "installed", json_boolean(installed != NULL));
        if (installed) {
            json_object_set_new(out, "installed_version",
                                json_string(am_json_str(installed, "version")));
            json_decref(installed);
        }
        json_object_set_new(out, "compatible",
                            json_boolean(am_version_compatible(ctx, ver, NULL, 0)));
        am_error_clear(&e);
        if (am_revocation_check(ctx, id, am_json_str(ver, "version"),
                                NULL, 0, &e) != 0 &&
            !strcmp(e.code, E_REVOKED))
            revoked = 1;
        json_object_set_new(out, "revoked", json_boolean(revoked));
    }
    json_decref(doc);
    return out;
}

json_t *am_catalog_summary(am_ctx *ctx, am_error *err)
{
    const char *channel = ctx->settings.channel;
    int stale = 0;
    json_t *doc = load_cached(ctx, ctx->line, channel, &stale, err);
    json_t *out;

    if (!doc) {
        if (err && err->set)
            return NULL;
        return json_pack("{s:o,s:[]}", "catalog",
                         json_pack("{s:i,s:b}", "serial", 0, "stale", 1),
                         "addons");
    }
    out = json_pack("{s:o,s:o}",
                    "catalog", json_pack("{s:I,s:s,s:b}",
                                         "serial", (json_int_t)json_integer_value(
                                             json_object_get(doc, "serial")),
                                         "generated", am_json_str(doc, "generated"),
                                         "stale", stale),
                    "addons", am_catalog_addon_summary(ctx, doc, err));
    json_decref(doc);
    return out;
}
