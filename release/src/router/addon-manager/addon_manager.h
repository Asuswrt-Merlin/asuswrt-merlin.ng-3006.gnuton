/*
 * Add-on manager shared definitions.
 *
 * This component is built for the router and for the host test harness.
 * Host builds define ADDON_HOST_TEST and use only POSIX + libjansson,
 * libcrypto and zlib.  Router-only paths are selected at runtime.
 */
#ifndef ADDON_MANAGER_H
#define ADDON_MANAGER_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <sys/types.h>
#include <sys/stat.h>
#include <stddef.h>
#include <stdio.h>
#include <time.h>
#include <jansson.h>

#define AM_VERSION "1.0.0"
#define AM_API_VERSION 1
#define AM_FW_LINE "3006"

#define AM_MAX_REQUEST 65536
#define AM_MAX_INDEX (4u * 1024u * 1024u)
#define AM_MAX_ARTIFACT (512ull * 1024ull * 1024ull)
#define AM_MAX_PATH 1024
#define AM_MAX_ID 64
#define AM_MAX_VERSION 40
#define AM_QUEUE_MAX 8
#define AM_MAX_JOBS_KEPT 128

/* Stable error codes from docs/addons/api-contract.md and the design. */
#define E_INVALID          "E_INVALID"
#define E_NOT_FOUND        "E_NOT_FOUND"
#define E_AUTH             "E_AUTH"
#define E_CSRF             "E_CSRF"
#define E_RATE_LIMIT       "E_RATE_LIMIT"
#define E_TIMEOUT          "E_TIMEOUT"
#define E_BUSY             "E_BUSY"
#define E_UNAVAILABLE      "E_UNAVAILABLE"
#define E_UNSUPPORTED      "E_UNSUPPORTED"
#define E_INCOMPATIBLE     "E_INCOMPATIBLE"
#define E_NO_ENTWARE       "E_NO_ENTWARE"
#define E_STORAGE          "E_STORAGE"
#define E_STORAGE_OFFLINE  "E_STORAGE_OFFLINE"
#define E_JFFS             "E_JFFS"
#define E_DISK_FULL        "E_DISK_FULL"
#define E_CLOCK            "E_CLOCK"
#define E_IO               "E_IO"
#define E_KEY              "E_KEY"
#define E_STATE_CORRUPT    "E_STATE_CORRUPT"
#define E_SIGNATURE        "E_SIGNATURE"
#define E_HASH             "E_HASH"
#define E_INDEX_EXPIRED    "E_INDEX_EXPIRED"
#define E_INDEX_ROLLBACK   "E_INDEX_ROLLBACK"
#define E_REVOKED          "E_REVOKED"
#define E_DEPENDENCY       "E_DEPENDENCY"
#define E_CONFLICT         "E_CONFLICT"
#define E_PERMISSION       "E_PERMISSION"
#define E_DNS_APPLY        "E_DNS_APPLY"
#define E_SERVICE_FAILED   "E_SERVICE_FAILED"
#define E_ROLLBACK_FAILED  "E_ROLLBACK_FAILED"
#define E_INTERRUPTED      "E_INTERRUPTED"

typedef struct am_error {
    int set;
    char code[32];
    char message[512];
} am_error;

void am_error_set(am_error *err, const char *code, const char *fmt, ...);
void am_error_clear(am_error *err);

typedef struct am_settings {
    char line[8];                /* 3006 */
    char channel[8];             /* stable|beta */
    char auto_update[16];        /* off|security|all */
    int advanced;
    int allow_wan_exposure;
    int safe_mode;
    int refresh_hours;
    char trusted_key_dir[AM_MAX_PATH];
    char storage_root[AM_MAX_PATH];
    char opkg_status[AM_MAX_PATH];
    char opkg_lock[AM_MAX_PATH];
    char opkg_bin[AM_MAX_PATH];
    char iptables_bin[AM_MAX_PATH];
    char ip6tables_bin[AM_MAX_PATH];
    char dnsmasq_bin[AM_MAX_PATH];
    char dnsmasq_conf[AM_MAX_PATH];
    char dns_include_dir[AM_MAX_PATH];
    int dry_run;                 /* test/troubleshooting: never exec */
} am_settings;

typedef struct am_ctx {
    char state_root[AM_MAX_PATH];
    char storage_root[AM_MAX_PATH];
    char socket_path[AM_MAX_PATH];
    char line[8];
    char server_secret_path[AM_MAX_PATH];
    am_settings settings;
    time_t started;
    int host_test;
    int host_uid;
} am_ctx;

/* util.c */
int am_ctx_init(am_ctx *ctx, const char *state_root, const char *storage_root,
                const char *socket_path, int host_test);
int am_mkdir_p(const char *path, mode_t mode);
int am_mkdir_p_at(int basefd, const char *rel, mode_t mode);
int am_write_file(const char *path, const void *buf, size_t len, mode_t mode);
int am_write_file_atomic(const char *path, const void *buf, size_t len, mode_t mode);
int am_read_file(const char *path, char **buf, size_t *len, size_t max);
int am_read_fd_all(int fd, char **buf, size_t *len, size_t max);
int am_fsync_dir(const char *path);
int am_rm_rf(const char *path);
int am_unlink_if_exists(const char *path);
int am_copy_file(const char *src, const char *dst, mode_t mode);
int am_path_exists(const char *path);
int am_is_dir(const char *path);
int am_safe_component(const char *s, size_t max);
int am_valid_addon_id(const char *id);
int am_valid_version(const char *v);
int am_valid_hex64(const char *s);
int am_valid_key_id(const char *s);
int am_hex_encode(const unsigned char *in, size_t len, char *out, size_t outlen);
int am_sha256_buf(const void *buf, size_t len, unsigned char out[32]);
int am_sha256_file(const char *path, unsigned char out[32], unsigned long long *size,
                   am_error *err);
int am_sha256_fd(int fd, unsigned char out[32], unsigned long long *size);
void am_sha256_hex(const unsigned char in[32], char out[65]);
int am_random_bytes(unsigned char *buf, size_t len);
void am_now_iso(char *out, size_t outlen);
int am_parse_iso(const char *s, time_t *out);
int am_sleep_ms(int ms);
long long am_now_ms(void);
char *am_trim(char *s);
int am_json_has_only(json_t *obj, const char *const *keys);
const char *am_json_str(json_t *obj, const char *key);
int am_json_bool_default(json_t *obj, const char *key, int def);
long long am_json_int_default(json_t *obj, const char *key, long long def);

/* verify.c (canonical JSON, hashes, Ed25519) */
int am_canonical_json(json_t *value, char **out, size_t *outlen, am_error *err);
int am_json_sha256_hex(json_t *value, char out[65], am_error *err);
int am_ed25519_verify_raw(const unsigned char pub[32],
                          const unsigned char *msg, size_t msglen,
                          const unsigned char *sig, size_t siglen);
int am_base64_decode(const char *in, unsigned char **out, size_t *outlen);
char *am_base64_encode(const unsigned char *in, size_t len);
int am_canonical_remove_checksums(json_t *value);
int am_json_checksum(json_t *value, char out[65], am_error *err);
int am_signature_domain_ok(json_t *doc, const char *domain, am_error *err);
int am_icon_validate_buf(const unsigned char *buf, size_t len, am_error *err);

/* state.c */
int am_state_ensure(am_ctx *ctx);
int am_state_checked_write(const char *path, json_t *value, mode_t mode, am_error *err);
json_t *am_state_checked_read(const char *path, am_error *err);
json_t *am_state_load(am_ctx *ctx, am_error *err);
int am_state_save(am_ctx *ctx, json_t *state, am_error *err);
json_t *am_settings_doc(am_ctx *ctx);
void am_settings_from_doc(am_ctx *ctx, json_t *doc);
int am_settings_set(am_ctx *ctx, json_t *req, am_error *err);
json_t *am_serial_load(am_ctx *ctx, const char *line, const char *channel);
int am_serial_save(am_ctx *ctx, const char *line, const char *channel, json_t *doc);
char *am_serial_path(am_ctx *ctx, const char *line, const char *channel);
char *am_catalog_path(am_ctx *ctx, const char *line, const char *channel);
char *am_installed_path(am_ctx *ctx, const char *id);
char *am_manifest_path(am_ctx *ctx, const char *id);
json_t *am_installed_load(am_ctx *ctx, const char *id, am_error *err);
int am_installed_save(am_ctx *ctx, const char *id, json_t *doc, am_error *err);
int am_installed_remove(am_ctx *ctx, const char *id, am_error *err);
json_t *am_installed_list(am_ctx *ctx);
int am_storage_mount_ready(am_ctx *ctx, char *why, size_t whylen);
int am_storage_ready(am_ctx *ctx, char *why, size_t whylen);

/* index.c */
typedef struct am_catalog {
    json_t *doc;
    char line[8];
    char channel[8];
    long long serial;
    char generated[32];
    int stale;
} am_catalog;

int am_index_verify_bytes(am_ctx *ctx, const char *line, const char *channel,
                          const char *data, size_t len, json_t **out, am_error *err);
int am_index_verify_file(am_ctx *ctx, const char *line, const char *channel,
                         const char *path, json_t **out, am_error *err);
int am_index_check_serial(am_ctx *ctx, json_t *doc, am_error *err);
int am_catalog_store(am_ctx *ctx, json_t *doc, am_error *err);
json_t *am_catalog_load(am_ctx *ctx, const char *line, const char *channel, am_error *err);
json_t *am_catalog_summary(am_ctx *ctx, am_error *err);
json_t *am_catalog_detail(am_ctx *ctx, const char *id, const char *version,
                          am_error *err);
json_t *am_catalog_addon_summary(am_ctx *ctx, json_t *catalog, am_error *err);
json_t *am_catalog_find_addon(json_t *catalog, const char *id);
json_t *am_catalog_find_version(json_t *addon, const char *version);
int am_catalog_refresh(am_ctx *ctx, json_t *request, am_error *err);
int am_index_validate_addons(am_ctx *ctx, json_t *doc, am_error *err);
int am_version_compatible(am_ctx *ctx, json_t *ver, char *why, size_t whylen);
int am_key_lookup_public(am_ctx *ctx, const char *key_id, unsigned char pub[32]);
int am_key_lookup_public_role(am_ctx *ctx, const char *key_id,
                              const char *role, unsigned char pub[32]);

/* archive.c */
typedef struct am_extract_result {
    unsigned long long bytes;
    unsigned int files;
    unsigned int dirs;
    unsigned int symlinks;
} am_extract_result;
int am_tar_extract_gz(am_ctx *ctx, const char *src, const char *dst,
                      am_extract_result *res, am_error *err);
int am_tar_check_name(const char *name, char *norm, size_t normlen, am_error *err);

/* manifest.c */
json_t *am_manifest_build(const char *root, const char *id, const char *version,
                          am_error *err);
int am_manifest_write(am_ctx *ctx, const char *id, json_t *manifest, am_error *err);
json_t *am_manifest_load(am_ctx *ctx, const char *id, am_error *err);
int am_manifest_verify(const char *root, json_t *manifest, am_error *err);
int am_manifest_hash(json_t *manifest, char out[65], am_error *err);

/* journal.c / job.c */
json_t *am_job_create(am_ctx *ctx, const char *op, json_t *request,
                      am_error *err);
json_t *am_job_load(am_ctx *ctx, const char *id, am_error *err);
int am_job_save(am_ctx *ctx, json_t *job, am_error *err);
int am_job_update(am_ctx *ctx, const char *id, const char *state,
                  const char *step, double progress, int cancel_safe,
                  const char *error_code, const char *error_msg, am_error *err);
json_t *am_job_list(am_ctx *ctx, int max);
int am_job_cancel(am_ctx *ctx, const char *id, am_error *err);
json_t *am_job_find_idempotent(am_ctx *ctx, json_t *request);
int am_job_recover(am_ctx *ctx, am_error *err);
int am_job_process_next(am_ctx *ctx);
int am_job_active(json_t *job);

/* api.c */
json_t *am_api_execute(am_ctx *ctx, json_t *request, am_error *err);
json_t *am_api_status(am_ctx *ctx, am_error *err);
json_t *am_api_installed(am_ctx *ctx, am_error *err);
json_t *am_api_updates(am_ctx *ctx, am_error *err);
json_t *am_api_job(am_ctx *ctx, const char *id, am_error *err);
int am_operation_run_job(am_ctx *ctx, json_t *job, am_error *err);

/* lifecycle helpers (api.c) */
int am_lifecycle_install(am_ctx *ctx, json_t *job, am_error *err);
int am_lifecycle_update(am_ctx *ctx, json_t *job, am_error *err);
int am_lifecycle_remove(am_ctx *ctx, json_t *job, am_error *err);
int am_lifecycle_rollback(am_ctx *ctx, json_t *job, am_error *err);

/* service.c */
json_t *am_service_state(am_ctx *ctx, const char *id);
int am_service_start(am_ctx *ctx, const char *id, int from_autostart, am_error *err);
int am_service_stop(am_ctx *ctx, const char *id, am_error *err);
int am_service_restart(am_ctx *ctx, const char *id, am_error *err);
int am_service_tick(am_ctx *ctx);
void am_service_shutdown(am_ctx *ctx);
int am_service_health_check(am_ctx *ctx, json_t *health, am_error *err);
int am_service_write_pidfile(am_ctx *ctx, const char *id, pid_t pid, am_error *err);

/* opkg.c */
int am_opkg_check_trust(am_ctx *ctx, am_error *err);
int am_opkg_lock(am_ctx *ctx, int *fd, am_error *err);
void am_opkg_unlock(int fd);
int am_opkg_install_local(am_ctx *ctx, const char *ipk, am_error *err);
int am_opkg_remove(am_ctx *ctx, const char *package, am_error *err);
int am_opkg_status_ownership_check(const char *path, char *why, size_t whylen);
int am_opkg_command(am_ctx *ctx, char *const argv[], am_error *err);
json_t *am_opkg_status_packages(am_ctx *ctx, am_error *err);
json_t *am_opkg_find_package(am_ctx *ctx, const char *name, am_error *err);
int am_opkg_reverse_dep_check(am_ctx *ctx, const char *name, am_error *err);
int am_ipk_file_list(am_ctx *ctx, const char *ipk, json_t **files, am_error *err);
int am_ipk_has_init_scripts(am_ctx *ctx, const char *ipk, am_error *err);
int am_opkg_external_manage(am_ctx *ctx, const char *name, am_error *err);
int am_opkg_external_unmanage(am_ctx *ctx, const char *name, am_error *err);
json_t *am_opkg_external_list(am_ctx *ctx);

/* firewall.c */
int am_firewall_apply(am_ctx *ctx, const char *id, json_t *firewall,
                      int step_up_ok, am_error *err);
int am_firewall_remove(am_ctx *ctx, const char *id, am_error *err);

/* dns.c */
int am_dns_apply(am_ctx *ctx, const char *id, json_t *dns, am_error *err);
int am_dns_remove(am_ctx *ctx, const char *id, am_error *err);

/* audit.c */
int am_audit(am_ctx *ctx, const char *event, json_t *detail);
int am_audit_rotate(am_ctx *ctx);

/* reauth.c */
char *am_reauth_issue(am_ctx *ctx, const char *password, const char *scope,
                      int *ttl_out, am_error *err);
int am_reauth_verify(am_ctx *ctx, const char *token, const char *scope,
                     am_error *err);

/* revocation.c */
int am_revocations_verify_bytes(am_ctx *ctx, const char *line,
                                const char *channel, const char *data,
                                size_t len, json_t **out, am_error *err);
int am_revocations_store(am_ctx *ctx, json_t *doc, am_error *err);
json_t *am_revocations_load(am_ctx *ctx, const char *line, const char *channel,
                            am_error *err);
int am_revocations_refresh(am_ctx *ctx, const char *line, const char *channel,
                           am_error *err);
typedef enum {
    AM_REVOCATION_FLAG = 0,
    AM_REVOCATION_INSTALL,
    AM_REVOCATION_UPDATE,
    AM_REVOCATION_START
} am_revocation_context;

int am_revocation_check_for(am_ctx *ctx, const char *id, const char *version,
                            am_revocation_context context, char *why,
                            size_t whylen, am_error *err);
int am_revocation_check(am_ctx *ctx, const char *id, const char *version,
                        char *why, size_t whylen, am_error *err);

/* hooks.c */
int am_hook_run(am_ctx *ctx, const char *release_root, json_t *hook,
                uid_t uid, am_error *err);

/* net.c */
int am_http_get_to_file(am_ctx *ctx, const char *url, const char *dst,
                        size_t max, am_error *err);

/* client.c / addon-manager CLI */
json_t *am_client_request(const char *socket_path, json_t *request, am_error *err);
int am_client_write_request(int fd, json_t *request, am_error *err);
json_t *am_client_read_response(int fd, am_error *err);
char *am_csrf_token_for_cookie(const char *secret_path, const char *cookie);

/* daemon.c */
int am_daemon_run(am_ctx *ctx);
int am_handle_connection(am_ctx *ctx, int fd);
int am_peer_is_root(int fd);

#endif /* ADDON_MANAGER_H */
