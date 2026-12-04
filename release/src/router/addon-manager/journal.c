#include "addon_manager.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int terminal_state(const char *state)
{
    return state && (!strcmp(state, "committed") || !strcmp(state, "failed") ||
                     !strcmp(state, "rolled_back") ||
                     !strcmp(state, "rollback_failed") ||
                     !strcmp(state, "cancelled") ||
                     !strcmp(state, "interrupted"));
}

int am_job_active(json_t *job)
{
    const char *state = am_json_str(job, "state");
    return state && !terminal_state(state);
}

static char *job_path(am_ctx *ctx, const char *id, const char *suffix)
{
    char path[AM_MAX_PATH];
    if (!id || !am_safe_component(id, 96))
        return NULL;
    snprintf(path, sizeof(path), "%s/jobs/%s%s", ctx->state_root, id, suffix);
    return strdup(path);
}

static void append_job_log(am_ctx *ctx, const char *id, const char *fmt, ...)
{
    char *path = job_path(ctx, id, ".log");
    char line[1024];
    char ts[32];
    va_list ap;
    int fd;
    struct stat st;

    if (!path)
        return;
    if (stat(path, &st) == 0 && st.st_size > 1024 * 1024)
        goto done;
    fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0)
        goto done;
    am_now_iso(ts, sizeof(ts));
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    dprintf(fd, "%s %s\n", ts, line);
    close(fd);
done:
    free(path);
}

json_t *am_job_create(am_ctx *ctx, const char *op, json_t *request,
                      am_error *err)
{
    json_t *existing = am_job_find_idempotent(ctx, request);
    json_t *job;
    char id[96];
    char ts[32];
    unsigned char rnd[8];
    char hex[17];
    int queued = 0;
    DIR *d;
    struct dirent *de;

    if (existing)
        return existing;
    if (am_random_bytes(rnd, sizeof(rnd)) != 0 ||
        am_hex_encode(rnd, sizeof(rnd), hex, sizeof(hex)) != 0) {
        am_error_set(err, E_IO, "Cannot generate job id");
        return NULL;
    }
    snprintf(id, sizeof(id), "job-%lld-%s", am_now_ms(), hex);
    /* Bounded queue: count non-terminal jobs. */
    {
        char dirpath[AM_MAX_PATH];
        snprintf(dirpath, sizeof(dirpath), "%s/jobs", ctx->state_root);
        d = opendir(dirpath);
        if (d) {
            while ((de = readdir(d)) != NULL) {
                size_t n = strlen(de->d_name);
                char jid[96];
                json_t *j;
                am_error ignore;
                if (n < 6 || strcmp(de->d_name + n - 5, ".json") || n - 5 > 95)
                    continue;
                memcpy(jid, de->d_name, n - 5);
                jid[n - 5] = '\0';
                am_error_clear(&ignore);
                j = am_job_load(ctx, jid, &ignore);
                if (j) {
                    if (am_job_active(j))
                        queued++;
                    json_decref(j);
                }
            }
            closedir(d);
        }
    }
    if (queued >= AM_QUEUE_MAX) {
        am_error_set(err, E_BUSY, "Queue is full");
        return NULL;
    }
    am_now_iso(ts, sizeof(ts));
    job = json_pack("{s:i,s:s,s:s,s:s,s:s,s:f,s:b,s:s,s:s,s:s}",
                    "schema", 1,
                    "id", id,
                    "operation", op,
                    "state", "queued",
                    "step", "queued",
                    "progress", 0.0,
                    "cancel_safe", 1,
                    "created", ts,
                    "updated", ts,
                    "requester", "local");
    if (!job) {
        am_error_set(err, E_IO, "Out of memory");
        return NULL;
    }
    {
        const char *addon_id = am_json_str(request, "id");
        const char *version = am_json_str(request, "version");
        const char *idem = am_json_str(request, "idempotency_key");
        json_t *copy = json_deep_copy(request);
        if (!json_is_object(copy))
            goto bad_request;
        /* Never persist credentials. */
        json_object_del(copy, "password");
        json_object_del(copy, "reauth_token");
        json_object_set_new(job, "request", copy);
        if (addon_id)
            json_object_set_new(job, "addon_id", json_string(addon_id));
        if (version)
            json_object_set_new(job, "version", json_string(version));
        if (idem)
            json_object_set_new(job, "idempotency_key", json_string(idem));
    }
    if (am_job_save(ctx, job, err) != 0) {
        json_decref(job);
        return NULL;
    }
    append_job_log(ctx, id, "job queued op=%s", op);
    return job;

bad_request:
    json_decref(job);
    am_error_set(err, E_INVALID, "Invalid job request");
    return NULL;
}

json_t *am_job_load(am_ctx *ctx, const char *id, am_error *err)
{
    char *path = job_path(ctx, id, ".json");
    json_t *doc;
    if (!path) {
        am_error_set(err, E_INVALID, "Invalid job id");
        return NULL;
    }
    doc = am_state_checked_read(path, err);
    free(path);
    return doc;
}

int am_job_save(am_ctx *ctx, json_t *job, am_error *err)
{
    const char *id = am_json_str(job, "id");
    char *path;
    int rc;
    if (!id) {
        am_error_set(err, E_INVALID, "Job has no id");
        return -1;
    }
    path = job_path(ctx, id, ".json");
    if (!path) {
        am_error_set(err, E_INVALID, "Invalid job id");
        return -1;
    }
    rc = am_state_checked_write(path, job, 0600, err);
    free(path);
    return rc;
}

int am_job_update(am_ctx *ctx, const char *id, const char *state,
                  const char *step, double progress, int cancel_safe,
                  const char *error_code, const char *error_msg, am_error *err)
{
    json_t *job = am_job_load(ctx, id, err);
    char ts[32];
    int rc;

    if (!job)
        return -1;
    am_now_iso(ts, sizeof(ts));
    json_object_set_new(job, "state", json_string(state ? state : "running"));
    json_object_set_new(job, "step", json_string(step ? step : ""));
    json_object_set_new(job, "progress", json_real(progress));
    json_object_set_new(job, "cancel_safe", json_boolean(cancel_safe));
    json_object_set_new(job, "updated", json_string(ts));
    if (error_code)
        json_object_set_new(job, "error",
                            json_pack("{s:s,s:s}", "code", error_code,
                                      "message", error_msg ? error_msg : ""));
    else
        json_object_del(job, "error");
    rc = am_job_save(ctx, job, err);
    json_decref(job);
    if (rc == 0)
        append_job_log(ctx, id, "state=%s step=%s", state ? state : "",
                       step ? step : "");
    return rc;
}

json_t *am_job_list(am_ctx *ctx, int max)
{
    char dirpath[AM_MAX_PATH];
    DIR *d;
    struct dirent *de;
    json_t *arr = json_array();

    if (!arr)
        return NULL;
    snprintf(dirpath, sizeof(dirpath), "%s/jobs", ctx->state_root);
    d = opendir(dirpath);
    if (!d)
        return arr;
    while ((de = readdir(d)) != NULL) {
        size_t n = strlen(de->d_name);
        char id[96];
        json_t *job;
        am_error err;
        if (n < 6 || strcmp(de->d_name + n - 5, ".json") || n - 5 > 95)
            continue;
        memcpy(id, de->d_name, n - 5);
        id[n - 5] = '\0';
        am_error_clear(&err);
        job = am_job_load(ctx, id, &err);
        if (job) {
            json_array_append_new(arr, job);
            if (max > 0 && (int)json_array_size(arr) >= max)
                break;
        }
    }
    closedir(d);
    return arr;
}

json_t *am_job_find_idempotent(am_ctx *ctx, json_t *request)
{
    const char *op = am_json_str(request, "op");
    const char *idem = am_json_str(request, "idempotency_key");
    const char *id = am_json_str(request, "id");
    const char *version = am_json_str(request, "version");
    char dirpath[AM_MAX_PATH];
    DIR *d;
    struct dirent *de;
    json_t *found = NULL;

    if (!idem || !*idem)
        return NULL;
    snprintf(dirpath, sizeof(dirpath), "%s/jobs", ctx->state_root);
    d = opendir(dirpath);
    if (!d)
        return NULL;
    while ((de = readdir(d)) != NULL) {
        size_t n = strlen(de->d_name);
        char jid[96];
        json_t *job;
        am_error err;
        const char *jidem, *jop, *jaddon, *jver;
        if (n < 6 || strcmp(de->d_name + n - 5, ".json") || n - 5 > 95)
            continue;
        memcpy(jid, de->d_name, n - 5);
        jid[n - 5] = '\0';
        am_error_clear(&err);
        job = am_job_load(ctx, jid, &err);
        if (!job)
            continue;
        jidem = am_json_str(job, "idempotency_key");
        jop = am_json_str(job, "operation");
        jaddon = am_json_str(job, "addon_id");
        jver = am_json_str(job, "version");
        if (jidem && !strcmp(jidem, idem) && jop && op && !strcmp(jop, op) &&
            ((!id && !jaddon) || (id && jaddon && !strcmp(id, jaddon))) &&
            ((!version && !jver) || (version && jver && !strcmp(version, jver)))) {
            found = job;
            break;
        }
        json_decref(job);
    }
    closedir(d);
    return found;
}

int am_job_cancel(am_ctx *ctx, const char *id, am_error *err)
{
    json_t *job = am_job_load(ctx, id, err);
    const char *state;
    int rc;
    if (!job)
        return -1;
    state = am_json_str(job, "state");
    if (!state || terminal_state(state)) {
        json_decref(job);
        am_error_set(err, E_CONFLICT, "Job is already finished");
        return -1;
    }
    if (strcmp(state, "queued") != 0) {
        int safe = am_json_bool_default(job, "cancel_safe", 0);
        if (!safe) {
            json_decref(job);
            am_error_set(err, E_CONFLICT, "Job is not at a safe cancel point");
            return -1;
        }
    }
    json_object_set_new(job, "state", json_string("cancelled"));
    json_object_set_new(job, "step", json_string("cancelled"));
    json_object_set_new(job, "cancel_safe", json_boolean(0));
    rc = am_job_save(ctx, job, err);
    json_decref(job);
    append_job_log(ctx, id, "cancelled");
    return rc;
}

int am_job_recover(am_ctx *ctx, am_error *err)
{
    char dirpath[AM_MAX_PATH];
    DIR *d;
    struct dirent *de;

    (void)err;
    snprintf(dirpath, sizeof(dirpath), "%s/jobs", ctx->state_root);
    d = opendir(dirpath);
    if (!d)
        return 0;
    while ((de = readdir(d)) != NULL) {
        size_t n = strlen(de->d_name);
        char id[96];
        json_t *job;
        am_error ignore;
        const char *state;
        if (n < 6 || strcmp(de->d_name + n - 5, ".json") || n - 5 > 95)
            continue;
        memcpy(id, de->d_name, n - 5);
        id[n - 5] = '\0';
        am_error_clear(&ignore);
        job = am_job_load(ctx, id, &ignore);
        if (!job)
            continue;
        state = am_json_str(job, "state");
        if (state && (!strcmp(state, "running") || !strcmp(state, "queued") ||
                      !strcmp(state, "applying") || !strcmp(state, "verifying"))) {
            const char *addon_id = am_json_str(job, "addon_id");
            char staging[AM_MAX_PATH];
            json_object_set_new(job, "state", json_string("interrupted"));
            json_object_set_new(job, "step", json_string("recovery"));
            json_object_set_new(job, "cancel_safe", json_boolean(0));
            json_object_set_new(job, "error",
                                json_pack("{s:s,s:s}", "code", E_INTERRUPTED,
                                          "message",
                                          "Manager restarted during this job; no release was auto-started"));
            am_job_save(ctx, job, &ignore);
            if (addon_id) {
                snprintf(staging, sizeof(staging), "%s/releases/%s/.staging-%s",
                         ctx->storage_root, addon_id, id);
                am_rm_rf(staging);
            }
            append_job_log(ctx, id, "interrupted by manager restart");
        }
        json_decref(job);
    }
    closedir(d);
    return 0;
}

int am_job_process_next(am_ctx *ctx)
{
    char dirpath[AM_MAX_PATH];
    DIR *d;
    struct dirent *de;
    json_t *next = NULL;
    char next_id[96] = "";

    snprintf(dirpath, sizeof(dirpath), "%s/jobs", ctx->state_root);
    d = opendir(dirpath);
    if (!d)
        return 0;
    while ((de = readdir(d)) != NULL) {
        size_t n = strlen(de->d_name);
        char id[96];
        json_t *job;
        am_error ignore;
        const char *state;
        if (n < 6 || strcmp(de->d_name + n - 5, ".json") || n - 5 > 95)
            continue;
        memcpy(id, de->d_name, n - 5);
        id[n - 5] = '\0';
        am_error_clear(&ignore);
        job = am_job_load(ctx, id, &ignore);
        if (!job)
            continue;
        state = am_json_str(job, "state");
        if (state && !strcmp(state, "queued")) {
            next = job;
            snprintf(next_id, sizeof(next_id), "%s", id);
            break;
        }
        json_decref(job);
    }
    closedir(d);
    if (!next)
        return 0;
    am_job_update(ctx, next_id, "running", "resolving", 0.05, 0, NULL, NULL, NULL);
    {
        am_error err;
        am_error_clear(&err);
        if (am_operation_run_job(ctx, next, &err) != 0) {
            am_job_update(ctx, next_id, "failed", "failed", 1.0, 0,
                          err.set ? err.code : E_INVALID,
                          err.set ? err.message : "Operation failed", NULL);
        }
    }
    json_decref(next);
    return 1;
}
