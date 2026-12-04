#include "addon_manager.h"

#include <crypt.h>
#include <errno.h>
#include <fcntl.h>
#include <openssl/hmac.h>
#include <pwd.h>
#include <shadow.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define REAUTH_TTL 300
#define REAUTH_MAX_FAILURES 5
#define REAUTH_LOCK_SECONDS 300

static int constant_time_eq(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b), i;
    unsigned char d = (unsigned char)(la ^ lb);
    size_t n = la < lb ? la : lb;
    for (i = 0; i < n; i++)
        d |= (unsigned char)(a[i] ^ b[i]);
    return d == 0;
}

static void token_key(am_ctx *ctx, unsigned char key[32])
{
    char path[AM_MAX_PATH], *buf = NULL;
    size_t len = 0, i;
    unsigned int v;

    snprintf(path, sizeof(path), "%s/reauth.key", ctx->state_root);
    if (am_read_file(path, &buf, &len, 128) == 0 && buf) {
        char *p = am_trim(buf);
        if (strlen(p) == 64) {
            for (i = 0; i < 32; i++) {
                if (sscanf(p + i * 2, "%2x", &v) == 1)
                    key[i] = (unsigned char)v;
            }
            free(buf);
            return;
        }
        free(buf);
    }
    if (am_random_bytes(key, 32) == 0) {
        char hex[65], dir[AM_MAX_PATH];
        char *slash;
        am_hex_encode(key, 32, hex, sizeof(hex));
        snprintf(dir, sizeof(dir), "%s", path);
        slash = strrchr(dir, '/');
        if (slash) {
            *slash = '\0';
            am_mkdir_p(dir, 0700);
        }
        am_write_file_atomic(path, hex, strlen(hex), 0600);
    }
}

static char *hmac_b64url(am_ctx *ctx, const char *data)
{
    unsigned char key[32], mac[EVP_MAX_MD_SIZE];
    unsigned int maclen = 0;
    char *b64;
    size_t i;

    token_key(ctx, key);
    if (!HMAC(EVP_sha256(), key, sizeof(key),
              (const unsigned char *)data, strlen(data), mac, &maclen))
        return NULL;
    b64 = am_base64_encode(mac, maclen);
    if (!b64)
        return NULL;
    for (i = 0; b64[i]; i++) {
        if (b64[i] == '+') b64[i] = '-';
        else if (b64[i] == '/') b64[i] = '_';
        else if (b64[i] == '=') { b64[i] = '\0'; break; }
    }
    return b64;
}

static int reauth_state_load(am_ctx *ctx, json_t **out)
{
    char path[AM_MAX_PATH];
    am_error err;
    snprintf(path, sizeof(path), "%s/reauth.json", ctx->state_root);
    am_error_clear(&err);
    *out = am_state_checked_read(path, &err);
    if (!*out) {
        if (am_path_exists(path))
            return -1;
        *out = json_pack("{s:i,s:I}", "failures", 0, "locked_until", 0);
        if (!*out)
            return -1;
    }
    return 0;
}

static void reauth_state_save(am_ctx *ctx, json_t *state)
{
    char path[AM_MAX_PATH];
    am_error err;
    snprintf(path, sizeof(path), "%s/reauth.json", ctx->state_root);
    am_error_clear(&err);
    am_state_checked_write(path, state, 0600, &err);
}

static int password_ok(am_ctx *ctx, const char *password, am_error *err)
{
    if (ctx->host_test) {
        const char *hash = getenv("ADDON_MANAGER_TEST_PASSWORD_HASH");
        const char *plain = getenv("ADDON_MANAGER_TEST_PASSWORD");
        if (hash && *hash) {
            struct crypt_data data;
            char *calc;
            memset(&data, 0, sizeof(data));
            calc = crypt_r(password, hash, &data);
            return calc && constant_time_eq(calc, hash);
        }
        if (plain && *plain) {
            if (constant_time_eq(password, plain))
                return 1;
            am_error_set(err, E_AUTH, "Admin password is incorrect");
            return 0;
        }
        am_error_set(err, E_AUTH,
                     "Host reauth has no ADDON_MANAGER_TEST_PASSWORD(_HASH)");
        return 0;
    }
    {
        const char *user = getenv("ADDON_MANAGER_ADMIN_USER");
        struct spwd *sp;
        struct crypt_data data;
        char *calc;
        char username[64];
        if (!user || !*user)
            user = "admin";
        snprintf(username, sizeof(username), "%s", user);
        sp = getspnam(username);
        if (!sp) {
            struct passwd *pw = getpwnam(username);
            if (pw && pw->pw_passwd && strcmp(pw->pw_passwd, "x") &&
                strcmp(pw->pw_passwd, "*")) {
                memset(&data, 0, sizeof(data));
                calc = crypt_r(password, pw->pw_passwd, &data);
                return calc && constant_time_eq(calc, pw->pw_passwd);
            }
            am_error_set(err, E_AUTH, "Admin password source is unavailable");
            return 0;
        }
        memset(&data, 0, sizeof(data));
        calc = crypt_r(password, sp->sp_pwdp, &data);
        if (calc && constant_time_eq(calc, sp->sp_pwdp))
            return 1;
    }
    am_error_set(err, E_AUTH, "Admin password is incorrect");
    return 0;
}

char *am_reauth_issue(am_ctx *ctx, const char *password, const char *scope,
                      int *ttl_out, am_error *err)
{
    json_t *state = NULL;
    long long now = (long long)time(NULL);
    long long locked = 0;
    int failures = 0;
    char payload[512], noncehex[33], *mac, *token;
    unsigned char nonce[16];

    if (!password || !*password) {
        am_error_set(err, E_AUTH, "Password is required");
        return NULL;
    }
    if (!scope || !*scope)
        scope = "addons";
    if (reauth_state_load(ctx, &state) != 0) {
        am_error_set(err, E_STATE_CORRUPT, "Reauth rate-limit state is corrupt");
        return NULL;
    }
    locked = am_json_int_default(state, "locked_until", 0);
    failures = (int)am_json_int_default(state, "failures", 0);
    if (locked > now) {
        json_decref(state);
        am_error_set(err, E_RATE_LIMIT, "Too many failed re-auth attempts");
        return NULL;
    }
    if (!password_ok(ctx, password, err)) {
        failures++;
        json_object_set_new(state, "failures", json_integer(failures));
        if (failures >= REAUTH_MAX_FAILURES)
            json_object_set_new(state, "locked_until",
                                json_integer(now + REAUTH_LOCK_SECONDS));
        reauth_state_save(ctx, state);
        json_decref(state);
        return NULL;
    }
    json_decref(state);
    {
        char path[AM_MAX_PATH];
        snprintf(path, sizeof(path), "%s/reauth.json", ctx->state_root);
        unlink(path);
    }
    if (am_random_bytes(nonce, sizeof(nonce)) != 0)
        return NULL;
    am_hex_encode(nonce, sizeof(nonce), noncehex, sizeof(noncehex));
    snprintf(payload, sizeof(payload), "v1\n%s\n%lld\n%s", scope,
             now + REAUTH_TTL, noncehex);
    mac = hmac_b64url(ctx, payload);
    if (!mac)
        return NULL;
    {
        size_t n = strlen(payload) + strlen(mac) + 4;
        token = malloc(n);
        if (token)
            snprintf(token, n, "%s\n%s", payload, mac);
    }
    free(mac);
    if (ttl_out)
        *ttl_out = REAUTH_TTL;
    am_audit(ctx, "reauth.success", json_pack("{s:s}", "scope", scope));
    return token;
}

int am_reauth_verify(am_ctx *ctx, const char *token, const char *scope,
                     am_error *err)
{
    char *copy, *lines[5], *save = NULL, *p;
    int n = 0;
    long long expiry;
    char payload[512];
    char *mac;

    if (!token || !*token) {
        am_error_set(err, E_AUTH, "Re-auth token is required");
        return -1;
    }
    copy = strdup(token);
    if (!copy)
        return -1;
    p = strtok_r(copy, "\n", &save);
    while (p && n < 5) {
        lines[n++] = p;
        p = strtok_r(NULL, "\n", &save);
    }
    if (n != 5 || strcmp(lines[0], "v1")) {
        free(copy);
        am_error_set(err, E_AUTH, "Invalid re-auth token");
        return -1;
    }
    expiry = strtoll(lines[2], NULL, 10);
    if (expiry < (long long)time(NULL)) {
        free(copy);
        am_error_set(err, E_AUTH, "Re-auth token has expired");
        return -1;
    }
    if (scope && *scope && strcmp(lines[1], scope)) {
        free(copy);
        am_error_set(err, E_AUTH, "Re-auth token scope does not match");
        return -1;
    }
    snprintf(payload, sizeof(payload), "v1\n%s\n%s\n%s", lines[1], lines[2],
             lines[3]);
    mac = hmac_b64url(ctx, payload);
    if (!mac || !constant_time_eq(mac, lines[4])) {
        free(mac);
        free(copy);
        am_error_set(err, E_AUTH, "Invalid re-auth token");
        return -1;
    }
    free(mac);
    free(copy);
    return 0;
}
