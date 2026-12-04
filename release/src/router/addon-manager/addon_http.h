/*
 * Small string/JSON bridge between httpd (json-c) and the add-on client
 * library (jansson). web_addons.c includes only this header, so the two JSON
 * libraries never meet in one translation unit.
 */
#ifndef ADDON_HTTP_H
#define ADDON_HTTP_H

#include <stddef.h>

#define ADDON_HTTP_MAX 65536
#define ADDON_HTTP_PATH_MAX 1024

int am_read_file(const char *path, char **buf, size_t *len, size_t max);
char *am_csrf_token_for_cookie(const char *secret_path, const char *cookie);
/*
 * Execute one validated addons.cgi request. request_json is the browser JSON;
 * the helper enforces the fixed op/allowlist contract. Returns a malloc'd
 * response envelope or NULL with errbuf filled. *http_status is the status the
 * adapter must select before headers are sent.
 */
char *am_http_execute(const char *socket_path, const char *request_json,
                      int https, int *http_status,
                      char *errbuf, size_t errlen);

/* Read hooks return the data object (or {"error":...}) as a malloc'd string. */
char *am_http_state(const char *socket_path, const char *cookie,
                    const char *secret_path, int https, int enabled,
                    int *http_status, char *errbuf, size_t errlen);
char *am_http_read(const char *socket_path, const char *op, const char *id,
                   int *http_status, char *errbuf, size_t errlen);

/* Icon lookup returns the verified cache sha256, or NULL. */
char *am_http_icon_sha(const char *socket_path, const char *id,
                       const char *version, int *http_status,
                       char *errbuf, size_t errlen);

/* Job log returns a sanitized newline-separated tail, or NULL. */
char *am_http_job_log(const char *socket_path, const char *job,
                      int *http_status, char *errbuf, size_t errlen);

#endif /* ADDON_HTTP_H */
