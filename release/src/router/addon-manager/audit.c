#include "addon_manager.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int audit_last_hash(const char *path, char out[65])
{
    char *buf = NULL;
    size_t len = 0;
    char *line, *last = NULL;
    json_t *doc = NULL;
    const char *hash = NULL;

    out[0] = '\0';
    if (am_read_file(path, &buf, &len, 1024 * 1024) != 0)
        return 0;
    line = strtok(buf, "\n");
    while (line) {
        last = line;
        line = strtok(NULL, "\n");
    }
    if (last) {
        doc = json_loads(last, JSON_REJECT_DUPLICATES, NULL);
        hash = am_json_str(doc, "hash");
        if (hash && am_valid_hex64(hash))
            snprintf(out, 65, "%s", hash);
        json_decref(doc);
    }
    free(buf);
    return 0;
}

int am_audit_rotate(am_ctx *ctx)
{
    char from[AM_MAX_PATH], to[AM_MAX_PATH];
    int i;
    for (i = 2; i >= 1; i--) {
        snprintf(from, sizeof(from), "%s/audit.log.%d", ctx->state_root, i);
        snprintf(to, sizeof(to), "%s/audit.log.%d", ctx->state_root, i + 1);
        if (i == 2)
            unlink(to);
        rename(from, to);
    }
    snprintf(from, sizeof(from), "%s/audit.log", ctx->state_root);
    snprintf(to, sizeof(to), "%s/audit.log.1", ctx->state_root);
    rename(from, to);
    return 0;
}

int am_audit(am_ctx *ctx, const char *event, json_t *detail)
{
    char path[AM_MAX_PATH];
    char prev[65], hash[65];
    char *canon = NULL;
    size_t canonlen = 0;
    char ts[32];
    am_error err;
    json_t *doc;
    char *line;
    int fd;
    struct stat st;

    snprintf(path, sizeof(path), "%s/audit.log", ctx->state_root);
    if (stat(path, &st) == 0 && st.st_size > 1024 * 1024)
        am_audit_rotate(ctx);
    am_error_clear(&err);
    audit_last_hash(path, prev);
    am_now_iso(ts, sizeof(ts));
    doc = json_pack("{s:s,s:s,s:o,s:s}",
                    "time", ts,
                    "event", event ? event : "",
                    "detail", detail ? detail : json_null(),
                    "prev", prev);
    if (!doc)
        return -1;
    if (am_canonical_json(doc, &canon, &canonlen, &err) != 0) {
        json_decref(doc);
        return -1;
    }
    {
        unsigned char raw[32];
        am_sha256_buf(canon, canonlen, raw);
        am_sha256_hex(raw, hash);
    }
    free(canon);
    json_object_set_new(doc, "hash", json_string(hash));
    line = json_dumps(doc, JSON_COMPACT | JSON_SORT_KEYS);
    json_decref(doc);
    if (!line)
        return -1;
    fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
        free(line);
        return -1;
    }
    dprintf(fd, "%s\n", line);
    fsync(fd);
    close(fd);
    free(line);
    return 0;
}
