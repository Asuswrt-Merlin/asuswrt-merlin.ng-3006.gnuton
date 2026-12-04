#include "addon_manager.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <openssl/evp.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

#define ARTIFACT_DOMAIN "ASUSWRT-MERLIN-ADDONS/ARTIFACT/V1\n"

static json_t *load_catalog_strict(am_ctx *ctx, am_error *err)
{
    char *path = am_catalog_path(ctx, ctx->line, ctx->settings.channel);
    json_t *doc = NULL;
    if (!path) {
        am_error_set(err, E_INVALID, "Invalid catalog namespace");
        return NULL;
    }
    if (am_index_verify_file(ctx, ctx->line, ctx->settings.channel, path, &doc, err) != 0) {
        free(path);
        if (err && !err->set)
            am_error_set(err, E_NOT_FOUND, "No cached catalog index");
        return NULL;
    }
    free(path);
    return doc;
}

static char *artifact_path(am_ctx *ctx, const char *sha)
{
    char path[AM_MAX_PATH];
    if (!am_valid_hex64(sha))
        return NULL;
    snprintf(path, sizeof(path), "%s/cache/artifacts/%s", ctx->storage_root, sha);
    return strdup(path);
}

static int artifact_verify(am_ctx *ctx, json_t *ver, const char *path, am_error *err)
{
    const char *want_sha = am_json_str(ver, "sha256");
    const char *sig = am_json_str(ver, "signature");
    const char *key_id = am_json_str(ver, "key_id");
    unsigned char raw[32];
    char actual[65];
    unsigned long long size = 0;

    if (am_sha256_file(path, raw, &size, err) != 0)
        return -1;
    am_sha256_hex(raw, actual);
    if (!want_sha || strcmp(actual, want_sha)) {
        am_error_set(err, E_HASH, "Artifact SHA-256 mismatch");
        return -1;
    }
    if ((unsigned long long)am_json_int_default(ver, "size", -1) != size) {
        am_error_set(err, E_HASH, "Artifact size mismatch");
        return -1;
    }
    if (sig && *sig) {
        unsigned char pub[32];
        unsigned char *sigraw = NULL;
        size_t siglen = 0;
        unsigned char *msg;
        size_t msglen = strlen(ARTIFACT_DOMAIN) + 32;
        if (!key_id || !am_key_lookup_public_role(ctx, key_id, "artifact", pub)) {
            am_error_set(err, E_KEY, "Artifact signing key is not trusted");
            return -1;
        }
        if (am_base64_decode(sig, &sigraw, &siglen) != 0 || siglen != 64) {
            free(sigraw);
            am_error_set(err, E_SIGNATURE, "Artifact signature encoding is invalid");
            return -1;
        }
        msg = malloc(msglen);
        if (!msg) {
            free(sigraw);
            am_error_set(err, E_IO, "Out of memory");
            return -1;
        }
        memcpy(msg, ARTIFACT_DOMAIN, strlen(ARTIFACT_DOMAIN));
        memcpy(msg + strlen(ARTIFACT_DOMAIN), raw, 32);
        if (am_ed25519_verify_raw(pub, msg, msglen, sigraw, siglen) != 0) {
            free(msg);
            free(sigraw);
            am_error_set(err, E_SIGNATURE, "Artifact signature verification failed");
            return -1;
        }
        free(msg);
        free(sigraw);
    }
    return 0;
}

static int find_artifact(am_ctx *ctx, json_t *ver, char *path, size_t pathlen,
                         am_error *err)
{
    const char *sha = am_json_str(ver, "sha256");
    char *p = artifact_path(ctx, sha);
    if (!p) {
        am_error_set(err, E_INVALID, "Artifact hash is invalid");
        return -1;
    }
    if (!am_path_exists(p)) {
        char alt[AM_MAX_PATH];
        snprintf(alt, sizeof(alt), "%s/incoming/artifacts/%s", ctx->state_root, sha);
        if (am_path_exists(alt)) {
            snprintf(p, AM_MAX_PATH, "%s", alt);
        } else {
            const char *url = am_json_str(ver, "url");
            size_t max = (size_t)am_json_int_default(ver, "size", AM_MAX_ARTIFACT);
            am_error derr;
            if (max == 0 || max > AM_MAX_ARTIFACT)
                max = AM_MAX_ARTIFACT;
            am_error_clear(&derr);
            if (!url || am_http_get_to_file(ctx, url, p, max, &derr) != 0) {
                free(p);
                am_error_set(err, derr.set ? derr.code : E_IO,
                             "%s", derr.set ? derr.message :
                             "Artifact is not cached and no download URL is available");
                return -1;
            }
        }
    }
    snprintf(path, pathlen, "%s", p);
    free(p);
    return artifact_verify(ctx, ver, path, err);
}

static int needs_step_up(json_t *ver)
{
    json_t *perms = json_object_get(ver, "permissions");
    json_t *fw = json_object_get(ver, "firewall");
    json_t *rules = json_object_get(fw, "rules");
    size_t i;
    for (i = 0; json_is_array(perms) && i < json_array_size(perms); i++) {
        const char *c = am_json_str(json_array_get(perms, i), "consent");
        if (c && (!strcmp(c, "step_up") || !strcmp(c, "opt_in")))
            return 1;
    }
    for (i = 0; json_is_array(rules) && i < json_array_size(rules); i++) {
        const char *op = am_json_str(json_array_get(rules, i), "op");
        if (op && (!strcmp(op, "open_wan_port") || !strcmp(op, "forward_port")))
            return 1;
    }
    return 0;
}

static int consent_ok(am_ctx *ctx, json_t *request, json_t *ver, am_error *err)
{
    json_t *consent = json_object_get(request, "consent");
    const char *token = am_json_str(request, "reauth_token");
    if (json_is_object(consent) && json_is_true(json_object_get(consent, "accepted"))) {
        const char *ph = am_json_str(consent, "permissions_hash");
        const char *mh = am_json_str(consent, "manifest_hash");
        const char *typed = am_json_str(consent, "typed");
        char expected[65];
        json_t *perms;
        json_t *empty_perms = NULL;
        if (!ph || !*ph || !mh || !*mh) {
            am_error_set(err, E_PERMISSION,
                         "Consent must include permissions_hash and manifest_hash");
            return 0;
        }
        perms = json_object_get(ver, "permissions");
        if (!perms) {
            empty_perms = json_array();
            perms = empty_perms;
        }
        if (am_json_sha256_hex(perms, expected, err) != 0) {
            if (empty_perms)
                json_decref(empty_perms);
            return 0;
        }
        if (empty_perms)
            json_decref(empty_perms);
        if (strcmp(ph, expected)) {
            am_error_set(err, E_PERMISSION,
                         "Permissions changed since review; reload consent");
            return 0;
        }
        {
            const char *sha = am_json_str(ver, "sha256");
            if (!sha || strcmp(mh, sha)) {
                am_error_set(err, E_PERMISSION,
                             "Artifact changed since review; reload consent");
                return 0;
            }
        }
        if (needs_step_up(ver)) {
            if (!typed || strcmp(typed, "ALLOW")) {
                am_error_set(err, E_PERMISSION,
                             "High-risk install requires typed ALLOW consent");
                return 0;
            }
            if (!token || am_reauth_verify(ctx, token, "addons", err) != 0)
                return 0;
        }
        return 1;
    }
    am_error_set(err, E_PERMISSION, "Install consent is required");
    return 0;
}

static int switch_current(am_ctx *ctx, const char *id, const char *version,
                          am_error *err)
{
    char dir[AM_MAX_PATH], tmp[AM_MAX_PATH], link[AM_MAX_PATH], target[AM_MAX_PATH];
    snprintf(dir, sizeof(dir), "%s/current", ctx->storage_root);
    snprintf(link, sizeof(link), "%s/%s", dir, id);
    snprintf(tmp, sizeof(tmp), "%s/.tmp.%s.%ld", dir, id, (long)getpid());
    snprintf(target, sizeof(target), "../releases/%s/%s", id, version);
    unlink(tmp);
    if (symlink(target, tmp) != 0) {
        am_error_set(err, E_IO, "Cannot create current symlink");
        return -1;
    }
    if (rename(tmp, link) != 0) {
        unlink(tmp);
        am_error_set(err, E_IO, "Cannot switch current symlink");
        return -1;
    }
    am_fsync_dir(dir);
    return 0;
}

static int uid_for_id(const char *id);

static int extract_staging(am_ctx *ctx, const char *artifact, const char *staging,
                           am_extract_result *ext, am_error *err);

static json_t *installed_from_version(am_ctx *ctx, json_t *addon, json_t *ver,
                                      json_t *old)
{
    const char *id = am_json_str(addon, "id");
    const char *version = am_json_str(ver, "version");
    const char *trust = am_json_str(json_object_get(addon, "trust"), "level");
    json_t *doc = json_pack("{s:i,s:s,s:s,s:s,s:s,s:s,s:i,s:b,s:s}",
                            "schema", 1,
                            "id", id,
                            "version", version,
                            "name", am_json_str(addon, "name"),
                            "trust", trust ? trust : "unverified",
                            "state", "installing",
                            "uid", uid_for_id(id),
                            "autostart",
                            am_json_bool_default(ver, "service", 0),
                            "installed_at", "");
    char now[32];
    json_t *copy;
    if (!doc)
        return NULL;
    am_now_iso(now, sizeof(now));
    json_object_set_new(doc, "installed_at", json_string(now));
    json_object_set_new(doc, "updated", json_string(now));
    copy = json_object_get(ver, "service");
    if (copy) {
        json_object_set(doc, "service", copy);
        json_object_set_new(doc, "autostart",
                            json_boolean(am_json_bool_default(copy, "autostart", 0)));
    }
    copy = json_object_get(ver, "dependencies");
    if (copy)
        json_object_set(doc, "dependencies", copy);
    copy = json_object_get(ver, "permissions");
    if (copy)
        json_object_set(doc, "permissions", copy);
    copy = json_object_get(ver, "hooks");
    if (copy)
        json_object_set(doc, "hooks", copy);
    copy = json_object_get(ver, "firewall");
    if (copy)
        json_object_set(doc, "firewall", copy);
    copy = json_object_get(ver, "dns");
    if (copy)
        json_object_set(doc, "dns", copy);
    json_object_set_new(doc, "artifact_sha256",
                        json_string(am_json_str(ver, "sha256")));
    json_object_set_new(doc, "size",
                        json_integer(am_json_int_default(ver, "size", 0)));
    json_object_set_new(doc, "config", json_object());
    if (old) {
        const char *pv = am_json_str(old, "version");
        const char *os = am_json_str(old, "state");
        if (pv)
            json_object_set_new(doc, "previous_version", json_string(pv));
        if (os)
            json_object_set_new(doc, "previous_state", json_string(os));
    }
    return doc;
}

static char *installed_snapshot_path(am_ctx *ctx, const char *id,
                                    const char *version)
{
    char path[AM_MAX_PATH];
    if (!am_valid_addon_id(id) || !am_valid_version(version))
        return NULL;
    snprintf(path, sizeof(path), "%s/manifests/%s-%s.installed.json",
             ctx->state_root, id, version);
    return strdup(path);
}

static int installed_snapshot_save(am_ctx *ctx, const char *id,
                                   const char *version, json_t *doc,
                                   am_error *err)
{
    char *path = installed_snapshot_path(ctx, id, version);
    char dir[AM_MAX_PATH];
    int rc;
    if (!path) {
        am_error_set(err, E_INVALID, "Invalid installed snapshot identity");
        return -1;
    }
    snprintf(dir, sizeof(dir), "%s/manifests", ctx->state_root);
    if (am_mkdir_p(dir, 0700) != 0) {
        free(path);
        am_error_set(err, E_IO, "Cannot create the installed snapshot directory");
        return -1;
    }
    rc = am_state_checked_write(path, doc, 0600, err);
    free(path);
    return rc;
}

static json_t *installed_snapshot_load(am_ctx *ctx, const char *id,
                                       const char *version, am_error *err)
{
    char *path = installed_snapshot_path(ctx, id, version);
    json_t *doc;
    if (!path) {
        am_error_set(err, E_INVALID, "Invalid installed snapshot identity");
        return NULL;
    }
    doc = am_state_checked_read(path, err);
    free(path);
    return doc;
}

static int run_named_hook(am_ctx *ctx, const char *root, json_t *hooks,
                          const char *name, uid_t uid, am_error *err)
{
    json_t *hook;
    if (!json_is_object(hooks))
        return 0;
    hook = json_object_get(hooks, name);
    if (!hook)
        return 0;
    return am_hook_run(ctx, root, hook, uid, err);
}

static int uid_for_id(const char *id)
{
    unsigned char raw[32];
    uint32_t v;
    am_sha256_buf(id, strlen(id), raw);
    memcpy(&v, raw, sizeof(v));
    return 10000 + (int)(v % 50000);
}

static int rollback_install(am_ctx *ctx, json_t *job, const char *id,
                            json_t *old, const char *new_release,
                            const char *jobid, am_error *cause)
{
    am_error err;
    const char *old_version = old ? am_json_str(old, "version") : NULL;
    const char *old_state = old ? am_json_str(old, "state") : NULL;
    int was_running = old_state && !strcmp(old_state, "running");
    am_error_clear(&err);
    am_service_stop(ctx, id, &err);
    am_firewall_remove(ctx, id, &err);
    am_error_clear(&err);
    am_dns_remove(ctx, id, &err);
    if (old && old_version) {
        am_error_clear(&err);
        switch_current(ctx, id, old_version, &err);
        json_object_set_new(old, "state",
                            json_string(was_running ? "running" :
                                        (old_state ? old_state : "installed")));
        am_installed_save(ctx, id, old, &err);
        if (was_running)
            am_service_start(ctx, id, 0, &err);
    } else {
        char link[AM_MAX_PATH];
        snprintf(link, sizeof(link), "%s/current/%s", ctx->storage_root, id);
        unlink(link);
        am_installed_remove(ctx, id, &err);
    }
    if (new_release)
        am_rm_rf(new_release);
    {
        char *mp = NULL;
        (void)mp;
    }
    am_job_update(ctx, jobid, "rolled_back", "rolled_back", 1.0, 0,
                  cause && cause->set ? cause->code : E_INVALID,
                  cause && cause->set ? cause->message : "Install failed", NULL);
    (void)job;
    return 0;
}

static int job_is_cancelled(am_ctx *ctx, const char *jobid)
{
    am_error err;
    json_t *job;
    const char *state;
    int cancelled = 0;
    am_error_clear(&err);
    job = am_job_load(ctx, jobid, &err);
    if (!job)
        return 0;
    state = am_json_str(job, "state");
    cancelled = state && !strcmp(state, "cancelled");
    json_decref(job);
    return cancelled;
}

static int lifecycle_install_common(am_ctx *ctx, json_t *job, int is_update,
                                    am_error *err)
{
    const char *jobid = am_json_str(job, "id");
    json_t *request = json_object_get(job, "request");
    const char *id = am_json_str(request, "id");
    const char *version = am_json_str(request, "version");
    json_t *catalog = NULL, *addon = NULL, *ver = NULL;
    json_t *old = NULL, *installed = NULL, *manifest = NULL, *hooks = NULL;
    char artifact[AM_MAX_PATH];
    char staging[AM_MAX_PATH], release[AM_MAX_PATH], current[AM_MAX_PATH];
    char why[256];
    char manifest_sha[65];
    am_extract_result ext;
    const char *artifact_type;
    json_t *old_for_rollback = NULL;
    int rc = -1;
    int started = 0;

    artifact[0] = '\0';
    staging[0] = '\0';
    release[0] = '\0';
    current[0] = '\0';

    if (!am_valid_addon_id(id) || (version && !am_valid_version(version))) {
        am_error_set(err, E_INVALID, "Invalid add-on id or version");
        return -1;
    }
    am_job_update(ctx, jobid, "running", "resolving", 0.08, 0, NULL, NULL, NULL);
    catalog = load_catalog_strict(ctx, err);
    if (!catalog)
        return -1;
    addon = am_catalog_find_addon(catalog, id);
    if (!addon) {
        am_error_set(err, E_NOT_FOUND, "Add-on is not in the catalog");
        goto done;
    }
    if (!version) {
        json_t *versions = json_object_get(addon, "versions");
        size_t i;
        for (i = 0; json_is_array(versions) && i < json_array_size(versions); i++) {
            json_t *v = json_array_get(versions, i);
            if (!ver || strcmp(am_json_str(v, "version"), am_json_str(ver, "version")) > 0)
                ver = v;
        }
    } else {
        ver = am_catalog_find_version(addon, version);
    }
    if (!ver) {
        am_error_set(err, E_NOT_FOUND, "Requested version is not in the catalog");
        goto done;
    }
    {
        char revwhy[256];
        if (am_revocation_check_for(ctx, id, am_json_str(ver, "version"),
                                    is_update ? AM_REVOCATION_UPDATE :
                                                AM_REVOCATION_INSTALL,
                                    revwhy, sizeof(revwhy), err) != 0)
            goto done;
    }
    if (!am_version_compatible(ctx, ver, why, sizeof(why))) {
        am_error_set(err, E_INCOMPATIBLE, "%s", why);
        goto done;
    }
    if (!consent_ok(ctx, request, ver, err))
        goto done;
    if (!am_storage_ready(ctx, why, sizeof(why))) {
        am_error_set(err, E_STORAGE_OFFLINE, "%s", why);
        goto done;
    }
    old = am_installed_load(ctx, id, err);
    if (old) {
        old_for_rollback = json_deep_copy(old);
        if (old_for_rollback &&
            installed_snapshot_save(ctx, id, am_json_str(old, "version"),
                                    old, err) != 0)
            goto done;
    } else {
        am_error_clear(err);
        if (is_update) {
            am_error_set(err, E_NOT_FOUND, "Add-on is not installed");
            goto done;
        }
    }
    if (is_update && old && version && !strcmp(version, am_json_str(old, "version"))) {
        am_error_set(err, E_CONFLICT, "Version is already installed");
        goto done;
    }
    am_job_update(ctx, jobid, "running", "downloading", 0.2, 0, NULL, NULL, NULL);
    if (find_artifact(ctx, ver, artifact, sizeof(artifact), err) != 0)
        goto done;
    am_job_update(ctx, jobid, "running", "verifying", 0.35, 0, NULL, NULL, NULL);
    artifact_type = am_json_str(ver, "artifact_type");
    if (artifact_type && !strcmp(artifact_type, "ipk")) {
        if (am_opkg_install_local(ctx, artifact, err) != 0)
            goto done;
        installed = installed_from_version(ctx, addon, ver, old);
        if (!installed) {
            am_error_set(err, E_IO, "Out of memory");
            goto done;
        }
        json_object_set_new(installed, "state", json_string("installed"));
        json_object_set_new(installed, "rollback", json_boolean(0));
        if (am_installed_save(ctx, id, installed, err) != 0)
            goto done;
        am_job_update(ctx, jobid, "committed", "committed", 1.0, 0, NULL, NULL, NULL);
        am_audit(ctx, is_update ? "addon.update" : "addon.install",
                 json_pack("{s:s,s:s,s:b}", "id", id, "version",
                           am_json_str(ver, "version"), "rollback", 0));
        rc = 0;
        goto done;
    }
    if (artifact_type && strcmp(artifact_type, "bundle")) {
        am_error_set(err, E_UNSUPPORTED, "Unsupported artifact type");
        goto done;
    }
    snprintf(staging, sizeof(staging), "%s/releases/%s/.staging-%s",
             ctx->storage_root, id, jobid);
    snprintf(release, sizeof(release), "%s/releases/%s/%s",
             ctx->storage_root, id, am_json_str(ver, "version"));
    snprintf(current, sizeof(current), "%s/current/%s", ctx->storage_root, id);
    {
        char parent[AM_MAX_PATH];
        snprintf(parent, sizeof(parent), "%s/releases/%s", ctx->storage_root, id);
        am_mkdir_p(parent, 0755);
    }
    am_rm_rf(staging);
    am_job_update(ctx, jobid, "running", "preflight", 0.45, 0, NULL, NULL, NULL);
    if (extract_staging(ctx, artifact, staging, &ext, err) != 0)
        goto done;
    if (old && old_for_rollback && !strcmp(am_json_str(old, "version"),
                                           am_json_str(ver, "version"))) {
        am_error_set(err, E_CONFLICT, "Version is already installed");
        goto done;
    }
    if (am_path_exists(release)) {
        am_error_set(err, E_CONFLICT, "Release directory already exists");
        goto done;
    }
    if (job_is_cancelled(ctx, jobid)) {
        am_error_set(err, E_INTERRUPTED, "Job cancelled before apply");
        goto done;
    }
    manifest = am_manifest_build(staging, id, am_json_str(ver, "version"), err);
    if (!manifest)
        goto done;
    if (am_manifest_hash(manifest, manifest_sha, err) != 0)
        goto done;
    if (rename(staging, release) != 0) {
        am_error_set(err, E_IO, "Cannot commit release directory");
        goto done;
    }
    am_job_update(ctx, jobid, "running", "applying", 0.65, 1, NULL, NULL, NULL);
    installed = installed_from_version(ctx, addon, ver, old);
    if (!installed) {
        am_error_set(err, E_IO, "Out of memory");
        goto done;
    }
    json_object_set_new(installed, "manifest_sha256", json_string(manifest_sha));
    if (am_manifest_write(ctx, id, manifest, err) != 0)
        goto done;
    {
        char *apath = NULL;
        char path[AM_MAX_PATH];
        snprintf(path, sizeof(path), "%s/manifests", ctx->state_root);
        am_mkdir_p(path, 0700);
        snprintf(path, sizeof(path), "%s/manifests/%s-%s.json", ctx->state_root,
                 id, am_json_str(ver, "version"));
        apath = strdup(path);
        if (apath && am_state_checked_write(apath, manifest, 0600, err) != 0) {
            free(apath);
            goto done;
        }
        free(apath);
    }
    if (old) {
        const char *pv = am_json_str(old, "version");
        const char *ps = am_json_str(old, "state");
        if (pv)
            json_object_set_new(installed, "previous_version", json_string(pv));
        if (ps)
            json_object_set_new(installed, "previous_state", json_string(ps));
    }
    if (job_is_cancelled(ctx, jobid)) {
        am_error_set(err, E_INTERRUPTED, "Job cancelled before commit");
        goto done;
    }
    if (switch_current(ctx, id, am_json_str(ver, "version"), err) != 0)
        goto done;
    json_object_set_new(installed, "state", json_string("running"));
    if (am_installed_save(ctx, id, installed, err) != 0)
        goto done;
    hooks = json_object_get(installed, "hooks");
    am_job_update(ctx, jobid, "running", "configuring", 0.75, 0, NULL, NULL, NULL);
    {
        uid_t uid = (uid_t)am_json_int_default(installed, "uid", uid_for_id(id));
        if (run_named_hook(ctx, release, hooks, "post_install", uid, err) != 0)
            goto done;
        if (run_named_hook(ctx, release, hooks, "pre_start", uid, err) != 0)
            goto done;
    }
    am_job_update(ctx, jobid, "running", "starting", 0.85, 0, NULL, NULL, NULL);
    if (json_object_get(installed, "service")) {
        if (am_service_start(ctx, id, 0, err) != 0)
            goto done;
        started = 1;
    }
    {
        json_t *fw = json_object_get(installed, "firewall");
        json_t *dns = json_object_get(installed, "dns");
        const char *token = am_json_str(request, "reauth_token");
        int step_up = token && *token;
        if (fw && am_firewall_apply(ctx, id, fw, step_up, err) != 0)
            goto done;
        if (dns && am_dns_apply(ctx, id, dns, err) != 0) {
            am_firewall_remove(ctx, id, NULL);
            goto done;
        }
    }
    json_object_set_new(installed, "state", json_string(started ? "running" : "installed"));
    if (am_installed_save(ctx, id, installed, err) != 0)
        goto done;
    if (installed_snapshot_save(ctx, id, am_json_str(ver, "version"),
                                installed, err) != 0)
        goto done;
    am_job_update(ctx, jobid, "committed", "committed", 1.0, 0, NULL, NULL, NULL);
    am_audit(ctx, is_update ? "addon.update" : "addon.install",
             json_pack("{s:s,s:s,s:b}", "id", id,
                       "version", am_json_str(ver, "version"), "rollback", 1));
    rc = 0;

done:
    if (rc != 0) {
        if (installed || old_for_rollback || am_path_exists(release))
            rollback_install(ctx, job, id, old_for_rollback, release, jobid, err);
        else
            am_job_update(ctx, jobid, "failed", "failed", 1.0, 0,
                          err->set ? err->code : E_INVALID,
                          err->set ? err->message : "Install failed", NULL);
        am_rm_rf(staging);
    }
    if (installed)
        json_decref(installed);
    if (old)
        json_decref(old);
    if (old_for_rollback)
        json_decref(old_for_rollback);
    if (manifest)
        json_decref(manifest);
    if (catalog)
        json_decref(catalog);
    (void)current;
    return rc;
}

static int extract_staging(am_ctx *ctx, const char *artifact, const char *staging,
                           am_extract_result *ext, am_error *err)
{
    char parent[AM_MAX_PATH];
    char *slash;
    snprintf(parent, sizeof(parent), "%s", staging);
    slash = strrchr(parent, '/');
    if (slash)
        *slash = '\0';
    if (am_mkdir_p(parent, 0755) != 0) {
        am_error_set(err, E_IO, "Cannot create release parent");
        return -1;
    }
    if (am_tar_extract_gz(ctx, artifact, staging, ext, err) != 0)
        return -1;
    if (!am_path_exists(staging)) {
        am_error_set(err, E_IO, "Archive did not produce a release");
        return -1;
    }
    return 0;
}

int am_lifecycle_install(am_ctx *ctx, json_t *job, am_error *err)
{
    return lifecycle_install_common(ctx, job, 0, err);
}

int am_lifecycle_update(am_ctx *ctx, json_t *job, am_error *err)
{
    return lifecycle_install_common(ctx, job, 1, err);
}

int am_lifecycle_remove(am_ctx *ctx, json_t *job, am_error *err)
{
    const char *jobid = am_json_str(job, "id");
    json_t *request = json_object_get(job, "request");
    const char *id = am_json_str(request, "id");
    json_t *installed;
    const char *version;
    char release[AM_MAX_PATH];
    char link[AM_MAX_PATH];
    json_t *hooks;
    int purge = am_json_bool_default(request, "purge", 0);
    json_t *consent = json_object_get(request, "consent");
    const char *typed = am_json_str(consent, "typed");

    if (!am_valid_addon_id(id)) {
        am_error_set(err, E_INVALID, "Invalid add-on id");
        return -1;
    }
    if (typed && !strcmp(typed, "DELETE"))
        purge = 1;
    if (purge) {
        if (!json_is_object(consent) ||
            !json_is_true(json_object_get(consent, "accepted")) ||
            !typed || strcmp(typed, "DELETE") ||
            am_reauth_verify(ctx, am_json_str(request, "reauth_token"),
                             "addons", err) != 0) {
            am_error_set(err, E_PERMISSION,
                         "Purge requires typed DELETE consent and re-auth");
            return -1;
        }
    }
    installed = am_installed_load(ctx, id, err);
    if (!installed) {
        am_error_set(err, E_NOT_FOUND, "Add-on is not installed");
        return -1;
    }
    version = am_json_str(installed, "version");
    snprintf(release, sizeof(release), "%s/releases/%s/%s", ctx->storage_root,
             id, version ? version : "");
    hooks = json_object_get(installed, "hooks");
    am_job_update(ctx, jobid, "running", "stopping", 0.3, 0, NULL, NULL, NULL);
    {
        uid_t uid = (uid_t)am_json_int_default(installed, "uid", uid_for_id(id));
        am_error_clear(err);
        run_named_hook(ctx, release, hooks, "pre_remove", uid, err);
        am_error_clear(err);
    }
    am_service_stop(ctx, id, err);
    if (err && err->set)
        goto cleanup_failed;
    am_firewall_remove(ctx, id, err);
    if (err && err->set)
        goto cleanup_failed;
    am_dns_remove(ctx, id, err);
    if (err && err->set)
        goto cleanup_failed;
    am_error_clear(err);
    snprintf(link, sizeof(link), "%s/current/%s", ctx->storage_root, id);
    unlink(link);
    {
        uid_t uid = (uid_t)am_json_int_default(installed, "uid", uid_for_id(id));
        run_named_hook(ctx, release, hooks, "post_remove", uid, err);
        am_error_clear(err);
    }
    if (version) {
        am_rm_rf(release);
        {
            char path[AM_MAX_PATH];
            snprintf(path, sizeof(path), "%s/manifests/%s-%s.json",
                     ctx->state_root, id, version);
            unlink(path);
        }
    }
    if (purge) {
        char data[AM_MAX_PATH];
        snprintf(data, sizeof(data), "%s/data/%s", ctx->storage_root, id);
        am_rm_rf(data);
    }
    if (am_installed_remove(ctx, id, err) != 0) {
        json_decref(installed);
        return -1;
    }
    json_decref(installed);
    am_job_update(ctx, jobid, "committed", "committed", 1.0, 0, NULL, NULL, NULL);
    am_audit(ctx, "addon.remove", json_pack("{s:s,s:b,s:b}", "id", id,
                                            "keep_data", !purge, "purged", purge));
    return 0;

cleanup_failed:
    if (!err || !err->set)
        am_error_set(err, E_IO, "Service/firewall/DNS cleanup failed");
    json_object_set_new(installed, "state", json_string("cleanup_failed"));
    am_installed_save(ctx, id, installed, NULL);
    am_job_update(ctx, jobid, "failed", "cleanup_failed", 1.0, 0,
                  err->code, err->message, NULL);
    json_decref(installed);
    return -1;
}

int am_lifecycle_rollback(am_ctx *ctx, json_t *job, am_error *err)
{
    const char *jobid = am_json_str(job, "id");
    json_t *request = json_object_get(job, "request");
    const char *id = am_json_str(request, "id");
    json_t *installed;
    json_t *target = NULL;
    const char *previous;
    const char *target_state;
    char saved_state[32];
    const char *token;
    int was_running;
    int step_up;
    char release[AM_MAX_PATH];
    char *manifest_path = NULL;
    json_t *manifest = NULL;

    if (!am_valid_addon_id(id)) {
        am_error_set(err, E_INVALID, "Invalid add-on id");
        return -1;
    }
    installed = am_installed_load(ctx, id, err);
    if (!installed) {
        am_error_set(err, E_NOT_FOUND, "Add-on is not installed");
        return -1;
    }
    previous = am_json_str(request, "version");
    if (!previous)
        previous = am_json_str(installed, "previous_version");
    if (!previous || !am_valid_version(previous)) {
        json_decref(installed);
        am_error_set(err, E_NOT_FOUND, "No rollback target is recorded");
        return -1;
    }
    if (am_revocation_check_for(ctx, id, previous, AM_REVOCATION_INSTALL,
                                NULL, 0, err) != 0) {
        json_decref(installed);
        return -1;
    }
    snprintf(release, sizeof(release), "%s/releases/%s/%s", ctx->storage_root,
             id, previous);
    {
        char path[AM_MAX_PATH];
        snprintf(path, sizeof(path), "%s/manifests/%s-%s.json", ctx->state_root,
                 id, previous);
        manifest_path = strdup(path);
    }
    manifest = am_state_checked_read(manifest_path, err);
    free(manifest_path);
    if (!manifest) {
        json_decref(installed);
        am_error_set(err, E_NOT_FOUND, "Rollback manifest is unavailable");
        return -1;
    }
    target = installed_snapshot_load(ctx, id, previous, err);
    if (!target) {
        json_decref(manifest);
        json_decref(installed);
        if (err && !err->set)
            am_error_set(err, E_NOT_FOUND,
                         "Rollback metadata is unavailable for this version");
        return -1;
    }
    am_job_update(ctx, jobid, "running", "verifying", 0.3, 0, NULL, NULL, NULL);
    if (am_manifest_verify(release, manifest, err) != 0) {
        json_decref(target);
        json_decref(manifest);
        json_decref(installed);
        am_error_set(err, E_HASH, "Rollback target failed verification");
        return -1;
    }
    target_state = am_json_str(target, "state");
    snprintf(saved_state, sizeof(saved_state), "%s",
             target_state ? target_state : "installed");
    was_running = !strcmp(saved_state, "running");
    token = am_json_str(request, "reauth_token");
    step_up = token && *token;
    am_job_update(ctx, jobid, "running", "applying", 0.6, 0, NULL, NULL, NULL);
    am_error_clear(err);
    if (am_service_stop(ctx, id, err) != 0)
        goto rollback_fail;
    am_error_clear(err);
    if (am_firewall_remove(ctx, id, err) != 0)
        goto rollback_fail;
    am_error_clear(err);
    if (am_dns_remove(ctx, id, err) != 0)
        goto rollback_fail;
    if (switch_current(ctx, id, previous, err) != 0) {
        json_decref(target);
        json_decref(manifest);
        json_decref(installed);
        return -1;
    }
    json_object_set_new(target, "version", json_string(previous));
    json_object_set_new(target, "state", json_string("installed"));
    if (am_manifest_write(ctx, id, manifest, err) != 0 ||
        am_installed_save(ctx, id, target, err) != 0) {
        json_decref(target);
        json_decref(manifest);
        json_decref(installed);
        return -1;
    }
    {
        json_t *fw = json_object_get(target, "firewall");
        json_t *dns = json_object_get(target, "dns");
        if (fw && am_firewall_apply(ctx, id, fw, step_up, err) != 0) {
            json_decref(target);
            json_decref(manifest);
            json_decref(installed);
            return -1;
        }
        if (dns && am_dns_apply(ctx, id, dns, err) != 0) {
            am_firewall_remove(ctx, id, NULL);
            json_decref(target);
            json_decref(manifest);
            json_decref(installed);
            return -1;
        }
    }
    if (was_running) {
        if (am_service_start(ctx, id, 0, err) != 0) {
            json_object_set_new(target, "state", json_string("stopped"));
            am_installed_save(ctx, id, target, NULL);
            json_decref(target);
            json_decref(manifest);
            json_decref(installed);
            return -1;
        }
        json_object_set_new(target, "state", json_string("running"));
    } else {
        json_object_set_new(target, "state", json_string(saved_state));
    }
    if (am_installed_save(ctx, id, target, err) != 0) {
        json_decref(target);
        json_decref(manifest);
        json_decref(installed);
        return -1;
    }
    am_job_update(ctx, jobid, "committed", "committed", 1.0, 0, NULL, NULL, NULL);
    am_audit(ctx, "addon.rollback", json_pack("{s:s,s:s}", "id", id,
                                              "version", previous));
    json_decref(target);
    json_decref(manifest);
    json_decref(installed);
    return 0;

rollback_fail:
    if (err && !err->set)
        am_error_set(err, E_SERVICE_FAILED, "Rollback cleanup failed");
    json_decref(target);
    json_decref(manifest);
    json_decref(installed);
    return -1;
}

static json_t *job_to_contract(json_t *job, am_ctx *ctx)
{
    const char *id = am_json_str(job, "id");
    const char *op = am_json_str(job, "operation");
    json_t *out = json_pack("{s:s,s:s,s:s,s:s,s:s,s:f,s:b}",
                            "id", id ? id : "",
                            "operation", op ? op : "",
                            "state", am_json_str(job, "state") ?
                                am_json_str(job, "state") : "unknown",
                            "step", am_json_str(job, "step") ?
                                am_json_str(job, "step") : "",
                            "created", am_json_str(job, "created") ?
                                am_json_str(job, "created") : "",
                            "progress", 0.0,
                            "cancel_safe", 0);
    json_t *copy;
    if (!out)
        return NULL;
    json_object_set_new(out, "progress",
                        json_real(json_number_value(json_object_get(job, "progress"))));
    json_object_set_new(out, "cancel_safe",
                        json_boolean(am_json_bool_default(job, "cancel_safe", 0)));
    copy = json_object_get(job, "addon_id");
    if (copy) json_object_set(out, "addon_id", copy);
    copy = json_object_get(job, "addon_name");
    if (!copy) copy = json_object_get(job, "addon_id");
    if (copy) json_object_set(out, "addon_name", copy);
    copy = json_object_get(job, "version");
    if (copy) json_object_set(out, "version", copy);
    copy = json_object_get(job, "created");
    if (copy) json_object_set(out, "started", copy);
    copy = json_object_get(job, "updated");
    if (copy) json_object_set(out, "updated", copy);
    copy = json_object_get(job, "requester");
    if (copy) json_object_set(out, "requester", copy);
    copy = json_object_get(job, "error");
    if (copy) json_object_set(out, "error", copy);
    (void)ctx;
    return out;
}

json_t *am_api_job(am_ctx *ctx, const char *id, am_error *err)
{
    json_t *job;
    json_t *out;
    json_t *tail = json_array();
    char *logpath;
    char *buf = NULL;
    size_t len = 0;
    char *line, *save = NULL;
    size_t total = 0;

    if (!id) {
        json_t *jobs = am_job_list(ctx, 1);
        if (!json_is_array(jobs) || json_array_size(jobs) == 0) {
            if (jobs) json_decref(jobs);
            am_error_set(err, E_NOT_FOUND, "No jobs");
            return NULL;
        }
        job = json_incref(json_array_get(jobs, 0));
        json_decref(jobs);
    } else {
        job = am_job_load(ctx, id, err);
    }
    if (!job)
        return NULL;
    out = json_object();
    json_object_set_new(out, "job", job_to_contract(job, ctx));
    asprintf(&logpath, "%s/jobs/%s.log", ctx->state_root,
             am_json_str(job, "id"));
    if (logpath && am_read_file(logpath, &buf, &len, 1024 * 1024) == 0) {
        line = strtok_r(buf, "\n", &save);
        while (line) {
            total++;
            line = strtok_r(NULL, "\n", &save);
        }
        line = strtok_r(buf, "\n", &save);
        while (line) {
            if (total <= 50)
                json_array_append_new(tail, json_string(line));
            total--;
            line = strtok_r(NULL, "\n", &save);
        }
    }
    free(buf);
    free(logpath);
    json_object_set_new(out, "log", tail);
    json_object_set_new(out, "queue", am_job_list(ctx, 10));
    json_object_set_new(out, "history", am_job_list(ctx, 50));
    json_decref(job);
    return out;
}

static void storage_stats(am_ctx *ctx, json_t *storage)
{
    struct statvfs vfs;
    json_object_set_new(storage, "free_bytes", json_integer(0));
    json_object_set_new(storage, "total_bytes", json_integer(0));
    if (statvfs(ctx->storage_root, &vfs) == 0) {
        json_object_set_new(storage, "free_bytes",
                            json_integer((json_int_t)vfs.f_bavail * vfs.f_frsize));
        json_object_set_new(storage, "total_bytes",
                            json_integer((json_int_t)vfs.f_blocks * vfs.f_frsize));
    }
}

json_t *am_api_status(am_ctx *ctx, am_error *err)
{
    json_t *state = am_state_load(ctx, err);
    json_t *catalog;
    json_t *installed;
    json_t *jobs;
    json_t *job = NULL;
    json_t *out;
    char now[32];
    int needs_review = 0, revoked = 0;
    int updates = 0, security = 0;
    char why[256];
    int ready;

    if (!state && err && err->set)
        return NULL;
    am_now_iso(now, sizeof(now));
    ready = am_storage_ready(ctx, why, sizeof(why));
    installed = am_installed_list(ctx);
    {
        size_t i;
        for (i = 0; json_is_array(installed) && i < json_array_size(installed); i++) {
            const char *s = am_json_str(json_array_get(installed, i), "state");
            if (s && !strcmp(s, "needs_review"))
                needs_review++;
            if (s && !strcmp(s, "revoked"))
                revoked++;
        }
    }
    {
        json_t *u = am_api_updates(ctx, NULL);
        json_t *arr = u ? json_object_get(u, "updates") : NULL;
        size_t i;
        updates = (int)json_array_size(arr);
        for (i = 0; json_is_array(arr) && i < json_array_size(arr); i++)
            if (am_json_bool_default(json_array_get(arr, i), "security", 0))
                security++;
        if (u)
            json_decref(u);
    }
    jobs = am_job_list(ctx, 16);
    {
        size_t i;
        for (i = 0; json_is_array(jobs) && i < json_array_size(jobs); i++) {
            json_t *j = json_array_get(jobs, i);
            if (am_job_active(j)) {
                job = j;
                break;
            }
        }
        if (!job && json_is_array(jobs) && json_array_size(jobs))
            job = json_array_get(jobs, 0);
    }
    catalog = am_catalog_summary(ctx, NULL);
    {
        json_t *cat_out = json_object();
        json_t *src = catalog ? json_object_get(catalog, "catalog") : NULL;
        int stale = src ? am_json_bool_default(src, "stale", 1) : 1;
        if (src) {
            json_object_set(cat_out, "serial", json_object_get(src, "serial"));
            json_object_set(cat_out, "generated", json_object_get(src, "generated"));
        }
        json_object_set_new(cat_out, "state",
                            json_string(stale ? "stale" : "fresh"));
        json_object_set_new(cat_out, "last_checked",
                            json_string(state && am_json_str(state, "last_catalog_check") ?
                                        am_json_str(state, "last_catalog_check") : ""));
        out = json_pack("{s:o,s:o,s:o,s:o,s:o,s:o,s:o,s:o,s:s}",
                        "manager", json_pack("{s:s,s:s,s:I}",
                                             "state", "ok", "version", AM_VERSION,
                                             "uptime",
                                             (json_int_t)(time(NULL) - ctx->started)),
                        "storage", json_pack("{s:s,s:s}",
                                             "state", ready ? "ready" : "offline",
                                             "root", ctx->storage_root),
                        "entware", json_pack("{s:s}", "state",
                                             (state && am_json_str(json_object_get(state, "entware"), "state")) ?
                                             am_json_str(json_object_get(state, "entware"), "state") :
                                             "unknown"),
                        "catalog", cat_out,
                        "updates", json_pack("{s:i,s:i}", "count", updates,
                                             "security", security),
                        "addons", json_pack("{s:i,s:i,s:i}", "installed",
                                            (int)json_array_size(installed),
                                            "needs_review", needs_review,
                                            "revoked", revoked),
                        "job", job ? job_to_contract(job, ctx) : json_null(),
                        "settings", am_settings_doc(ctx),
                        "time", now);
    }
    if (out) {
        json_t *storage = json_object_get(out, "storage");
        storage_stats(ctx, storage);
        if (!ready)
            json_object_set_new(storage, "reason", json_string(why));
    }
    if (catalog)
        json_decref(catalog);
    json_decref(installed);
    json_decref(jobs);
    if (state) json_decref(state);
    return out;
}

static json_t *package_inventory(am_ctx *ctx, int include_missing,
                                 am_error *err);

json_t *am_api_installed(am_ctx *ctx, am_error *err)
{
    json_t *list = am_installed_list(ctx);
    json_t *addons = json_array();
    json_t *packages;
    size_t i;

    for (i = 0; json_is_array(list) && i < json_array_size(list); i++) {
        json_t *doc = json_array_get(list, i);
        json_array_append_new(addons, json_pack("{s:s,s:s,s:s,s:s,s:b,s:I,s:s,s:b,s:b}",
            "id", am_json_str(doc, "id"),
            "name", am_json_str(doc, "name") ? am_json_str(doc, "name") : "",
            "version", am_json_str(doc, "version") ? am_json_str(doc, "version") : "",
            "state", am_json_str(doc, "state") ? am_json_str(doc, "state") : "unknown",
            "autostart", am_json_bool_default(doc, "autostart", 0),
            "size", (json_int_t)am_json_int_default(doc, "size", 0),
            "trust", am_json_str(doc, "trust") ? am_json_str(doc, "trust") : "unverified",
            "external", 0,
            "managed", 1));
    }
    json_decref(list);
    packages = package_inventory(ctx, 0, err);
    return json_pack("{s:o,s:o}", "addons", addons,
                     "packages", packages ? packages : json_array());
}

static int permission_in_list(json_t *list, json_t *perm)
{
    char want[65], got[65];
    size_t i;
    am_error err;
    am_error_clear(&err);
    if (am_json_sha256_hex(perm, want, &err) != 0)
        return 0;
    for (i = 0; json_is_array(list) && i < json_array_size(list); i++) {
        am_error_clear(&err);
        if (am_json_sha256_hex(json_array_get(list, i), got, &err) == 0 &&
            !strcmp(want, got))
            return 1;
    }
    return 0;
}

static void permission_delta(json_t *old, json_t *newer, json_t *out)
{
    json_t *added = json_array();
    json_t *removed = json_array();
    size_t i;
    int changed = 0;
    for (i = 0; json_is_array(newer) && i < json_array_size(newer); i++) {
        json_t *p = json_array_get(newer, i);
        if (!permission_in_list(old, p)) {
            json_array_append(added, p);
            changed = 1;
        }
    }
    for (i = 0; json_is_array(old) && i < json_array_size(old); i++) {
        json_t *p = json_array_get(old, i);
        if (!permission_in_list(newer, p)) {
            json_array_append(removed, p);
            changed = 1;
        }
    }
    json_object_set_new(out, "permission_deltas",
                        json_pack("{s:o,s:o}", "added", added,
                                  "removed", removed));
    json_object_set_new(out, "permissions_changed", json_boolean(changed));
}

static void dependency_delta(json_t *old, json_t *newer, json_t *out)
{
    json_t *added = json_array();
    json_t *removed = json_array();
    json_t *changed = json_array();
    size_t i, j;
    for (i = 0; json_is_array(newer) && i < json_array_size(newer); i++) {
        json_t *n = json_array_get(newer, i);
        const char *name = am_json_str(n, "name");
        json_t *o = NULL;
        for (j = 0; json_is_array(old) && j < json_array_size(old); j++) {
            if (name && !strcmp(name, am_json_str(json_array_get(old, j), "name"))) {
                o = json_array_get(old, j);
                break;
            }
        }
        if (!o)
            json_array_append(added, n);
        else if (strcmp(am_json_str(o, "version") ? am_json_str(o, "version") : "",
                        am_json_str(n, "version") ? am_json_str(n, "version") : ""))
            json_array_append(changed, n);
    }
    for (i = 0; json_is_array(old) && i < json_array_size(old); i++) {
        json_t *o = json_array_get(old, i);
        const char *name = am_json_str(o, "name");
        int found = 0;
        for (j = 0; json_is_array(newer) && j < json_array_size(newer); j++)
            if (name && !strcmp(name, am_json_str(json_array_get(newer, j), "name")))
                found = 1;
        if (!found)
            json_array_append(removed, o);
    }
    json_object_set_new(out, "dependency_changes",
                        json_pack("{s:o,s:o,s:o}", "added", added,
                                  "removed", removed, "changed", changed));
}

json_t *am_api_updates(am_ctx *ctx, am_error *err)
{
    json_t *installed = am_installed_list(ctx);
    json_t *catalog = load_catalog_strict(ctx, err);
    json_t *updates = json_array();
    char now[32];
    size_t i;

    if (!catalog) {
        if (err && err->set) {
            json_decref(installed);
            return NULL;
        }
        catalog = json_object();
    }
    am_now_iso(now, sizeof(now));
    for (i = 0; json_is_array(installed) && i < json_array_size(installed); i++) {
        json_t *doc = json_array_get(installed, i);
        const char *id = am_json_str(doc, "id");
        const char *current = am_json_str(doc, "version");
        json_t *addon = am_catalog_find_addon(catalog, id);
        json_t *versions;
        json_t *best = NULL;
        size_t j;
        if (!addon)
            continue;
        versions = json_object_get(addon, "versions");
        for (j = 0; json_is_array(versions) && j < json_array_size(versions); j++) {
            json_t *v = json_array_get(versions, j);
            const char *vv = am_json_str(v, "version");
            if (!current || !vv || strcmp(vv, current) <= 0)
                continue;
            if (!am_version_compatible(ctx, v, NULL, 0))
                continue;
            {
                am_error rev;
                am_error_clear(&rev);
                if (am_revocation_check_for(ctx, id, vv,
                                            AM_REVOCATION_UPDATE, NULL, 0,
                                            &rev) != 0 &&
                    !strcmp(rev.code, E_REVOKED))
                    continue;
            }
            if (!best || strcmp(vv, am_json_str(best, "version")) > 0)
                best = v;
        }
        if (best) {
            json_t *item = json_pack("{s:s,s:s,s:s,s:s,s:b,s:b,s:b,s:I,s:I}",
                "id", id,
                "name", am_json_str(addon, "name"),
                "current", current ? current : "",
                "available", am_json_str(best, "version"),
                "security", am_json_bool_default(best, "security", 0),
                "breaking", am_json_bool_default(best, "breaking", 0),
                "manual", am_json_bool_default(best, "manual_update", 0),
                "size", (json_int_t)am_json_int_default(best, "size", 0),
                "disk_delta",
                (json_int_t)(am_json_int_default(best, "size", 0) -
                             am_json_int_default(doc, "size", 0)));
            json_t *oldver = current ? am_catalog_find_version(addon, current) : NULL;
            json_t *oldperms = oldver ? json_object_get(oldver, "permissions") :
                                        json_object_get(doc, "permissions");
            json_t *olddeps = oldver ? json_object_get(oldver, "dependencies") :
                                       json_object_get(doc, "dependencies");
            if (item) {
                char phash[65];
                int64_t psize = am_json_int_default(best, "size", 0);
                int64_t csize = am_json_int_default(doc, "size", 0);
                json_t *perms = json_object_get(best, "permissions");
                json_t *empty_perms = NULL;
                am_error perr;
                if (!perms) {
                    empty_perms = json_array();
                    perms = empty_perms;
                }
                am_error_clear(&perr);
                if (am_json_sha256_hex(perms, phash, &perr) == 0)
                    json_object_set_new(item, "permissions_hash",
                                        json_string(phash));
                if (empty_perms)
                    json_decref(empty_perms);
                json_object_set_new(item, "manifest_hash",
                                    json_string(am_json_str(best, "sha256") ?
                                                am_json_str(best, "sha256") : ""));
                permission_delta(oldperms, json_object_get(best, "permissions"), item);
                dependency_delta(olddeps, json_object_get(best, "dependencies"), item);
                json_object_set_new(item, "disk_delta",
                                    json_integer(psize - csize));
                json_array_append_new(updates, item);
            }
        }
    }
    json_decref(installed);
    json_decref(catalog);
    return json_pack("{s:s,s:o}", "checked", now, "updates", updates);
}

static int request_mount_ok(am_ctx *ctx, json_t *request, char *why, size_t whylen)
{
    const char *mount = am_json_str(request, "mount");
    char rmount[PATH_MAX], rstorage[PATH_MAX];
    struct stat sm, ss;
    size_t mlen;

    if (!mount || !*mount)
        return 1;
    if (!realpath(mount, rmount)) {
        if (why)
            snprintf(why, whylen, "announced mount is unavailable");
        return 0;
    }
    if (!realpath(ctx->storage_root, rstorage)) {
        if (why)
            snprintf(why, whylen, "storage root is unavailable");
        return 0;
    }
    mlen = strlen(rmount);
    if (strncmp(rstorage, rmount, mlen) != 0 ||
        (rstorage[mlen] != '\0' && rstorage[mlen] != '/')) {
        if (why)
            snprintf(why, whylen, "storage root is not on the announced mount");
        return 0;
    }
    if (stat(rmount, &sm) != 0 || stat(rstorage, &ss) != 0 ||
        sm.st_dev != ss.st_dev) {
        if (why)
            snprintf(why, whylen, "storage root is on a different device");
        return 0;
    }
    return 1;
}

static int storage_identity_ok(am_ctx *ctx, char *why, size_t whylen)
{
    json_t *state;
    json_t *identity;
    struct stat st;
    const char *root;
    long long dev, ino;
    am_error err;

    if (stat(ctx->storage_root, &st) != 0) {
        snprintf(why, whylen, "storage root is unavailable");
        return 0;
    }
    am_error_clear(&err);
    state = am_state_load(ctx, &err);
    if (!state) {
        snprintf(why, whylen, "manager state is unavailable");
        return 0;
    }
    identity = json_object_get(state, "storage_identity");
    if (!json_is_object(identity) || json_object_size(identity) == 0) {
        json_decref(state);
        return 1; /* first anchor */
    }
    root = am_json_str(identity, "root");
    dev = am_json_int_default(identity, "dev", 0);
    ino = am_json_int_default(identity, "ino", 0);
    if ((root && strcmp(root, ctx->storage_root)) ||
        (dev && dev != (long long)st.st_dev) ||
        (ino && ino != (long long)st.st_ino)) {
        snprintf(why, whylen,
                 "storage identity changed; re-adopt or use Add-ons change storage");
        json_decref(state);
        return 0;
    }
    json_decref(state);
    return 1;
}

static json_t *gate_result(am_ctx *ctx, json_t *request)
{
    char why[256];
    const char *mount = am_json_str(request, "mount");
    struct stat mst;
    int ready;
    /*
     * First boot: the manager root may not exist yet.  Create it only after
     * the announced mount is a real directory; request_mount_ok below still
     * verifies that the root resolves under that mount.
     */
    if (!am_path_exists(ctx->storage_root) && mount && *mount &&
        stat(mount, &mst) == 0 && S_ISDIR(mst.st_mode))
        am_mkdir_p(ctx->storage_root, 0755);
    ready = am_storage_mount_ready(ctx, why, sizeof(why));
    if (ready && !request_mount_ok(ctx, request, why, sizeof(why)))
        ready = 0;
    json_t *out = json_pack("{s:b,s:s,s:s}", "allow", ready ? 1 : 0,
                            "reason", why, "root", ctx->storage_root);
    if (ready && access(ctx->state_root, R_OK | W_OK | X_OK) != 0) {
        json_object_set_new(out, "allow", json_boolean(0));
        json_object_set_new(out, "reason", json_string("state root is not writable"));
    }
    return out;
}

/* rc calls this after the ASUS app framework may have chmod/chowned /opt. */
static void reassert_release_tree(const char *path)
{
    DIR *d;
    struct dirent *de;
    struct stat st;

    if (lstat(path, &st) != 0)
        return;
    if (S_ISLNK(st.st_mode))
        return;
    if (S_ISDIR(st.st_mode)) {
        chown(path, 0, 0);
        chmod(path, 0755);
        d = opendir(path);
        if (!d)
            return;
        while ((de = readdir(d)) != NULL) {
            char child[AM_MAX_PATH];
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
                continue;
            if (snprintf(child, sizeof(child), "%s/%s", path, de->d_name) <
                (int)sizeof(child))
                reassert_release_tree(child);
        }
        closedir(d);
    } else if (S_ISREG(st.st_mode)) {
        chown(path, 0, 0);
        chmod(path, (st.st_mode & 0111) ? 0755 : 0644);
    }
}

static void reassert_storage_ownership(am_ctx *ctx)
{
    char path[AM_MAX_PATH];
    if (ctx->host_test || geteuid() != 0)
        return;
    snprintf(path, sizeof(path), "%s/releases", ctx->storage_root);
    reassert_release_tree(path);
    snprintf(path, sizeof(path), "%s/current", ctx->storage_root);
    reassert_release_tree(path);
}

static json_t *storage_ready_operation(am_ctx *ctx, json_t *request, am_error *err)
{
    char why[256];
    json_t *installed;
    json_t *started = json_array();
    json_t *failed = json_array();
    size_t i;

    if (!am_storage_ready(ctx, why, sizeof(why)) ||
        !request_mount_ok(ctx, request, why, sizeof(why)) ||
        !storage_identity_ok(ctx, why, sizeof(why))) {
        am_error_set(err, E_STORAGE_OFFLINE, "%s", why);
        json_decref(started);
        json_decref(failed);
        return NULL;
    }
    if (am_state_ensure(ctx) != 0) {
        am_error_set(err, E_STORAGE, "Cannot initialize manager storage");
        json_decref(started);
        json_decref(failed);
        return NULL;
    }
    {
        struct stat st;
        json_t *state = am_state_load(ctx, err);
        if (!state)
            return NULL;
        if (stat(ctx->storage_root, &st) == 0) {
            json_t *identity = json_object_get(state, "storage_identity");
            if (!json_is_object(identity) || json_object_size(identity) == 0) {
                json_object_set_new(state, "storage_identity",
                                    json_pack("{s:I,s:I,s:s}", "dev",
                                              (json_int_t)st.st_dev, "ino",
                                              (json_int_t)st.st_ino, "root",
                                              ctx->storage_root));
            }
            {
                const char *device = am_json_str(request, "device");
                json_t *identity2 = json_object_get(state, "storage_identity");
                if (device && *device && json_is_object(identity2) &&
                    !json_object_get(identity2, "device"))
                    json_object_set_new(identity2, "device", json_string(device));
            }
            am_state_save(ctx, state, err);
        }
        json_decref(state);
    }
    reassert_storage_ownership(ctx);
    installed = am_installed_list(ctx);
    for (i = 0; json_is_array(installed) && i < json_array_size(installed); i++) {
        json_t *doc = json_array_get(installed, i);
        const char *id = am_json_str(doc, "id");
        int autostart = am_json_bool_default(doc, "autostart", 0);
        json_t *service = json_object_get(doc, "service");
        am_error one;
        if (!id || !autostart || !service)
            continue;
        am_error_clear(&one);
        if (am_service_start(ctx, id, 1, &one) == 0)
            json_array_append_new(started, json_string(id));
        else
            json_array_append_new(failed,
                                  json_pack("{s:s,s:s,s:s}", "id", id,
                                            "code", one.set ? one.code : E_SERVICE_FAILED,
                                            "message", one.set ? one.message : ""));
    }
    json_decref(installed);
    am_audit(ctx, "storage.ready", json_pack("{s:s}", "root", ctx->storage_root));
    return json_pack("{s:b,s:o,s:o}", "ready", 1, "started", started,
                     "failed", failed);
}

static json_t *storage_stop_operation(am_ctx *ctx, am_error *err)
{
    json_t *installed = am_installed_list(ctx);
    size_t i;
    int stopped = 0;
    (void)err;
    for (i = 0; json_is_array(installed) && i < json_array_size(installed); i++) {
        const char *id = am_json_str(json_array_get(installed, i), "id");
        if (id) {
            am_service_stop(ctx, id, NULL);
            stopped++;
        }
    }
    json_decref(installed);
    am_audit(ctx, "storage.stop", json_pack("{s:i}", "services", stopped));
    return json_pack("{s:i,s:b}", "stopped", stopped, "ready", 1);
}

static json_t *firewall_reapply_operation(am_ctx *ctx, am_error *err)
{
    json_t *installed = am_installed_list(ctx);
    size_t i;
    int applied = 0;
    for (i = 0; json_is_array(installed) && i < json_array_size(installed); i++) {
        json_t *doc = json_array_get(installed, i);
        const char *id = am_json_str(doc, "id");
        json_t *fw = json_object_get(doc, "firewall");
        if (!id || !fw)
            continue;
        /* The signed consent was recorded at install time; the local WAN
         * switch is still enforced by am_firewall_apply. */
        if (am_firewall_apply(ctx, id, fw, 1, err) != 0) {
            json_decref(installed);
            return NULL;
        }
        applied++;
    }
    json_decref(installed);
    am_audit(ctx, "firewall.reapply", json_pack("{s:i}", "addons", applied));
    return json_pack("{s:i,s:b}", "applied", applied, "ok", 1);
}

static json_t *diagnostics_export(am_ctx *ctx, am_error *err)
{
    char path[AM_MAX_PATH], ts[32];
    json_t *doc = json_object();
    char *dump;
    char stamp[32];
    struct tm tm;
    time_t now = time(NULL);

    gmtime_r(&now, &tm);
    strftime(stamp, sizeof(stamp), "%Y%m%dT%H%M%SZ", &tm);
    snprintf(path, sizeof(path), "%s/diagnostics/addons-%s.json",
             ctx->state_root, stamp);
    json_object_set_new(doc, "schema", json_integer(1));
    am_now_iso(ts, sizeof(ts));
    json_object_set_new(doc, "generated", json_string(ts));
    json_object_set_new(doc, "status", am_api_status(ctx, NULL));
    json_object_set_new(doc, "catalog", am_catalog_summary(ctx, NULL));
    json_object_set_new(doc, "installed", am_api_installed(ctx, NULL));
    json_object_set_new(doc, "jobs", am_job_list(ctx, 50));
    dump = json_dumps(doc, JSON_INDENT(2) | JSON_SORT_KEYS);
    json_decref(doc);
    if (!dump) {
        am_error_set(err, E_IO, "Cannot serialize diagnostics");
        return NULL;
    }
    if (am_write_file_atomic(path, dump, strlen(dump), 0600) != 0) {
        free(dump);
        am_error_set(err, E_IO, "Cannot write diagnostics");
        return NULL;
    }
    free(dump);
    am_audit(ctx, "diagnostics.export", json_pack("{s:s}", "path", path));
    return json_pack("{s:s,s:s}", "path", path, "format", "json");
}

static json_t *entware_status(am_ctx *ctx, am_error *err)
{
    json_t *packages = am_opkg_status_packages(ctx, err);
    json_t *storage = json_array();
    json_t *dm = json_array();
    const char *dm_paths[] = {
        "/opt/lib/ipkg", "/opt/lib/ipkg/status",
        "/opt/downloadmaster.control", "/opt/etc/init.d/S50downloadmaster",
        NULL
    };
    const char *version = "";
    size_t i;
    FILE *fp;
    char line[1024];

    for (i = 0; json_is_array(packages) && i < json_array_size(packages); i++) {
        json_t *p = json_array_get(packages, i);
        if (!strcmp(am_json_str(p, "name"), "opkg"))
            version = am_json_str(p, "version");
    }
    for (i = 0; dm_paths[i]; i++)
        if (am_path_exists(dm_paths[i]))
            json_array_append_new(dm, json_string(dm_paths[i]));
    fp = fopen("/proc/mounts", "r");
    if (fp) {
        while (fgets(line, sizeof(line), fp) && json_array_size(storage) < 8) {
            char dev[256], mnt[512], fs[64];
            struct statvfs vfs;
            int eligible = 0;
            if (sscanf(line, "%255s %511s %63s", dev, mnt, fs) != 3)
                continue;
            if (strncmp(mnt, "/tmp/mnt/", 9) != 0 &&
                strncmp(mnt, "/mnt/", 5) != 0)
                continue;
            if (!strcmp(fs, "ext2") || !strcmp(fs, "ext3") ||
                !strcmp(fs, "ext4"))
                eligible = 1;
            json_array_append_new(storage, json_pack(
                "{s:s,s:s,s:s,s:b,s:I}", "path", mnt, "device", dev,
                "filesystem", fs, "eligible", eligible,
                "free_bytes",
                statvfs(mnt, &vfs) == 0 ?
                    (json_int_t)vfs.f_bavail * vfs.f_frsize : 0));
        }
        fclose(fp);
    }
    {
        json_t *pkgjson = packages ? packages : json_array();
        char bootpath[AM_MAX_PATH], metapath[AM_MAX_PATH];
        int bootstrap_staged;
        snprintf(bootpath, sizeof(bootpath), "%s/incoming/entware-bootstrap.tar.gz",
                 ctx->state_root);
        snprintf(metapath, sizeof(metapath), "%s/incoming/entware-bootstrap.json",
                 ctx->state_root);
        bootstrap_staged = am_path_exists(bootpath) && am_path_exists(metapath);
        json_t *out = json_pack("{s:b,s:s,s:i,s:o,s:o,s:o}",
                                "installed", am_path_exists(ctx->settings.opkg_status),
                                "version", version,
                                "package_count", (int)json_array_size(pkgjson),
                                "storage_candidates", storage,
                                "download_master", json_pack("{s:b,s:o}",
                                    "conflict", json_array_size(dm) > 0,
                                    "indicators", dm),
                                "bootstrap", json_pack("{s:b,s:s,s:b}",
                                    "staged", bootstrap_staged,
                                    "path", bootpath,
                                    "metadata", am_path_exists(metapath)));
        if (packages)
            json_decref(packages);
        return out;
    }
}

static json_t *entware_adopt(am_ctx *ctx, am_error *err)
{
    static const char *const dm_paths[] = {
        "/opt/lib/ipkg", "/opt/lib/ipkg/status",
        "/opt/downloadmaster.control", "/opt/etc/init.d/S50downloadmaster",
        NULL
    };
    struct stat st;
    json_t *state;
    char now[32];
    size_t i;

    for (i = 0; dm_paths[i]; i++) {
        if (am_path_exists(dm_paths[i])) {
            am_error_set(err, E_CONFLICT,
                         "ASUS Download Master indicators are present; adoption refused");
            return NULL;
        }
    }
    if (stat("/opt", &st) != 0 || !S_ISDIR(st.st_mode)) {
        am_error_set(err, E_STORAGE_OFFLINE, "/opt is not a mounted directory");
        return NULL;
    }
    if (am_opkg_check_trust(ctx, err) != 0)
        return NULL;
    state = am_state_load(ctx, err);
    if (!state)
        return NULL;
    am_now_iso(now, sizeof(now));
    json_object_set_new(state, "entware",
                        json_pack("{s:s,s:b,s:s,s:s}", "state", "adopted",
                                  "adopted", 1, "adopted_at", now,
                                  "opkg_status", ctx->settings.opkg_status));
    am_state_save(ctx, state, err);
    json_decref(state);
    am_audit(ctx, "entware.adopt", json_pack("{s:s}", "status", "adopted"));
    return json_pack("{s:s,s:b,s:s}", "state", "adopted", "adopted", 1,
                     "opkg_status", ctx->settings.opkg_status);
}

static json_t *entware_repair(am_ctx *ctx, am_error *err)
{
    json_t *state;
    char path[AM_MAX_PATH];
    DIR *d;
    struct dirent *de;
    int removed = 0;

    if (am_opkg_check_trust(ctx, err) != 0)
        return NULL;
    if (am_state_ensure(ctx) != 0) {
        am_error_set(err, E_STORAGE, "Cannot recreate manager state directories");
        return NULL;
    }
    snprintf(path, sizeof(path), "%s/releases", ctx->storage_root);
    d = opendir(path);
    if (d) {
        while ((de = readdir(d)) != NULL) {
            char child[AM_MAX_PATH];
            if (strncmp(de->d_name, ".staging-", 9))
                continue;
            snprintf(child, sizeof(child), "%s/%s", path, de->d_name);
            if (am_rm_rf(child) == 0)
                removed++;
        }
        closedir(d);
    }
    state = am_state_load(ctx, err);
    if (!state)
        return NULL;
    json_object_set_new(state, "entware",
                        json_pack("{s:s,s:b,s:i}", "state", "ready",
                                  "repaired", 1, "staging_removed", removed));
    am_state_save(ctx, state, err);
    json_decref(state);
    am_audit(ctx, "entware.repair", json_pack("{s:i}", "staging_removed", removed));
    return json_pack("{s:s,s:b,s:i}", "state", "ready", "repaired", 1,
                     "staging_removed", removed);
}

static json_t *entware_remove(am_ctx *ctx, json_t *request, am_error *err)
{
    json_t *consent = json_object_get(request, "consent");
    const char *typed = am_json_str(consent, "typed");
    json_t *installed;
    json_t *state;
    struct dirent *de;
    DIR *d;
    int releases = 0;

    if (!json_is_object(consent) ||
        !json_is_true(json_object_get(consent, "accepted")) ||
        !typed ||
        (strcmp(typed, "REMOVE") && strcmp(typed, "REMOVE ENTWARE"))) {
        am_error_set(err, E_PERMISSION,
                     "entware.remove requires typed REMOVE ENTWARE confirmation");
        return NULL;
    }
    installed = am_installed_list(ctx);
    if (installed && json_array_size(installed) > 0) {
        json_decref(installed);
        am_error_set(err, E_CONFLICT,
                     "Installed managed add-ons must be removed first");
        return NULL;
    }
    json_decref(installed);
    {
        char path[AM_MAX_PATH];
        snprintf(path, sizeof(path), "%s/releases", ctx->storage_root);
        d = opendir(path);
        if (d) {
            while ((de = readdir(d)) != NULL) {
                char child[AM_MAX_PATH];
                DIR *sub;
                struct dirent *sde;
                int nonempty = 0;
                if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
                    continue;
                snprintf(child, sizeof(child), "%s/%s", path, de->d_name);
                sub = opendir(child);
                if (sub) {
                    while ((sde = readdir(sub)) != NULL) {
                        if (strcmp(sde->d_name, ".") && strcmp(sde->d_name, "..")) {
                            nonempty = 1;
                            break;
                        }
                    }
                    closedir(sub);
                    if (!nonempty) {
                        rmdir(child);
                        continue;
                    }
                }
                releases++;
            }
            closedir(d);
        }
    }
    if (releases > 0) {
        am_error_set(err, E_CONFLICT,
                     "Manager release directories still contain data; remove add-ons first");
        return NULL;
    }
    /*
     * Never delete /opt packages or user data. Removal only clears the
     * manager's adoption marker; Entware/opkg files are left in place.
     */
    state = am_state_load(ctx, err);
    if (!state)
        return NULL;
    json_object_set_new(state, "entware",
                        json_pack("{s:s,s:b}", "state", "not_managed",
                                  "packages_preserved", 1));
    am_state_save(ctx, state, err);
    json_decref(state);
    am_audit(ctx, "entware.remove", json_pack("{s:b}", "packages_preserved", 1));
    return json_pack("{s:s,s:b}", "state", "not_managed",
                     "packages_preserved", 1);
}

static json_t *entware_bootstrap(am_ctx *ctx, json_t *request, am_error *err)
{
    char path[AM_MAX_PATH];
    char meta_sha[65] = "", meta_sig[128] = "", meta_key[65] = "";
    const char *sha = am_json_str(request, "sha256");
    const char *sig = am_json_str(request, "signature");
    const char *key_id = am_json_str(request, "key_id");
    unsigned char pub[32];
    unsigned char raw[32];
    unsigned char *sigraw = NULL;
    size_t siglen = 0;
    char actual[65];
    unsigned char *msg;
    size_t msglen = strlen(ARTIFACT_DOMAIN) + 32;
    struct stat st;

    snprintf(path, sizeof(path), "%s/incoming/entware-bootstrap.tar.gz",
             ctx->state_root);
    if (!am_path_exists(path)) {
        const char *url = getenv("ADDON_MANAGER_BOOTSTRAP_URL");
        am_error derr;
        if (!url || !*url) {
            am_error_set(err, E_NOT_FOUND,
                         "No signed Entware bootstrap staged at %s", path);
            return NULL;
        }
        am_error_clear(&derr);
        if (am_http_get_to_file(ctx, url, path, 64 * 1024 * 1024, &derr) != 0) {
            am_error_set(err, derr.set ? derr.code : E_IO, "%s",
                         derr.set ? derr.message : "Bootstrap download failed");
            return NULL;
        }
    }
    if ((!sha || !sig || !key_id)) {
        char metapath[AM_MAX_PATH];
        char *meta = NULL;
        size_t metalen = 0;
        json_t *m = NULL;
        snprintf(metapath, sizeof(metapath), "%s/incoming/entware-bootstrap.json",
                 ctx->state_root);
        if (am_read_file(metapath, &meta, &metalen, 65536) == 0) {
            m = json_loadb(meta, metalen, JSON_REJECT_DUPLICATES, NULL);
            free(meta);
        }
        if (m) {
            snprintf(meta_sha, sizeof(meta_sha), "%s",
                     am_json_str(m, "sha256") ? am_json_str(m, "sha256") : "");
            snprintf(meta_sig, sizeof(meta_sig), "%s",
                     am_json_str(m, "signature") ? am_json_str(m, "signature") : "");
            snprintf(meta_key, sizeof(meta_key), "%s",
                     am_json_str(m, "key_id") ? am_json_str(m, "key_id") : "");
            json_decref(m);
            if (meta_sha[0] && meta_sig[0] && meta_key[0]) {
                sha = meta_sha;
                sig = meta_sig;
                key_id = meta_key;
            }
        }
    }
    if (lstat("/opt/lib/opkg/status", &st) == 0) {
        am_error_set(err, E_CONFLICT, "Entware is already installed; use entware.adopt");
        return NULL;
    }
    if (!am_valid_hex64(sha) || !sig || !key_id) {
        am_error_set(err, E_INVALID,
                     "Bootstrap requires sha256, signature, and key_id");
        return NULL;
    }
    if (am_sha256_file(path, raw, NULL, err) != 0)
        return NULL;
    am_sha256_hex(raw, actual);
    if (strcmp(actual, sha)) {
        am_error_set(err, E_HASH, "Bootstrap SHA-256 mismatch");
        return NULL;
    }
    if (!am_key_lookup_public_role(ctx, key_id, "artifact", pub)) {
        am_error_set(err, E_KEY, "Bootstrap signing key is not trusted");
        return NULL;
    }
    if (am_base64_decode(sig, &sigraw, &siglen) != 0 || siglen != 64) {
        free(sigraw);
        am_error_set(err, E_SIGNATURE, "Bootstrap signature encoding is invalid");
        return NULL;
    }
    msg = malloc(msglen);
    if (!msg) {
        free(sigraw);
        am_error_set(err, E_IO, "Out of memory");
        return NULL;
    }
    memcpy(msg, ARTIFACT_DOMAIN, strlen(ARTIFACT_DOMAIN));
    memcpy(msg + strlen(ARTIFACT_DOMAIN), raw, 32);
    if (am_ed25519_verify_raw(pub, msg, msglen, sigraw, siglen) != 0) {
        free(msg);
        free(sigraw);
        am_error_set(err, E_SIGNATURE, "Bootstrap signature verification failed");
        return NULL;
    }
    free(msg);
    free(sigraw);
    /*
     * Hardware-only activation: the signed payload is verified, but replacing
     * /opt and running Entware package scripts is deliberately gated behind the
     * phase-0/bootstrap hardware procedure. Do not claim success.
     */
    am_error_set(err, E_UNSUPPORTED,
                 "Bootstrap payload verified; activating /opt requires the signed bootstrap hardware gate");
    return NULL;
}

static json_t *entware_operation(am_ctx *ctx, const char *op, json_t *request,
                                 am_error *err)
{
    if (!strcmp(op, "entware.adopt"))
        return entware_adopt(ctx, err);
    if (!strcmp(op, "entware.repair"))
        return entware_repair(ctx, err);
    if (!strcmp(op, "entware.remove"))
        return entware_remove(ctx, request, err);
    if (!strcmp(op, "entware.bootstrap"))
        return entware_bootstrap(ctx, request, err);
    am_error_set(err, E_INVALID, "Unknown Entware operation");
    return NULL;
}

static int reauth_required(am_ctx *ctx, json_t *request, const char *scope,
                           am_error *err)
{
    const char *token = am_json_str(request, "reauth_token");
    if (!token || am_reauth_verify(ctx, token, scope, err) != 0) {
        if (err && !err->set)
            am_error_set(err, E_AUTH, "Re-auth is required for this operation");
        return -1;
    }
    return 0;
}

static int typed_consent(json_t *request, const char *typed)
{
    json_t *consent = json_object_get(request, "consent");
    const char *got = am_json_str(consent, "typed");
    return json_is_object(consent) &&
           json_is_true(json_object_get(consent, "accepted")) &&
           got && !strcmp(got, typed);
}

static char *raw_record_path(am_ctx *ctx, const char *name)
{
    char path[AM_MAX_PATH];
    if (!am_safe_component(name, 64))
        return NULL;
    snprintf(path, sizeof(path), "%s/raw/%s.json", ctx->state_root, name);
    return strdup(path);
}

static json_t *load_named_records(am_ctx *ctx, const char *subdir)
{
    char dirpath[AM_MAX_PATH];
    DIR *d;
    struct dirent *de;
    json_t *arr = json_array();

    if (!arr)
        return NULL;
    snprintf(dirpath, sizeof(dirpath), "%s/%s", ctx->state_root, subdir);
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

static json_t *record_by_name(json_t *records, const char *name)
{
    size_t i;
    for (i = 0; json_is_array(records) && i < json_array_size(records); i++) {
        json_t *doc = json_array_get(records, i);
        const char *n = am_json_str(doc, "name");
        if (n && !strcmp(n, name))
            return doc;
    }
    return NULL;
}

static int inventory_has(json_t *arr, const char *name)
{
    size_t i;
    for (i = 0; i < json_array_size(arr); i++)
        if (!strcmp(am_json_str(json_array_get(arr, i), "name"), name))
            return 1;
    return 0;
}

static json_t *inventory_item(am_ctx *ctx, json_t *pkg, json_t *raw,
                              json_t *external, int include_missing)
{
    const char *name = am_json_str(pkg, "name");
    const char *version = am_json_str(pkg, "version");
    const char *state = am_json_str(pkg, "state");
    json_t *item;
    const char *sha = "";
    long long installed_size = am_json_int_default(pkg, "installed_size", 0);
    long long size = installed_size;
    int managed = 0, ext = 1, blocked = 0, init_scripts = 0;
    const char *source = "entware";
    const char *reason = "";

    if (raw) {
        managed = 1;
        ext = 0;
        source = "raw";
        sha = am_json_str(raw, "ipk_sha256") ? am_json_str(raw, "ipk_sha256") : "";
        if (am_json_int_default(raw, "size", 0) > 0)
            size = am_json_int_default(raw, "size", 0);
    } else if (external) {
        ext = 1;
        managed = 0;
        source = "external";
        sha = am_json_str(external, "ipk_sha256") ?
              am_json_str(external, "ipk_sha256") : "";
    }
    if (sha && am_valid_hex64(sha)) {
        char path[AM_MAX_PATH];
        snprintf(path, sizeof(path), "%s/cache/artifacts/%s", ctx->storage_root, sha);
        if (!am_path_exists(path))
            snprintf(path, sizeof(path), "%s/incoming/artifacts/%s",
                     ctx->state_root, sha);
        if (am_path_exists(path)) {
            am_error ignore;
            int r;
            am_error_clear(&ignore);
            r = am_ipk_has_init_scripts(ctx, path, &ignore);
            if (r > 0) {
                init_scripts = 1;
                blocked = 1;
                reason = "declares /opt/etc/init.d/S*";
            }
        }
    }
    if (!name) {
        name = am_json_str(raw, "name");
        if (!name)
            name = am_json_str(external, "name");
    }
    if (!version) {
        version = am_json_str(raw, "version");
        if (!version)
            version = am_json_str(external, "version");
    }
    if (!state) {
        state = include_missing ? "not_installed" : "unknown";
    }
    item = json_pack("{s:s,s:s,s:s,s:I,s:I,s:s,s:b,s:b,s:s,s:b,s:s,s:b}",
                     "name", name ? name : "",
                     "version", version ? version : "",
                     "state", state,
                     "installed_size", (json_int_t)installed_size,
                     "size", (json_int_t)size,
                     "source", source,
                     "external", ext,
                     "managed", managed,
                     "ipk_sha256", sha ? sha : "",
                     "blocked", blocked,
                     "blocked_reason", reason,
                     "init_scripts", init_scripts);
    if (!item)
        return NULL;
    if (raw)
        json_object_set_new(item, "raw_record", json_true());
    if (external)
        json_object_set_new(item, "external_record", json_true());
    return item;
}

static json_t *package_inventory(am_ctx *ctx, int include_missing, am_error *err)
{
    json_t *pkgs = am_opkg_status_packages(ctx, err);
    json_t *raws = load_named_records(ctx, "raw");
    json_t *externals = am_opkg_external_list(ctx);
    json_t *out = json_array();
    size_t i;

    for (i = 0; pkgs && i < json_array_size(pkgs); i++) {
        json_t *pkg = json_array_get(pkgs, i);
        const char *name = am_json_str(pkg, "name");
        json_t *item = inventory_item(ctx, pkg, record_by_name(raws, name),
                                      record_by_name(externals, name),
                                      include_missing);
        if (item)
            json_array_append_new(out, item);
    }
    if (include_missing) {
        for (i = 0; raws && i < json_array_size(raws); i++) {
            json_t *r = json_array_get(raws, i);
            const char *name = am_json_str(r, "name");
            if (name && !inventory_has(out, name)) {
                json_t *item = inventory_item(ctx, r, r, NULL, 1);
                if (item) {
                    json_object_set_new(item, "state", json_string("not_installed"));
                    json_array_append_new(out, item);
                }
            }
        }
        for (i = 0; externals && i < json_array_size(externals); i++) {
            json_t *e = json_array_get(externals, i);
            const char *name = am_json_str(e, "name");
            if (name && !inventory_has(out, name)) {
                json_t *item = inventory_item(ctx, e, NULL, e, 1);
                if (item) {
                    json_object_set_new(item, "state", json_string("not_installed"));
                    json_array_append_new(out, item);
                }
            }
        }
    }
    if (pkgs)
        json_decref(pkgs);
    if (raws)
        json_decref(raws);
    if (externals)
        json_decref(externals);
    return out;
}

static json_t *raw_list(am_ctx *ctx, am_error *err)
{
    json_t *all = package_inventory(ctx, 1, err);
    return json_pack("{s:o}", "packages", all ? all : json_array());
}

static json_t *raw_install(am_ctx *ctx, json_t *request, int update,
                           am_error *err)
{
    const char *name = am_json_str(request, "name");
    const char *sha = am_json_str(request, "ipk_sha256");
    char path[AM_MAX_PATH];
    char *p;
    json_t *record = NULL;
    int bad_script = 0;

    if (!typed_consent(request, "RAW") ||
        reauth_required(ctx, request, "addons", err) != 0) {
        if (err && !err->set)
            am_error_set(err, E_PERMISSION, "RAW consent and re-auth are required");
        return NULL;
    }
    if (!am_safe_component(name, 64) || !am_valid_hex64(sha)) {
        am_error_set(err, E_INVALID, "Invalid raw package name or hash");
        return NULL;
    }
    p = artifact_path(ctx, sha);
    if (!p || !am_path_exists(p)) {
        free(p);
        snprintf(path, sizeof(path), "%s/incoming/artifacts/%s", ctx->state_root, sha);
        if (!am_path_exists(path)) {
            am_error_set(err, E_NOT_FOUND, "Local .ipk for this hash is not staged");
            return NULL;
        }
        p = strdup(path);
    }
    bad_script = am_ipk_has_init_scripts(ctx, p, err);
    if (bad_script < 0) {
        free(p);
        return NULL;
    }
    if (bad_script) {
        free(p);
        am_error_set(err, E_CONFLICT,
                     "Raw package declares /opt/etc/init.d/S*; rc.unslung bypass is blocked");
        return NULL;
    }
    {
        struct stat st;
        unsigned char digest[32];
        char actual[65];
        if (stat(p, &st) != 0)
            memset(&st, 0, sizeof(st));
        if (am_sha256_file(p, digest, NULL, err) != 0) {
            free(p);
            return NULL;
        }
        am_sha256_hex(digest, actual);
        if (strcmp(actual, sha)) {
            free(p);
            am_error_set(err, E_HASH,
                         "Raw .ipk SHA-256 does not match the requested hash");
            return NULL;
        }
        if (am_opkg_install_local(ctx, p, err) != 0) {
            free(p);
            return NULL;
        }
        free(p);
        {
            char rawdir[AM_MAX_PATH];
            snprintf(rawdir, sizeof(rawdir), "%s/raw", ctx->state_root);
            am_mkdir_p(rawdir, 0700);
        }
        record = json_pack("{s:s,s:s,s:s,s:b,s:I}", "name", name,
                           "ipk_sha256", sha, "managed_at", "", "rollback", 0,
                           "size", (json_int_t)st.st_size);
    }
    if (record) {
        char now[32];
        char *rp = raw_record_path(ctx, name);
        am_now_iso(now, sizeof(now));
        json_object_set_new(record, "managed_at", json_string(now));
        if (rp) {
            am_state_checked_write(rp, record, 0600, err);
            free(rp);
        }
        json_decref(record);
    }
    am_audit(ctx, update ? "raw.update" : "raw.install",
             json_pack("{s:s,s:s,s:b}", "name", name, "sha256", sha,
                       "rollback", 0));
    return json_pack("{s:s,s:s,s:b}", "state", "installed", "name", name,
                     "rollback", 0);
}

static json_t *raw_remove(am_ctx *ctx, json_t *request, am_error *err)
{
    const char *name = am_json_str(request, "name");
    char *rp;
    if (!typed_consent(request, "RAW") ||
        reauth_required(ctx, request, "addons", err) != 0) {
        if (err && !err->set)
            am_error_set(err, E_PERMISSION, "RAW consent and re-auth are required");
        return NULL;
    }
    if (!am_safe_component(name, 64)) {
        am_error_set(err, E_INVALID, "Invalid package name");
        return NULL;
    }
    if (am_opkg_reverse_dep_check(ctx, name, err) != 0)
        return NULL;
    if (am_opkg_remove(ctx, name, err) != 0)
        return NULL;
    rp = raw_record_path(ctx, name);
    if (rp) {
        unlink(rp);
        free(rp);
    }
    am_audit(ctx, "raw.remove", json_pack("{s:s,s:b}", "name", name,
                                          "rollback", 0));
    return json_pack("{s:s,s:s,s:b}", "state", "removed", "name", name,
                     "rollback", 0);
}

static json_t *external_operation(am_ctx *ctx, const char *op, json_t *request,
                                  am_error *err)
{
    const char *name = am_json_str(request, "name");
    if (!typed_consent(request, "MANAGE") ||
        reauth_required(ctx, request, "addons", err) != 0) {
        if (err && !err->set)
            am_error_set(err, E_PERMISSION, "MANAGE consent and re-auth are required");
        return NULL;
    }
    if (!am_safe_component(name, 64)) {
        am_error_set(err, E_INVALID, "Invalid package name");
        return NULL;
    }
    if (!strcmp(op, "external.manage")) {
        if (am_opkg_external_manage(ctx, name, err) != 0)
            return NULL;
        return json_pack("{s:s,s:s,s:b}", "state", "managed", "name", name,
                         "files_modified", 0);
    }
    if (am_opkg_external_unmanage(ctx, name, err) != 0)
        return NULL;
    return json_pack("{s:s,s:s,s:b}", "state", "unmanaged", "name", name,
                     "files_modified", 0);
}

static json_t *pause_all(am_ctx *ctx, am_error *err)
{
    json_t *installed = am_installed_list(ctx);
    size_t i;
    int stopped = 0;
    for (i = 0; json_is_array(installed) && i < json_array_size(installed); i++) {
        const char *id = am_json_str(json_array_get(installed, i), "id");
        if (!id)
            continue;
        am_service_stop(ctx, id, NULL);
        am_firewall_remove(ctx, id, NULL);
        am_error_clear(err);
        am_dns_remove(ctx, id, NULL);
        am_error_clear(err);
        stopped++;
    }
    json_decref(installed);
    ctx->settings.safe_mode = 1;
    {
        json_t *state = am_state_load(ctx, err);
        if (state) {
            am_state_save(ctx, state, err);
            json_decref(state);
        }
    }
    am_audit(ctx, "pause_all", json_pack("{s:i}", "addons", stopped));
    return json_pack("{s:b,s:i}", "paused", 1, "addons", stopped);
}

static json_t *resume_all(am_ctx *ctx, am_error *err)
{
    json_t *installed = am_installed_list(ctx);
    size_t i;
    int started = 0;
    ctx->settings.safe_mode = 0;
    {
        json_t *state = am_state_load(ctx, err);
        if (state) {
            am_state_save(ctx, state, err);
            json_decref(state);
        }
    }
    for (i = 0; json_is_array(installed) && i < json_array_size(installed); i++) {
        json_t *doc = json_array_get(installed, i);
        const char *id = am_json_str(doc, "id");
        json_t *fw = json_object_get(doc, "firewall");
        json_t *dns = json_object_get(doc, "dns");
        if (!id)
            continue;
        if (fw)
            am_firewall_apply(ctx, id, fw, 1, NULL);
        if (dns)
            am_dns_apply(ctx, id, dns, NULL);
        if (am_json_bool_default(doc, "autostart", 0) &&
            am_service_start(ctx, id, 1, err) == 0)
            started++;
        am_error_clear(err);
    }
    json_decref(installed);
    am_audit(ctx, "resume_all", json_pack("{s:i}", "addons", started));
    return json_pack("{s:b,s:i}", "resumed", 1, "addons", started);
}

static json_t *state_reset(am_ctx *ctx, json_t *request, am_error *err)
{
    json_t *installed;
    size_t i;
    const char *subdirs[] = {
        "serial", "installed", "jobs", "catalog", "incoming", "cache",
        "dnsmasq.d", "diagnostics", "external", "raw", NULL
    };
    if (!typed_consent(request, "RESET") ||
        reauth_required(ctx, request, "addons", err) != 0) {
        if (err && !err->set)
            am_error_set(err, E_PERMISSION, "RESET consent and re-auth are required");
        return NULL;
    }
    installed = am_installed_list(ctx);
    for (i = 0; json_is_array(installed) && i < json_array_size(installed); i++) {
        const char *id = am_json_str(json_array_get(installed, i), "id");
        if (!id)
            continue;
        am_service_stop(ctx, id, NULL);
        am_firewall_remove(ctx, id, NULL);
        am_error_clear(err);
        am_dns_remove(ctx, id, NULL);
        am_error_clear(err);
    }
    json_decref(installed);
    for (i = 0; subdirs[i]; i++) {
        char path[AM_MAX_PATH];
        snprintf(path, sizeof(path), "%s/%s", ctx->state_root, subdirs[i]);
        am_rm_rf(path);
    }
    {
        char path[AM_MAX_PATH];
        snprintf(path, sizeof(path), "%s/state.json", ctx->state_root);
        unlink(path);
    }
    am_state_ensure(ctx);
    am_audit(ctx, "state.reset", json_pack("{s:b,s:b}", "packages_preserved", 1,
                                           "data_preserved", 1));
    return json_pack("{s:b,s:b,s:b}", "reset", 1, "packages_preserved", 1,
                     "data_preserved", 1);
}

static json_t *installed_detail(am_ctx *ctx, const char *id, am_error *err)
{
    json_t *installed = am_installed_load(ctx, id, err);
    json_t *catalog;
    json_t *addon;
    json_t *ver = NULL;
    json_t *out;
    char logpath[AM_MAX_PATH];
    char *log = NULL;
    size_t loglen = 0;

    if (!installed)
        return NULL;
    catalog = am_catalog_load(ctx, ctx->line, ctx->settings.channel, err);
    addon = catalog ? am_catalog_find_addon(catalog, id) : NULL;
    if (addon)
        ver = am_catalog_find_version(addon, am_json_str(installed, "version"));
    out = json_object();
    json_object_set(out, "installed", installed);
    if (ver) {
        json_object_set(out, "version_metadata", ver);
        json_object_set_new(out, "config_schema",
                            json_incref(json_object_get(ver, "config_schema")));
    }
    json_object_set_new(out, "config",
                        json_incref(json_object_get(installed, "config")));
    snprintf(logpath, sizeof(logpath), "%s/logs/%s.log", ctx->storage_root, id);
    if (am_read_file(logpath, &log, &loglen, 8192) == 0) {
        json_object_set_new(out, "log", json_string(log));
        free(log);
    } else {
        json_object_set_new(out, "log", json_string(""));
    }
    am_error_clear(err);
    {
        json_t *feed = am_revocations_load(ctx, ctx->line, ctx->settings.channel,
                                           err);
        json_t *matches = json_array();
        json_t *revs = feed ? json_object_get(feed, "revocations") : NULL;
        size_t i;
        for (i = 0; json_is_array(revs) && i < json_array_size(revs); i++) {
            json_t *r = json_array_get(revs, i);
            if (!strcmp(am_json_str(r, "id"), id))
                json_array_append(matches, r);
        }
        json_object_set_new(out, "revocation", matches);
        if (feed)
            json_decref(feed);
    }
    am_error_clear(err);
    {
        json_t *all = am_installed_list(ctx);
        json_t *deps = json_array();
        size_t i, j;
        for (i = 0; json_is_array(all) && i < json_array_size(all); i++) {
            json_t *d = json_array_get(all, i);
            json_t *depsarr = json_object_get(d, "dependencies");
            for (j = 0; json_is_array(depsarr) && j < json_array_size(depsarr); j++) {
                const char *n = am_json_str(json_array_get(depsarr, j), "name");
                if (n && !strcmp(n, id))
                    json_array_append_new(deps, json_string(am_json_str(d, "id")));
            }
        }
        json_object_set_new(out, "dependents", deps);
        json_decref(all);
    }
    json_decref(installed);
    if (catalog)
        json_decref(catalog);
    return out;
}

static json_t *start_job(am_ctx *ctx, json_t *request, am_error *err)
{
    const char *op = am_json_str(request, "op");
    json_t *job = am_job_create(ctx, op, request, err);
    if (!job)
        return NULL;
    {
        json_t *out = json_pack("{s:s,s:s}", "job_id",
                                am_json_str(job, "id"), "state",
                                am_json_str(job, "state"));
        json_decref(job);
        return out;
    }
}

json_t *am_api_execute(am_ctx *ctx, json_t *request, am_error *err)
{
    const char *op;
    if (!json_is_object(request)) {
        am_error_set(err, E_INVALID, "Request must be a JSON object");
        return NULL;
    }
    op = am_json_str(request, "op");
    if (!op || !*op) {
        am_error_set(err, E_INVALID, "Missing op");
        return NULL;
    }
    if (!strcmp(op, "status"))
        return am_api_status(ctx, err);
    if (!strcmp(op, "catalog.get")) {
        const char *id = am_json_str(request, "id");
        if (id)
            return am_catalog_detail(ctx, id, am_json_str(request, "version"), err);
        return am_catalog_summary(ctx, err);
    }
    if (!strcmp(op, "raw.list"))
        return raw_list(ctx, err);
    if (!strcmp(op, "raw.install") || !strcmp(op, "raw.update"))
        return raw_install(ctx, request, !strcmp(op, "raw.update"), err);
    if (!strcmp(op, "raw.remove"))
        return raw_remove(ctx, request, err);
    if (!strcmp(op, "external.manage") || !strcmp(op, "external.unmanage"))
        return external_operation(ctx, op, request, err);
    if (!strcmp(op, "pause_all"))
        return pause_all(ctx, err);
    if (!strcmp(op, "resume_all"))
        return resume_all(ctx, err);
    if (!strcmp(op, "state.reset"))
        return state_reset(ctx, request, err);
    if (!strcmp(op, "installed.detail")) {
        const char *id = am_json_str(request, "id");
        if (!am_valid_addon_id(id)) {
            am_error_set(err, E_INVALID, "Invalid add-on id");
            return NULL;
        }
        return installed_detail(ctx, id, err);
    }
    if (!strcmp(op, "catalog.refresh")) {
        if (am_catalog_refresh(ctx, request, err) != 0)
            return NULL;
        return am_catalog_summary(ctx, err);
    }
    if (!strcmp(op, "installed.list"))
        return am_api_installed(ctx, err);
    if (!strcmp(op, "updates.list"))
        return am_api_updates(ctx, err);
    if (!strcmp(op, "job.get")) {
        const char *id = am_json_str(request, "id");
        return am_api_job(ctx, id, err);
    }
    if (!strcmp(op, "job.log")) {
        const char *id = am_json_str(request, "id");
        json_t *all = am_api_job(ctx, id, err);
        json_t *log = all ? json_object_get(all, "log") : NULL;
        json_t *out = log ? json_pack("{s:O}", "log", log) : NULL;
        if (all)
            json_decref(all);
        return out;
    }
    if (!strcmp(op, "icon.get")) {
        const char *id = am_json_str(request, "id");
        const char *version = am_json_str(request, "version");
        json_t *catalog = load_catalog_strict(ctx, err);
        json_t *addon, *ver, *icon;
        if (!catalog)
            return NULL;
        addon = am_catalog_find_addon(catalog, id);
        if (!addon) {
            json_decref(catalog);
            am_error_set(err, E_NOT_FOUND, "Add-on is not in the catalog");
            return NULL;
        }
        ver = version ? am_catalog_find_version(addon, version) : NULL;
        if (!ver) {
            json_t *versions = json_object_get(addon, "versions");
            size_t i;
            for (i = 0; json_is_array(versions) && i < json_array_size(versions); i++) {
                json_t *v = json_array_get(versions, i);
                if (!ver || strcmp(am_json_str(v, "version"),
                                   am_json_str(ver, "version")) > 0)
                    ver = v;
            }
        }
        icon = ver ? json_object_get(ver, "icon") : NULL;
        if (!icon)
            icon = json_object_get(addon, "icon");
        if (!icon || !am_valid_hex64(am_json_str(icon, "sha256"))) {
            json_decref(catalog);
            am_error_set(err, E_NOT_FOUND, "Add-on has no verified icon");
            return NULL;
        }
        {
            json_t *out = json_pack("{s:s,s:I}", "sha256",
                                    am_json_str(icon, "sha256"), "size",
                                    (json_int_t)am_json_int_default(icon, "size", 0));
            json_decref(catalog);
            return out;
        }
    }
    if (!strcmp(op, "job.cancel")) {
        const char *id = am_json_str(request, "id");
        if (!id || am_job_cancel(ctx, id, err) != 0)
            return NULL;
        return json_pack("{s:s,s:s}", "id", id, "state", "cancelled");
    }
    if (!strcmp(op, "settings.get"))
        return json_pack("{s:o}", "settings", am_settings_doc(ctx));
    if (!strcmp(op, "settings.set")) {
        json_t *settings = json_object_get(request, "settings");
        am_settings saved = ctx->settings;
        int safe = am_json_bool_default(settings, "safe_mode", -1);
        if (safe < 0)
            safe = am_json_bool_default(request, "safe_mode", -1);
        if (am_settings_set(ctx, request, err) != 0) {
            ctx->settings = saved;
            return NULL;
        }
        if (safe == 1)
            pause_all(ctx, err);
        else if (safe == 0)
            resume_all(ctx, err);
        am_audit(ctx, "settings.set", json_pack("{s:s}", "keys", "present"));
        return json_pack("{s:o}", "settings", am_settings_doc(ctx));
    }
    if (!strcmp(op, "gate"))
        return gate_result(ctx, request);
    if (!strcmp(op, "storage-ready"))
        return storage_ready_operation(ctx, request, err);
    if (!strcmp(op, "storage-stop"))
        return storage_stop_operation(ctx, err);
    if (!strcmp(op, "firewall-reapply"))
        return firewall_reapply_operation(ctx, err);
    if (!strcmp(op, "diagnostics.export"))
        return diagnostics_export(ctx, err);
    if (!strcmp(op, "reauth")) {
        int ttl = 0;
        const char *scope = am_json_str(request, "scope");
        char *token = am_reauth_issue(ctx, am_json_str(request, "password"),
                                      scope ? scope : "addons", &ttl, err);
        if (!token)
            return NULL;
        {
            json_t *out = json_pack("{s:s,s:s,s:i}", "token", token,
                                    "reauth_token", token, "expires_in", ttl);
            free(token);
            return out;
        }
    }
    if (!strcmp(op, "entware.status"))
        return entware_status(ctx, err);
    if (!strcmp(op, "entware.bootstrap") || !strcmp(op, "entware.adopt") ||
        !strcmp(op, "entware.repair") || !strcmp(op, "entware.remove"))
        return entware_operation(ctx, op, request, err);
    if (!strcmp(op, "advanced.enable") || !strcmp(op, "advanced.disable")) {
        json_t *tmp;
        am_settings saved = ctx->settings;
        if (!strcmp(op, "advanced.enable") &&
            reauth_required(ctx, request, "addons", err) != 0)
            return NULL;
        tmp = json_pack("{s:b}", "advanced",
                        !strcmp(op, "advanced.enable"));
        if (am_settings_set(ctx, tmp, err) != 0) {
            ctx->settings = saved;
            json_decref(tmp);
            return NULL;
        }
        json_decref(tmp);
        am_audit(ctx, op, json_pack("{s:b}", "advanced",
                                    !strcmp(op, "advanced.enable")));
        return json_pack("{s:o}", "settings", am_settings_doc(ctx));
    }
    if (!strcmp(op, "install") || !strcmp(op, "update") ||
        !strcmp(op, "remove") || !strcmp(op, "rollback") ||
        !strcmp(op, "start") || !strcmp(op, "stop") ||
        !strcmp(op, "restart")) {
        const char *id = am_json_str(request, "id");
        if (!am_valid_addon_id(id)) {
            am_error_set(err, E_INVALID, "Invalid add-on id");
            return NULL;
        }
        return start_job(ctx, request, err);
    }
    am_error_set(err, E_INVALID, "Unknown op");
    return NULL;
}

int am_operation_run_job(am_ctx *ctx, json_t *job, am_error *err)
{
    const char *op = am_json_str(job, "operation");
    const char *id = am_json_str(job, "addon_id");
    int rc;

    if (!op) {
        am_error_set(err, E_INVALID, "Job has no operation");
        return -1;
    }
    if (!strcmp(op, "install"))
        rc = am_lifecycle_install(ctx, job, err);
    else if (!strcmp(op, "update"))
        rc = am_lifecycle_update(ctx, job, err);
    else if (!strcmp(op, "remove"))
        rc = am_lifecycle_remove(ctx, job, err);
    else if (!strcmp(op, "rollback"))
        rc = am_lifecycle_rollback(ctx, job, err);
    else if (!strcmp(op, "start") || !strcmp(op, "stop") ||
             !strcmp(op, "restart")) {
        if (!am_valid_addon_id(id)) {
            am_error_set(err, E_INVALID, "Invalid add-on id");
            return -1;
        }
        if (!strcmp(op, "start"))
            rc = am_service_start(ctx, id, 0, err);
        else if (!strcmp(op, "stop"))
            rc = am_service_stop(ctx, id, err);
        else
            rc = am_service_restart(ctx, id, err);
        if (rc == 0) {
            am_job_update(ctx, am_json_str(job, "id"), "committed", "committed",
                          1.0, 0, NULL, NULL, NULL);
            am_audit(ctx, op, json_pack("{s:s}", "id", id));
        }
    } else {
        am_error_set(err, E_UNSUPPORTED, "Unsupported job operation");
        rc = -1;
    }
    if (rc != 0) {
        json_t *fresh = am_job_load(ctx, am_json_str(job, "id"), NULL);
        const char *state = fresh ? am_json_str(fresh, "state") : NULL;
        if (!fresh || (state && !strcmp(state, "running"))) {
            am_job_update(ctx, am_json_str(job, "id"), "failed", "failed", 1.0,
                          0, err->set ? err->code : E_INVALID,
                          err->set ? err->message : "Operation failed", NULL);
        }
        if (fresh)
            json_decref(fresh);
    }
    return rc;
}
