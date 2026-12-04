#include "addon_manager.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void usage(const char *prog)
{
    fprintf(stderr,
        "Usage: %s [--socket PATH] [--root DIR] [--storage DIR] OP [options]\n"
        "       %s [--root DIR] [--storage DIR] --daemon\n"
        "\n"
        "Read/recovery ops:\n"
        "  status, catalog.get, job.get, settings.get, gate, diagnostics.export\n"
        "  storage-ready, storage-stop, firewall-reapply\n"
        "  <op> '<json request>'   (rc-compatible raw JSON forwarding)\n"
        "Mutation ops:\n"
        "  catalog.refresh [--file index.json]\n"
        "  install|update --id ID [--version V] [--artifact FILE] [--idempotency KEY]\n"
        "  remove --id ID\n"
        "  rollback --id ID [--version V]\n"
        "  start|stop|restart --id ID\n"
        "  job.cancel --id JOB\n"
        "  settings.set (--key K --value V | --settings-json JSON)\n"
        "  entware.bootstrap|entware.adopt|entware.repair|entware.remove\n"
        "  entware.status, raw.list, raw.install|raw.update|raw.remove\n"
        "  external.manage|external.unmanage, state.reset, pause_all, resume_all\n"
        "  advanced.enable|advanced.disable\n",
        prog, prog);
}

static const char *arg_value(int argc, char **argv, int *i, const char *name)
{
    size_t n = strlen(name);
    if (!strncmp(argv[*i], name, n) && argv[*i][n] == '=')
        return argv[*i] + n + 1;
    if (!strcmp(argv[*i], name) && *i + 1 < argc)
        return argv[++(*i)];
    return NULL;
}

static int is_flag(int argc, char **argv, int *i, const char *name)
{
    (void)argc;
    (void)argv;
    (void)i;
    return !strcmp(argv[*i], name);
}

static int stage_file(am_ctx *ctx, const char *src, const char *dst, mode_t mode,
                      am_error *err)
{
    char dir[AM_MAX_PATH];
    char *slash;
    snprintf(dir, sizeof(dir), "%s", dst);
    slash = strrchr(dir, '/');
    if (slash) {
        *slash = '\0';
        if (am_mkdir_p(dir, 0700) != 0) {
            am_error_set(err, E_IO, "Cannot create staging directory");
            return -1;
        }
    }
    if (am_copy_file(src, dst, mode) != 0) {
        am_error_set(err, E_IO, "Cannot stage %s: %s", src, strerror(errno));
        return -1;
    }
    return 0;
}

static int attach_consent_hashes(am_ctx *ctx, json_t *request, am_error *err)
{
    json_t *consent = json_object_get(request, "consent");
    const char *id = am_json_str(request, "id");
    const char *version = am_json_str(request, "version");
    json_t *query;
    json_t *response;
    json_t *data;
    json_t *error;
    const char *ph;
    const char *mh;
    am_error local;

    if (json_is_object(consent) &&
        am_json_str(consent, "permissions_hash") &&
        am_json_str(consent, "manifest_hash"))
        return 0;
    if (!id || !*id) {
        am_error_set(err, E_INVALID, "Install consent needs an add-on id");
        return -1;
    }
    query = json_pack("{s:s,s:s}", "op", "catalog.get", "id", id);
    if (!query) {
        am_error_set(err, E_IO, "Out of memory");
        return -1;
    }
    if (version && *version)
        json_object_set_new(query, "version", json_string(version));
    am_error_clear(&local);
    response = am_client_request(ctx->socket_path, query, &local);
    json_decref(query);
    if (!response) {
        am_error_set(err, local.set ? local.code : E_UNAVAILABLE, "%s",
                     local.set ? local.message : "Cannot read catalog consent");
        return -1;
    }
    if (!am_json_bool_default(response, "ok", 0)) {
        error = json_object_get(response, "error");
        am_error_set(err, am_json_str(error, "code") ? am_json_str(error, "code") : E_INVALID,
                     "%s", am_json_str(error, "message") ?
                           am_json_str(error, "message") : "Catalog consent lookup failed");
        json_decref(response);
        return -1;
    }
    data = json_object_get(response, "data");
    ph = am_json_str(data, "permissions_hash");
    mh = am_json_str(data, "manifest_hash");
    if (!ph || !*ph || !mh || !*mh) {
        json_decref(response);
        am_error_set(err, E_INVALID, "Catalog version has no consent hashes");
        return -1;
    }
    if (!json_is_object(consent)) {
        consent = json_object();
        if (!consent) {
            json_decref(response);
            am_error_set(err, E_IO, "Out of memory");
            return -1;
        }
        json_object_set_new(request, "consent", consent);
    }
    json_object_set_new(consent, "permissions_hash", json_string(ph));
    json_object_set_new(consent, "manifest_hash", json_string(mh));
    json_decref(response);
    return 0;
}

static int run_cli(am_ctx *ctx, int argc, char **argv)
{
    const char *op = NULL;
    const char *id = NULL, *version = NULL, *idem = NULL;
    const char *artifact = NULL, *file = NULL, *key = NULL, *value = NULL;
    const char *settings_json = NULL, *reauth = NULL, *consent = NULL;
    const char *catalog_url = NULL;
    const char *name = NULL, *ipk_sha256 = NULL;
    int purge = 0;
    const char *channel = NULL;
    const char *password = NULL;
    const char *scope = NULL;
    const char *json_arg = NULL;
    json_t *request;
    json_t *response;
    am_error err;
    char request_id[48];
    unsigned char rnd[8];
    char hex[17];
    char op_copy[64];
    int i;
    int pretty = 1;
    int rc = 0;

    for (i = 1; i < argc; i++) {
        const char *v;
        if ((v = arg_value(argc, argv, &i, "--socket"))) {
            snprintf(ctx->socket_path, sizeof(ctx->socket_path), "%s", v);
        } else if ((v = arg_value(argc, argv, &i, "--root"))) {
            snprintf(ctx->state_root, sizeof(ctx->state_root), "%s", v);
        } else if ((v = arg_value(argc, argv, &i, "--storage"))) {
            snprintf(ctx->storage_root, sizeof(ctx->storage_root), "%s", v);
        } else if ((v = arg_value(argc, argv, &i, "--trusted-key-dir"))) {
            snprintf(ctx->settings.trusted_key_dir,
                     sizeof(ctx->settings.trusted_key_dir), "%s", v);
        } else if ((v = arg_value(argc, argv, &i, "--channel"))) {
            channel = v;
        } else if ((v = arg_value(argc, argv, &i, "--id"))) {
            id = v;
        } else if ((v = arg_value(argc, argv, &i, "--version"))) {
            version = v;
        } else if ((v = arg_value(argc, argv, &i, "--idempotency"))) {
            idem = v;
        } else if ((v = arg_value(argc, argv, &i, "--artifact"))) {
            artifact = v;
        } else if ((v = arg_value(argc, argv, &i, "--file"))) {
            file = v;
        } else if ((v = arg_value(argc, argv, &i, "--url"))) {
            catalog_url = v;
        } else if ((v = arg_value(argc, argv, &i, "--key"))) {
            key = v;
        } else if ((v = arg_value(argc, argv, &i, "--value"))) {
            value = v;
        } else if ((v = arg_value(argc, argv, &i, "--settings-json"))) {
            settings_json = v;
        } else if ((v = arg_value(argc, argv, &i, "--reauth-token"))) {
            reauth = v;
        } else if ((v = arg_value(argc, argv, &i, "--password"))) {
            password = v;
        } else if ((v = arg_value(argc, argv, &i, "--scope"))) {
            scope = v;
        } else if ((v = arg_value(argc, argv, &i, "--consent"))) {
            consent = v;
        } else if ((v = arg_value(argc, argv, &i, "--name"))) {
            name = v;
        } else if ((v = arg_value(argc, argv, &i, "--ipk-sha256"))) {
            ipk_sha256 = v;
        } else if (is_flag(argc, argv, &i, "--purge")) {
            purge = 1;
        } else if (is_flag(argc, argv, &i, "--compact")) {
            pretty = 0;
        } else if (is_flag(argc, argv, &i, "--help") || is_flag(argc, argv, &i, "-h")) {
            usage(argv[0]);
            return 0;
        } else if (!strcmp(argv[i], "--daemon")) {
            return am_daemon_run(ctx);
        } else if (argv[i][0] == '{') {
            json_arg = argv[i];
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            usage(argv[0]);
            return 2;
        } else if (!op) {
            op = argv[i];
        } else {
            fprintf(stderr, "Unexpected argument: %s\n", argv[i]);
            return 2;
        }
    }
    if (!op && !json_arg) {
        usage(argv[0]);
        return 2;
    }
    if (!op && json_arg)
        op = "";
    if (!strcmp(op, "daemon"))
        return am_daemon_run(ctx);
    if (channel) {
        if (strcmp(channel, "stable") && strcmp(channel, "beta")) {
            fprintf(stderr, "channel must be stable or beta\n");
            return 2;
        }
        snprintf(ctx->settings.channel, sizeof(ctx->settings.channel), "%s", channel);
    }

    am_error_clear(&err);
    if (!strcmp(op, "catalog.refresh") && file) {
        char dst[AM_MAX_PATH];
        if (am_state_ensure(ctx) != 0) {
            fprintf(stderr, "Cannot initialize roots: %s\n", strerror(errno));
            return 1;
        }
        snprintf(dst, sizeof(dst), "%s/incoming/%s-%s-index.json",
                 ctx->state_root, ctx->line, ctx->settings.channel);
        if (stage_file(ctx, file, dst, 0600, &err) != 0) {
            fprintf(stderr, "%s\n", err.message);
            return 1;
        }
    }
    if (artifact && (!strcmp(op, "install") || !strcmp(op, "update"))) {
        unsigned char digest[32];
        unsigned long long size;
        char sha[65];
        char dst[AM_MAX_PATH];
        if (am_state_ensure(ctx) != 0 ||
            am_sha256_file(artifact, digest, &size, &err) != 0) {
            fprintf(stderr, "%s\n", err.set ? err.message : "Cannot hash artifact");
            return 1;
        }
        am_sha256_hex(digest, sha);
        snprintf(dst, sizeof(dst), "%s/cache/artifacts/%s", ctx->storage_root, sha);
        if (stage_file(ctx, artifact, dst, 0600, &err) != 0) {
            fprintf(stderr, "%s\n", err.message);
            return 1;
        }
    }

    if (am_random_bytes(rnd, sizeof(rnd)) != 0 ||
        am_hex_encode(rnd, sizeof(rnd), hex, sizeof(hex)) != 0)
        snprintf(request_id, sizeof(request_id), "req-cli");
    else
        snprintf(request_id, sizeof(request_id), "req-%s", hex);

    request = json_pack("{s:s,s:s}", "op", op, "request_id", request_id);
    if (json_arg) {
        json_error_t jerr;
        if (request)
            json_decref(request);
        request = json_loads(json_arg, JSON_REJECT_DUPLICATES, &jerr);
        if (!json_is_object(request)) {
            if (request)
                json_decref(request);
            fprintf(stderr, "Invalid JSON request argument: %s\n", jerr.text);
            return 2;
        }
        if (op && *op && !am_json_str(request, "op"))
            json_object_set_new(request, "op", json_string(op));
        if (!am_json_str(request, "request_id"))
            json_object_set_new(request, "request_id", json_string(request_id));
        op = am_json_str(request, "op");
        if (!op || !*op) {
            fprintf(stderr, "JSON request has no op\n");
            json_decref(request);
            return 2;
        }
    }
    if (op) {
        snprintf(op_copy, sizeof(op_copy), "%s", op);
        op = op_copy;
    }
    if (!request) {
        fprintf(stderr, "Out of memory\n");
        return 1;
    }
    if (id)
        json_object_set_new(request, "id", json_string(id));
    if (version)
        json_object_set_new(request, "version", json_string(version));
    if (!idem) {
        if (am_random_bytes(rnd, sizeof(rnd)) == 0 &&
            am_hex_encode(rnd, sizeof(rnd), hex, sizeof(hex)) == 0)
            idem = hex;
    }
    if (idem && (!strcmp(op, "install") || !strcmp(op, "update") ||
                 !strcmp(op, "remove")))
        json_object_set_new(request, "idempotency_key", json_string(idem));
    if (reauth)
        json_object_set_new(request, "reauth_token", json_string(reauth));
    if (password)
        json_object_set_new(request, "password", json_string(password));
    if (scope)
        json_object_set_new(request, "scope", json_string(scope));
    if (catalog_url && !json_arg && !strcmp(op, "catalog.refresh"))
        json_object_set_new(request, "url", json_string(catalog_url));
    if (name)
        json_object_set_new(request, "name", json_string(name));
    if (ipk_sha256)
        json_object_set_new(request, "ipk_sha256", json_string(ipk_sha256));
    if (purge)
        json_object_set_new(request, "purge", json_boolean(1));
    if (!json_arg && (!strcmp(op, "install") || !strcmp(op, "update"))) {
        json_t *c = json_pack("{s:b,s:s}", "accepted", 1, "typed",
                              consent ? consent : "ALLOW");
        if (c)
            json_object_set_new(request, "consent", c);
    }
    if (!json_arg && (!strncmp(op, "raw.", 4) || !strncmp(op, "external.", 9) ||
                      !strcmp(op, "state.reset"))) {
        const char *typed = !strncmp(op, "raw.", 4) ? "RAW" :
                            !strncmp(op, "external.", 9) ? "MANAGE" : "RESET";
        json_t *c = json_pack("{s:b,s:s}", "accepted", 1, "typed", typed);
        if (c)
            json_object_set_new(request, "consent", c);
    }
    if (!json_arg && !strcmp(op, "settings.set")) {
        json_t *settings = NULL;
        if (settings_json) {
            json_error_t jerr;
            settings = json_loads(settings_json, JSON_REJECT_DUPLICATES, &jerr);
            if (!json_is_object(settings)) {
                if (settings)
                    json_decref(settings);
                fprintf(stderr, "Invalid --settings-json: %s\n", jerr.text);
                json_decref(request);
                return 2;
            }
        } else if (key && value) {
            json_t *v;
            if (!strcmp(value, "true"))
                v = json_true();
            else if (!strcmp(value, "false"))
                v = json_false();
            else if (!strcmp(key, "refresh_hours"))
                v = json_integer(strtoll(value, NULL, 10));
            else
                v = json_string(value);
            settings = json_object();
            json_object_set_new(settings, key, v);
        } else {
            fprintf(stderr, "settings.set needs --key/--value or --settings-json\n");
            json_decref(request);
            return 2;
        }
        json_object_set_new(request, "settings", settings);
    }

    if (!json_arg && (!strcmp(op, "install") || !strcmp(op, "update"))) {
        if (attach_consent_hashes(ctx, request, &err) != 0) {
            fprintf(stderr, "addon-manager: %s: %s\n",
                    err.set ? err.code : E_UNAVAILABLE,
                    err.set ? err.message : "Cannot prepare install consent");
            json_decref(request);
            return 1;
        }
    }
    response = am_client_request(ctx->socket_path, request, &err);
    json_decref(request);
    if (!response) {
        fprintf(stderr, "addon-manager: %s: %s\n",
                err.set ? err.code : E_UNAVAILABLE, err.message);
        return 1;
    }
    if (!am_json_bool_default(response, "ok", 0)) {
        json_t *error = json_object_get(response, "error");
        fprintf(stderr, "addon-manager: %s: %s\n",
                am_json_str(error, "code") ? am_json_str(error, "code") : E_INVALID,
                am_json_str(error, "message") ? am_json_str(error, "message") : "");
        rc = 1;
    } else if (!strcmp(op, "gate")) {
        json_t *data = json_object_get(response, "data");
        if (data && !am_json_bool_default(data, "allow", 0))
            rc = 2;
    }
    {
        char *dump = json_dumps(response, pretty ? JSON_INDENT(2) | JSON_SORT_KEYS
                                                 : JSON_COMPACT | JSON_SORT_KEYS);
        if (dump) {
            printf("%s\n", dump);
            free(dump);
        }
    }
    json_decref(response);
    return rc;
}

int main(int argc, char **argv)
{
    am_ctx ctx;
    const char *base;
    int host_test = 0;
    const char *root = NULL, *storage = NULL, *socket_path = NULL;
    const char *trusted_key_dir = NULL;
    int i;

#ifdef ADDON_HOST_TEST
    host_test = 1;
#endif
    for (i = 1; i < argc; i++) {
        const char *v;
        if ((v = arg_value(argc, argv, &i, "--root")))
            root = v;
        else if ((v = arg_value(argc, argv, &i, "--storage")))
            storage = v;
        else if ((v = arg_value(argc, argv, &i, "--socket")))
            socket_path = v;
        else if ((v = arg_value(argc, argv, &i, "--trusted-key-dir")))
            trusted_key_dir = v;
    }
    if (am_ctx_init(&ctx, root, storage, socket_path, host_test) != 0) {
        fprintf(stderr, "Invalid add-on manager configuration\n");
        return 2;
    }
    if (trusted_key_dir) {
        snprintf(ctx.settings.trusted_key_dir, sizeof(ctx.settings.trusted_key_dir),
                 "%s", trusted_key_dir);
    }
    base = strrchr(argv[0], '/');
    base = base ? base + 1 : argv[0];
    if (strstr(base, "addon-managerd")) {
        return am_daemon_run(&ctx);
    }
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--daemon"))
            return am_daemon_run(&ctx);
    }
    return run_cli(&ctx, argc, argv);
}
