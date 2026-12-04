/*
 * Source-owned Add-ons HTTP adapter.
 *
 * Compiled only with RTCONFIG_ADDONS. It never executes a shell and never
 * accepts a URL/path/command from the browser. All mutations are one fixed
 * operation forwarded to /var/run/addon-manager.sock through libaddonsclient.
 *
 * JSON parsing is isolated in addon-manager/http_adapter.c so this file can
 * use httpd.h (json-c) without colliding with the client's jansson headers.
 */
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "httpd.h"

#include <bcmnvram.h>
#include <dirent.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "addon_http.h"

#define ADDONS_SOCKET "/var/run/addon-manager.sock"
#define ADDONS_STATE_ROOT "/jffs/addons/.manager"
#define ADDONS_MAX_BODY 65536

struct addons_http_context addons_http;

static char *g_response_body;
static size_t g_response_len;
static unsigned char *g_icon_body;
static size_t g_icon_len;
static char *g_log_body;
static int g_get_input_done;

extern int am_valid_addon_id(const char *id);
extern int am_valid_version(const char *v);
extern int am_safe_component(const char *s, size_t max);
extern int am_icon_validate_buf(const unsigned char *buf, size_t len,
                                void *err_unused);

void addons_http_reset(void)
{
    memset(&addons_http, 0, sizeof(addons_http));
    free(g_response_body);
    g_response_body = NULL;
    g_response_len = 0;
    free(g_icon_body);
    g_icon_body = NULL;
    g_icon_len = 0;
    free(g_log_body);
    g_log_body = NULL;
    g_get_input_done = 0;
}

int addons_http_response_status(void)
{
    return addons_http.response_status;
}

/*
 * Some httpd dispatch paths only call handler->input for POST. The GET paths
 * for addons.cgi/addons_icon.cgi/addons_log.cgi need their validation and
 * lazy loads to run before send_headers() so the status is honest. httpd.c
 * calls this narrowly before selecting the response status.
 */
int addons_http_get_preload(const char *file)
{
    const char *base;
    char name[64];
    size_t n;

    if (!file || g_get_input_done)
        return 0;
    base = strrchr(file, '/');
    base = base ? base + 1 : file;
    n = strcspn(base, "?");
    if (n >= sizeof(name))
        return 0;
    memcpy(name, base, n);
    name[n] = '\0';
    return !strcmp(name, "addons.cgi") ||
           !strcmp(name, "addons_icon.cgi") ||
           !strcmp(name, "addons_log.cgi");
}

static const char *status_title(int status)
{
    switch (status) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 413: return "Payload Too Large";
    case 429: return "Too Many Requests";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 503: return "Service Unavailable";
    default: return "Error";
    }
}

void addons_http_apply_status(int *status, char *title, size_t titlelen)
{
    if (!addons_http.response_status)
        return;
    if (status)
        *status = addons_http.response_status;
    if (title && titlelen)
        snprintf(title, titlelen, "%s", status_title(addons_http.response_status));
}

static const char *state_root(void)
{
    const char *v = getenv("ADDON_MANAGER_ROOT");
    return (v && *v) ? v : ADDONS_STATE_ROOT;
}

static const char *manager_socket(void)
{
    const char *v = getenv("ADDON_MANAGER_SOCKET");
    return (v && *v) ? v : ADDONS_SOCKET;
}

static int origin_ok(void)
{
    const char *origin = addons_http.origin;
    const char *site = addons_http.sec_fetch_site;
    const char *p, *hostpart, *end;
    char origin_host[160];
    char request_host[160];
    char *colon;
    size_t len;

    if (site && !strcasecmp(site, "cross-site"))
        return 0;
    if (!origin || !*origin)
        return 1;
    if (strstr(origin, "@"))
        return 0;
    p = strstr(origin, "://");
    if (!p)
        return 0;
    hostpart = p + 3;
    end = strchr(hostpart, '/');
    len = end ? (size_t)(end - hostpart) : strlen(hostpart);
    if (len == 0 || len >= sizeof(origin_host))
        return 0;
    memcpy(origin_host, hostpart, len);
    origin_host[len] = '\0';
    snprintf(request_host, sizeof(request_host), "%s", addons_http.host);
    colon = strrchr(origin_host, ':');
    if (colon && strchr(colon, ']') == NULL)
        *colon = '\0';
    colon = strrchr(request_host, ':');
    if (colon && strchr(colon, ']') == NULL)
        *colon = '\0';
    return !strcasecmp(origin_host, request_host);
}

static int content_type_json(void)
{
    return !strncasecmp(addons_http.content_type, "application/json", 16) &&
           (addons_http.content_type[16] == '\0' ||
            addons_http.content_type[16] == ';' ||
            addons_http.content_type[16] == ' ' ||
            addons_http.content_type[16] == '\t');
}

static int csrf_ok(const char *token)
{
    char secret[ADDON_HTTP_PATH_MAX];
    char *expected;
    int ok;

    (void)secret;
    if (!token || !*token)
        return 0;
    snprintf(secret, sizeof(secret), "%s/httpd-csrf.key", state_root());
    expected = am_csrf_token_for_cookie(secret, addons_http.cookie);
    if (!expected)
        return 0;
    ok = !strcmp(token, expected);
    free(expected);
    return ok;
}

static void set_response(const char *body, int status)
{
    free(g_response_body);
    g_response_body = body ? strdup(body) : NULL;
    g_response_len = g_response_body ? strlen(g_response_body) : 0;
    addons_http.response_status = status;
}

static void send_adapter_error(const char *code, const char *message, int status)
{
    char body[1024];
    snprintf(body, sizeof(body),
             "{\"ok\":false,\"request_id\":\"\",\"error\":{\"code\":\"%s\",\"message\":\"%s\"}}",
             code ? code : "E_INVALID", message ? message : "");
    set_response(body, status);
}

void do_addons_cgi_input(char *path, FILE *stream, int len, char *boundary)
{
    char *body = NULL;
    char *response;
    int status = 500;
    char errbuf[256] = "";

    (void)path;
    (void)boundary;
    if (!strcasecmp(addons_http.method, "GET")) {
        if (g_get_input_done)
            return;
        g_get_input_done = 1;
    }
    addons_http.response_status = 0;
    if (strcasecmp(addons_http.method, "POST") != 0) {
        send_adapter_error("E_INVALID", "addons.cgi accepts POST only", 405);
        return;
    }
    if (!addons_http.is_https) {
        send_adapter_error("E_AUTH", "Mutations require HTTPS", 403);
        return;
    }
    if (!content_type_json()) {
        send_adapter_error("E_INVALID", "Content-Type must be application/json", 400);
        return;
    }
    if (!origin_ok()) {
        send_adapter_error("E_CSRF", "Cross-origin request rejected", 403);
        return;
    }
    if (len <= 0) {
        send_adapter_error("E_INVALID", "Empty body", 400);
        return;
    }
    if (len > ADDONS_MAX_BODY) {
        send_adapter_error("E_INVALID", "Body exceeds 64 KiB", 413);
        return;
    }
    if (!csrf_ok(addons_http.csrf)) {
        send_adapter_error("E_CSRF", "Missing or invalid X-Addons-CSRF", 403);
        return;
    }
    body = malloc((size_t)len + 1);
    if (!body) {
        send_adapter_error("E_IO", "Out of memory", 500);
        return;
    }
    if (fread(body, 1, (size_t)len, stream) != (size_t)len) {
        free(body);
        send_adapter_error("E_INVALID", "Incomplete request body", 400);
        return;
    }
    body[len] = '\0';
    response = am_http_execute(manager_socket(), body, addons_http.is_https,
                               &status, errbuf, sizeof(errbuf));
    free(body);
    if (!response) {
        send_adapter_error("E_UNAVAILABLE", errbuf[0] ? errbuf : "Manager unavailable",
                           status ? status : 503);
        return;
    }
    set_response(response, status);
    free(response);
}

void do_addons_cgi_output(char *path, FILE *stream)
{
    if (!g_response_body && !g_get_input_done)
        do_addons_cgi_input(path, NULL, 0, NULL);
    if (g_response_body && g_response_len)
        fwrite(g_response_body, 1, g_response_len, stream);
}

static void write_text(webs_t wp, const char *text)
{
    if (text)
        websWrite(wp, "%s", text);
    else
        websWrite(wp, "{\"error\":{\"code\":\"E_UNAVAILABLE\",\"message\":\"Add-on manager unavailable\"}}");
}

static int addons_enabled(void)
{
    static const char *const models[] = {
        "GT-BE98", "GT-BE98_PRO", "RT-BE58U", "RT-BE82U", "RT-BE82M", NULL
    };
    const char *v = nvram_get("addons_enable");
    const char *model = nvram_get("productid");
    size_t i;
    if (v && !strcmp(v, "0"))
        return 0;
    /*
     * TODO: keep this allowlist in the SDK/target config once the catalog
     * workstream defines supported model aliases. Unknown models stay
     * read-only rather than exposing mutations on an unverified build.
     */
    if (model && *model) {
        for (i = 0; models[i]; i++)
            if (!strcasecmp(model, models[i]))
                return 1;
        return 0;
    }
    return 1;
}

int ej_addons_state(int eid, webs_t wp, int argc, char_t **argv)
{
    char secret[ADDON_HTTP_PATH_MAX];
    char errbuf[256] = "";
    int status = 500;
    char *text;
    (void)eid;
    (void)argc;
    (void)argv;
    snprintf(secret, sizeof(secret), "%s/httpd-csrf.key", state_root());
    text = am_http_state(manager_socket(), addons_http.cookie, secret,
                         addons_http.is_https, addons_enabled(), &status,
                         errbuf, sizeof(errbuf));
    write_text(wp, text);
    free(text);
    return 0;
}

int ej_addons_catalog(int eid, webs_t wp, int argc, char_t **argv)
{
    char errbuf[256] = "";
    int status = 500;
    const char *id = (argc > 0 && argv[0] && *argv[0]) ? argv[0] : NULL;
    char *text = am_http_read(manager_socket(), "catalog.get", id, &status,
                              errbuf, sizeof(errbuf));
    (void)eid;
    write_text(wp, text);
    free(text);
    return 0;
}

int ej_addons_installed(int eid, webs_t wp, int argc, char_t **argv)
{
    char errbuf[256] = "";
    int status = 500;
    char *text = am_http_read(manager_socket(), "installed.list", NULL, &status,
                              errbuf, sizeof(errbuf));
    (void)eid;
    (void)argc;
    (void)argv;
    write_text(wp, text);
    free(text);
    return 0;
}

int ej_addons_updates(int eid, webs_t wp, int argc, char_t **argv)
{
    char errbuf[256] = "";
    int status = 500;
    char *text = am_http_read(manager_socket(), "updates.list", NULL, &status,
                              errbuf, sizeof(errbuf));
    (void)eid;
    (void)argc;
    (void)argv;
    write_text(wp, text);
    free(text);
    return 0;
}

int ej_addons_job(int eid, webs_t wp, int argc, char_t **argv)
{
    char errbuf[256] = "";
    int status = 500;
    const char *id = (argc > 0 && argv[0] && *argv[0]) ? argv[0] : NULL;
    char *text = am_http_read(manager_socket(), "job.get", id, &status,
                              errbuf, sizeof(errbuf));
    (void)eid;
    write_text(wp, text);
    free(text);
    return 0;
}

int ej_addons_settings(int eid, webs_t wp, int argc, char_t **argv)
{
    char errbuf[256] = "";
    int status = 500;
    char *text = am_http_read(manager_socket(), "settings.get", NULL, &status,
                              errbuf, sizeof(errbuf));
    (void)eid;
    (void)argc;
    (void)argv;
    write_text(wp, text);
    free(text);
    return 0;
}

int ej_addons_entware(int eid, webs_t wp, int argc, char_t **argv)
{
    char errbuf[256] = "";
    int status = 500;
    char *text = am_http_read(manager_socket(), "entware.status", NULL, &status,
                              errbuf, sizeof(errbuf));
    (void)eid;
    (void)argc;
    (void)argv;
    write_text(wp, text);
    free(text);
    return 0;
}

int ej_addons_raw(int eid, webs_t wp, int argc, char_t **argv)
{
    char errbuf[256] = "";
    int status = 500;
    char *text = am_http_read(manager_socket(), "raw.list", NULL, &status,
                              errbuf, sizeof(errbuf));
    (void)eid;
    (void)argc;
    (void)argv;
    write_text(wp, text);
    free(text);
    return 0;
}

int ej_addons_detail(int eid, webs_t wp, int argc, char_t **argv)
{
    char errbuf[256] = "";
    int status = 500;
    const char *id = (argc > 0 && argv[0] && *argv[0]) ? argv[0] : NULL;
    char *text = am_http_read(manager_socket(), "installed.detail", id, &status,
                              errbuf, sizeof(errbuf));
    (void)eid;
    write_text(wp, text);
    free(text);
    return 0;
}

/* Icon/log input callbacks run before headers, so 404/500 is honest. */
void do_addons_icon_input(char *path, FILE *stream, int len, char *boundary)
{
    const char *id = get_cgi("id");
    const char *version = get_cgi("v");
    char errbuf[256] = "";
    char iconpath[ADDON_HTTP_PATH_MAX];
    char *sha;
    int status = 404;
    (void)path;
    (void)stream;
    (void)len;
    (void)boundary;
    if (!strcasecmp(addons_http.method, "GET")) {
        if (g_get_input_done)
            return;
        g_get_input_done = 1;
    }
    addons_http.response_status = 0;
    if (!am_valid_addon_id(id) || (version && !am_valid_version(version))) {
        addons_http.response_status = 404;
        return;
    }
    sha = am_http_icon_sha(manager_socket(), id, version, &status,
                           errbuf, sizeof(errbuf));
    if (!sha) {
        addons_http.response_status = status ? status : 404;
        return;
    }
    snprintf(iconpath, sizeof(iconpath), "%s/cache/icons/%s.png", state_root(), sha);
    free(sha);
    {
        char *data = NULL;
        size_t datalen = 0;
        if (am_read_file(iconpath, &data, &datalen, 65536) != 0) {
            addons_http.response_status = 404;
            return;
        }
        if (am_icon_validate_buf((const unsigned char *)data, datalen, NULL) != 0) {
            free(data);
            addons_http.response_status = 404;
            return;
        }
        g_icon_body = (unsigned char *)data;
        g_icon_len = datalen;
    }
    addons_http.response_status = 200;
}

void do_addons_icon_output(char *path, FILE *stream)
{
    if (!g_icon_body && !g_icon_len && !g_get_input_done)
        do_addons_icon_input(path, NULL, 0, NULL);
    if (g_icon_body && g_icon_len)
        fwrite(g_icon_body, 1, g_icon_len, stream);
}

void do_addons_log_input(char *path, FILE *stream, int len, char *boundary)
{
    const char *job = get_cgi("job");
    const char *diagnostics = get_cgi("diagnostics");
    char errbuf[256] = "";
    int status = 404;
    (void)path;
    (void)stream;
    (void)len;
    (void)boundary;
    if (!strcasecmp(addons_http.method, "GET")) {
        if (g_get_input_done)
            return;
        g_get_input_done = 1;
    }
    addons_http.response_status = 0;
    if (diagnostics && *diagnostics) {
        char dirpath[ADDON_HTTP_PATH_MAX];
        char best[ADDON_HTTP_PATH_MAX] = "";
        char *data = NULL;
        size_t datalen = 0;
        DIR *dir;
        struct dirent *entry;
        time_t best_time = 0;
        snprintf(dirpath, sizeof(dirpath), "%s/diagnostics", state_root());
        dir = opendir(dirpath);
        if (dir) {
            while ((entry = readdir(dir)) != NULL) {
                char candidate[ADDON_HTTP_PATH_MAX];
                struct stat st;
                size_t n = strlen(entry->d_name);
                if (entry->d_name[0] == '.' || n < 5 ||
                    strcmp(entry->d_name + n - 5, ".json"))
                    continue;
                snprintf(candidate, sizeof(candidate), "%s/%s", dirpath,
                         entry->d_name);
                if (stat(candidate, &st) == 0 && S_ISREG(st.st_mode) &&
                    st.st_mtime >= best_time) {
                    best_time = st.st_mtime;
                    snprintf(best, sizeof(best), "%s", candidate);
                }
            }
            closedir(dir);
        }
        if (best[0] && am_read_file(best, &data, &datalen, 10 * 1024 * 1024) == 0) {
            g_log_body = data;
            addons_http.response_status = 200;
        } else {
            addons_http.response_status = 404;
        }
        return;
    }
    if (!job || !am_safe_component(job, 96)) {
        addons_http.response_status = 404;
        return;
    }
    g_log_body = am_http_job_log(manager_socket(), job, &status, errbuf,
                                 sizeof(errbuf));
    addons_http.response_status = g_log_body ? 200 : (status ? status : 404);
}

void do_addons_log_output(char *path, FILE *stream)
{
    if (!g_log_body && !g_get_input_done)
        do_addons_log_input(path, NULL, 0, NULL);
    if (g_log_body)
        fwrite(g_log_body, 1, strlen(g_log_body), stream);
}
