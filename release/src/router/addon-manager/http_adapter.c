#include "addon_manager.h"
#include "addon_http.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int status_for_code(const char *code)
{
    if (!code)
        return 500;
    if (!strcmp(code, E_INVALID)) return 400;
    if (!strcmp(code, E_AUTH) || !strcmp(code, E_CSRF)) return 403;
    if (!strcmp(code, E_NOT_FOUND)) return 404;
    if (!strcmp(code, E_BUSY) || !strcmp(code, E_CONFLICT) ||
        !strcmp(code, E_INDEX_ROLLBACK)) return 409;
    if (!strcmp(code, E_RATE_LIMIT)) return 429;
    if (!strcmp(code, E_TIMEOUT) || !strcmp(code, E_IO) ||
        !strcmp(code, E_SERVICE_FAILED) || !strcmp(code, E_DNS_APPLY))
        return 500;
    if (!strcmp(code, E_UNAVAILABLE)) return 503;
    if (!strcmp(code, E_UNSUPPORTED)) return 501;
    return 500;
}

static char *dump_doc(json_t *doc)
{
    char *out;
    if (!doc)
        return NULL;
    out = json_dumps(doc, JSON_COMPACT | JSON_SORT_KEYS);
    json_decref(doc);
    return out;
}

static char *error_envelope(const char *request_id, const char *code,
                            const char *message, int *http_status)
{
    json_t *doc = json_pack("{s:b,s:s,s:{s:s,s:s}}", "ok", 0,
                            "request_id", request_id ? request_id : "",
                            "error", "code", code ? code : E_INVALID,
                            "message", message ? message : "");
    if (http_status)
        *http_status = status_for_code(code);
    return dump_doc(doc);
}

static char *error_data(const char *code, const char *message, int *http_status)
{
    json_t *doc = json_pack("{s:{s:s,s:s}}", "error", "code",
                            code ? code : E_INVALID, "message",
                            message ? message : "");
    if (http_status)
        *http_status = status_for_code(code);
    return dump_doc(doc);
}

static void set_err(char *errbuf, size_t errlen, const char *code,
                    const char *message)
{
    if (errbuf && errlen)
        snprintf(errbuf, errlen, "%s: %s", code ? code : E_IO,
                 message ? message : "");
}

static int request_field_allowed(const char *key)
{
    static const char *const allowed[] = {
        "op", "id", "version", "idempotency_key", "reauth_token",
        "consent", "password", "settings", "request_id", "channel",
        "auto_update", "advanced", "allow_wan_exposure", "safe_mode",
        "refresh_hours", "scope", "name", "ipk_sha256", "purge",
        "sha256", "signature", "key_id", NULL
    };
    size_t i;
    for (i = 0; allowed[i]; i++)
        if (!strcmp(key, allowed[i]))
            return 1;
    return 0;
}

static int mutation_op_allowed(const char *op)
{
    static const char *const allowed[] = {
        "catalog.refresh", "install", "update", "remove", "rollback",
        "start", "stop", "restart", "job.cancel", "settings.set",
        "entware.bootstrap", "entware.adopt", "entware.repair",
        "entware.remove", "advanced.enable", "advanced.disable",
        "diagnostics.export", "reauth", "raw.install", "raw.update",
        "raw.remove", "external.manage", "external.unmanage", "state.reset",
        "pause_all", "resume_all", NULL
    };
    size_t i;
    for (i = 0; allowed[i]; i++)
        if (!strcmp(op, allowed[i]))
            return 1;
    return 0;
}

char *am_http_execute(const char *socket_path, const char *request_json,
                      int https, int *http_status,
                      char *errbuf, size_t errlen)
{
    json_t *request;
    json_t *response;
    json_error_t jerr;
    const char *op;
    const char *request_id;
    char request_id_copy[96];
    const char *key;
    json_t *value;
    char *out;
    am_error err;

    if (!https)
        return error_envelope("", E_AUTH, "Mutations require HTTPS", http_status);
    request = json_loads(request_json ? request_json : "",
                         JSON_REJECT_DUPLICATES, &jerr);
    if (!json_is_object(request)) {
        if (request)
            json_decref(request);
        return error_envelope("", E_INVALID, "Request is not a JSON object",
                              http_status);
    }
    json_object_foreach(request, key, value) {
        (void)value;
        if (!request_field_allowed(key)) {
            json_decref(request);
            return error_envelope("", E_INVALID, "Unknown request field",
                                  http_status);
        }
    }
    op = am_json_str(request, "op");
    if (!op || !mutation_op_allowed(op)) {
        json_decref(request);
        return error_envelope("", E_INVALID,
                              "Operation is not allowed on addons.cgi",
                              http_status);
    }
    request_id = am_json_str(request, "request_id");
    if (!request_id) {
        unsigned char rnd[8];
        char hex[17];
        char rid[40];
        if (am_random_bytes(rnd, sizeof(rnd)) == 0 &&
            am_hex_encode(rnd, sizeof(rnd), hex, sizeof(hex)) == 0)
            snprintf(rid, sizeof(rid), "req-http-%s", hex);
        else
            snprintf(rid, sizeof(rid), "req-http");
        json_object_set_new(request, "request_id", json_string(rid));
        request_id = am_json_str(request, "request_id");
    }
    am_error_clear(&err);
    snprintf(request_id_copy, sizeof(request_id_copy), "%s",
             request_id ? request_id : "");
    response = am_client_request(socket_path, request, &err);
    json_decref(request);
    if (!response) {
        set_err(errbuf, errlen, err.set ? err.code : E_UNAVAILABLE,
                err.set ? err.message : "Add-on manager is unavailable");
        return error_envelope(request_id_copy, err.set ? err.code : E_UNAVAILABLE,
                              err.set ? err.message : "Add-on manager is unavailable",
                              http_status);
    }
    out = json_dumps(response, JSON_COMPACT | JSON_SORT_KEYS);
    if (json_is_true(json_object_get(response, "ok"))) {
        if (http_status)
            *http_status = 200;
    } else {
        json_t *error = json_object_get(response, "error");
        if (http_status)
            *http_status = status_for_code(am_json_str(error, "code"));
    }
    json_decref(response);
    if (!out && errbuf && errlen)
        set_err(errbuf, errlen, E_IO, "Cannot serialize response");
    return out;
}

static json_t *client_data(const char *socket_path, json_t *request,
                           int *http_status, char *errbuf, size_t errlen)
{
    json_t *response = am_client_request(socket_path, request, NULL);
    json_t *data;
    if (!response)
        return NULL;
    if (!json_is_true(json_object_get(response, "ok"))) {
        json_t *error = json_object_get(response, "error");
        if (http_status)
            *http_status = status_for_code(am_json_str(error, "code"));
        if (errbuf && errlen)
            set_err(errbuf, errlen, am_json_str(error, "code"),
                    am_json_str(error, "message"));
        json_decref(response);
        return NULL;
    }
    data = json_object_get(response, "data");
    if (!data) {
        json_decref(response);
        return NULL;
    }
    json_incref(data);
    json_decref(response);
    return data;
}

char *am_http_state(const char *socket_path, const char *cookie,
                    const char *secret_path, int https, int enabled,
                    int *http_status, char *errbuf, size_t errlen)
{
    json_t *request = json_pack("{s:s}", "op", "status");
    json_t *data = NULL;
    json_t *settings;
    json_t *fallback;
    char *token;

    if (request)
        data = client_data(socket_path, request, http_status, errbuf, errlen);
    if (request)
        json_decref(request);
    if (!data) {
        char now[32];
        am_now_iso(now, sizeof(now));
        fallback = json_object();
        if (fallback) {
            json_object_set_new(fallback, "manager",
                                json_pack("{s:s,s:s,s:i}", "state", "unavailable",
                                          "version", "", "uptime", 0));
            json_object_set_new(fallback, "storage",
                                json_pack("{s:s}", "state", "offline"));
            json_object_set_new(fallback, "entware",
                                json_pack("{s:s}", "state", "unknown"));
            json_object_set_new(fallback, "catalog",
                                json_pack("{s:s}", "state", "empty"));
            json_object_set_new(fallback, "updates",
                                json_pack("{s:i,s:i}", "count", 0, "security", 0));
            json_object_set_new(fallback, "addons",
                                json_pack("{s:i,s:i,s:i}", "installed", 0,
                                          "needs_review", 0, "revoked", 0));
            json_object_set_new(fallback, "job", json_null());
            json_object_set_new(fallback, "settings",
                                json_pack("{s:s,s:s,s:b,s:b,s:b,s:i}",
                                          "channel", "stable", "auto_update",
                                          "security", "advanced", 0,
                                          "allow_wan_exposure", 0, "safe_mode",
                                          0, "refresh_hours", 24));
            json_object_set_new(fallback, "time", json_string(now));
        }
        if (!fallback)
            return NULL;
        data = fallback;
    }
    settings = json_object_get(data, "settings");
    json_object_set_new(data, "capabilities",
                        json_pack("{s:b,s:b}", "mutations",
                                  https && enabled, "raw",
                                  am_json_bool_default(settings, "advanced", 0)));
    if (https) {
        token = am_csrf_token_for_cookie(secret_path, cookie);
        if (token) {
            json_object_set_new(data, "csrf", json_string(token));
            free(token);
        }
    }
    if (http_status)
        *http_status = 200;
    return dump_doc(data);
}

char *am_http_read(const char *socket_path, const char *op, const char *id,
                   int *http_status, char *errbuf, size_t errlen)
{
    json_t *request = json_pack("{s:s}", "op", op);
    json_t *data;
    if (!request)
        return NULL;
    if (id)
        json_object_set_new(request, "id", json_string(id));
    data = client_data(socket_path, request, http_status, errbuf, errlen);
    json_decref(request);
    if (!data) {
        if (errbuf && errlen && *errbuf) {
            char code[64];
            char message[512];
            snprintf(code, sizeof(code), "%s", errbuf);
            {
                char *colon = strstr(code, ": ");
                if (colon) {
                    snprintf(message, sizeof(message), "%s", colon + 2);
                    *colon = '\0';
                } else {
                    message[0] = '\0';
                }
            }
            return error_data(code, message, http_status);
        }
        return error_data(E_UNAVAILABLE, "Add-on manager unavailable",
                          http_status);
    }
    if (http_status)
        *http_status = 200;
    return dump_doc(data);
}

char *am_http_icon_sha(const char *socket_path, const char *id,
                       const char *version, int *http_status,
                       char *errbuf, size_t errlen)
{
    json_t *request = json_pack("{s:s,s:s}", "op", "icon.get", "id", id);
    json_t *data;
    char *sha;
    if (!request)
        return NULL;
    if (version)
        json_object_set_new(request, "version", json_string(version));
    data = client_data(socket_path, request, http_status, errbuf, errlen);
    json_decref(request);
    if (!data)
        return NULL;
    sha = strdup(am_json_str(data, "sha256") ? am_json_str(data, "sha256") : "");
    json_decref(data);
    if (!*sha) {
        free(sha);
        return NULL;
    }
    return sha;
}

char *am_http_job_log(const char *socket_path, const char *job,
                      int *http_status, char *errbuf, size_t errlen)
{
    json_t *request = json_pack("{s:s,s:s}", "op", "job.get", "id", job);
    json_t *data;
    json_t *lines;
    char *out;
    size_t i, used = 0;
    if (!request)
        return NULL;
    data = client_data(socket_path, request, http_status, errbuf, errlen);
    json_decref(request);
    if (!data)
        return NULL;
    lines = json_object_get(data, "log");
    if (!json_is_array(lines)) {
        json_decref(data);
        return NULL;
    }
    out = malloc(16384);
    if (!out) {
        json_decref(data);
        return NULL;
    }
    for (i = 0; i < json_array_size(lines) && used < 16000; i++) {
        const char *line = json_string_value(json_array_get(lines, i));
        int n;
        if (!line)
            continue;
        n = snprintf(out + used, 16384 - used, "%s\n", line);
        if (n < 0)
            break;
        used += (size_t)n;
    }
    out[used < 16384 ? used : 16383] = '\0';
    json_decref(data);
    if (http_status)
        *http_status = 200;
    return out;
}
