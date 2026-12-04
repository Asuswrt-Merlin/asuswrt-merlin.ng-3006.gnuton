#include "addon_manager.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

static char *pid_path(am_ctx *ctx, const char *id)
{
    char path[AM_MAX_PATH];
    if (!am_valid_addon_id(id))
        return NULL;
    snprintf(path, sizeof(path), "%s/run/%s.pid", ctx->storage_root, id);
    return strdup(path);
}

static char *release_path(am_ctx *ctx, const char *id, const char *version)
{
    char path[AM_MAX_PATH];
    if (!am_valid_addon_id(id) || !am_valid_version(version))
        return NULL;
    snprintf(path, sizeof(path), "%s/releases/%s/%s", ctx->storage_root, id, version);
    return strdup(path);
}

static char *archived_manifest_path(am_ctx *ctx, const char *id, const char *version)
{
    char path[AM_MAX_PATH];
    char dir[AM_MAX_PATH];
    if (!am_valid_addon_id(id) || !am_valid_version(version))
        return NULL;
    snprintf(dir, sizeof(dir), "%s/manifests", ctx->state_root);
    am_mkdir_p(dir, 0700);
    snprintf(path, sizeof(path), "%s/%s-%s.json", dir, id, version);
    return strdup(path);
}

static pid_t read_pidfile(am_ctx *ctx, const char *id);
static int process_alive(pid_t pid);

int am_service_write_pidfile(am_ctx *ctx, const char *id, pid_t pid, am_error *err)
{
    char *path = pid_path(ctx, id);
    char buf[64];
    unsigned long long start = 0;
    int rc;
    char statpath[64];
    FILE *fp;
    if (!path) {
        am_error_set(err, E_INVALID, "Invalid add-on id");
        return -1;
    }
    snprintf(statpath, sizeof(statpath), "/proc/%ld/stat", (long)pid);
    fp = fopen(statpath, "r");
    if (fp) {
        char line[1024];
        if (fgets(line, sizeof(line), fp)) {
            char *p = strrchr(line, ')');
            if (p) {
                char *tok, *save = NULL;
                int field = 3;
                p++;
                tok = strtok_r(p, " ", &save);
                while (tok) {
                    if (field == 22) {
                        start = strtoull(tok, NULL, 10);
                        break;
                    }
                    field++;
                    tok = strtok_r(NULL, " ", &save);
                }
            }
        }
        fclose(fp);
    }
    snprintf(buf, sizeof(buf), "%ld %llu\n", (long)pid, start);
    rc = am_write_file_atomic(path, buf, strlen(buf), 0644);
    free(path);
    if (rc != 0)
        am_error_set(err, E_IO, "Cannot write service PID file");
    return rc;
}

static unsigned long long proc_starttime(pid_t pid)
{
    char path[64], line[1024];
    FILE *fp;
    unsigned long long start = 0;
    snprintf(path, sizeof(path), "/proc/%ld/stat", (long)pid);
    fp = fopen(path, "r");
    if (!fp)
        return 0;
    if (fgets(line, sizeof(line), fp)) {
        char *p = strrchr(line, ')');
        if (p) {
            char *tok, *save = NULL;
            int field = 3;
            p++;
            tok = strtok_r(p, " ", &save);
            while (tok) {
                if (field == 22) {
                    start = strtoull(tok, NULL, 10);
                    break;
                }
                field++;
                tok = strtok_r(NULL, " ", &save);
            }
        }
    }
    fclose(fp);
    return start;
}

static pid_t read_pidfile(am_ctx *ctx, const char *id)
{
    char *path = pid_path(ctx, id);
    char *buf = NULL;
    size_t len = 0;
    pid_t pid = 0;
    unsigned long long stored = 0;
    long pid_long = 0;
    if (!path)
        return 0;
    if (am_read_file(path, &buf, &len, 64) == 0) {
        if (sscanf(buf, "%ld %llu", &pid_long, &stored) >= 1 && pid_long > 0) {
            pid = (pid_t)pid_long;
            if (!process_alive(pid) || !stored ||
                stored != proc_starttime(pid))
                pid = 0;
        }
        free(buf);
    }
    free(path);
    return pid;
}

static int process_alive(pid_t pid)
{
    if (pid <= 0)
        return 0;
    if (kill(pid, 0) == 0)
        return 1;
    return errno == EPERM;
}

static int manifest_for_release(am_ctx *ctx, const char *id, const char *version,
                                json_t **out, am_error *err)
{
    char *apath = archived_manifest_path(ctx, id, version);
    char *current = am_manifest_path(ctx, id);
    json_t *doc = NULL;

    if (!apath || !current) {
        free(apath);
        free(current);
        am_error_set(err, E_INVALID, "Invalid manifest identity");
        return -1;
    }
    doc = am_state_checked_read(apath, err);
    if (!doc) {
        am_error_clear(err);
        doc = am_state_checked_read(current, err);
    }
    free(apath);
    free(current);
    if (!doc)
        return -1;
    if (am_json_str(doc, "version") &&
        strcmp(am_json_str(doc, "version"), version)) {
        json_decref(doc);
        am_error_set(err, E_HASH, "Manifest version does not match release");
        return -1;
    }
    *out = doc;
    return 0;
}

static int expand_placeholders(const char *in, const char *release,
                               const char *data, const char *config,
                               json_t *config_values, char *out, size_t outlen)
{
    size_t used = 0;
    const char *p = in;

    while (*p) {
        const char *start = strstr(p, "{{");
        const char *end;
        size_t chunk;
        if (!start) {
            chunk = strlen(p);
            if (used + chunk + 1 > outlen)
                return -1;
            memcpy(out + used, p, chunk);
            used += chunk;
            break;
        }
        chunk = (size_t)(start - p);
        if (used + chunk + 1 > outlen)
            return -1;
        memcpy(out + used, p, chunk);
        used += chunk;
        end = strstr(start, "}}");
        if (!end)
            return -1;
        if (!strncmp(start, "{{release}}", 11)) {
            chunk = strlen(release);
            if (used + chunk + 1 > outlen)
                return -1;
            memcpy(out + used, release, chunk);
            used += chunk;
        } else if (!strncmp(start, "{{data}}", 8)) {
            chunk = strlen(data);
            if (used + chunk + 1 > outlen)
                return -1;
            memcpy(out + used, data, chunk);
            used += chunk;
        } else if (!strncmp(start, "{{config}}", 10)) {
            chunk = strlen(config);
            if (used + chunk + 1 > outlen)
                return -1;
            memcpy(out + used, config, chunk);
            used += chunk;
        } else if (!strncmp(start, "{{port:", 7)) {
            char name[64];
            size_t n = (size_t)(end - (start + 7));
            json_t *v;
            char value[32];
            if (n == 0 || n >= sizeof(name))
                return -1;
            memcpy(name, start + 7, n);
            name[n] = '\0';
            v = config_values ? json_object_get(config_values, name) : NULL;
            if (json_is_integer(v))
                snprintf(value, sizeof(value), "%lld", (long long)json_integer_value(v));
            else
                return -1;
            chunk = strlen(value);
            if (used + chunk + 1 > outlen)
                return -1;
            memcpy(out + used, value, chunk);
            used += chunk;
        } else {
            return -1;
        }
        p = end + 2;
    }
    out[used] = '\0';
    return 0;
}

static int uid_for_id(const char *id)
{
    unsigned char raw[32];
    uint32_t v;
    am_sha256_buf(id, strlen(id), raw);
    memcpy(&v, raw, sizeof(v));
    return 10000 + (int)(v % 50000);
}

static int chown_tree(const char *path, uid_t uid, gid_t gid)
{
    struct stat st;
    DIR *dir;
    struct dirent *de;

    if (lstat(path, &st) != 0)
        return -1;
    if (S_ISLNK(st.st_mode)) {
        lchown(path, uid, gid);
        return 0;
    }
    if (chown(path, uid, gid) != 0)
        return -1;
    if (!S_ISDIR(st.st_mode))
        return 0;
    dir = opendir(path);
    if (!dir)
        return -1;
    while ((de = readdir(dir)) != NULL) {
        char child[AM_MAX_PATH];
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        if (snprintf(child, sizeof(child), "%s/%s", path, de->d_name) >=
            (int)sizeof(child))
            continue;
        chown_tree(child, uid, gid);
    }
    closedir(dir);
    return 0;
}

static int spawn_service(am_ctx *ctx, json_t *installed, int *pidout,
                         am_error *err)
{
    const char *id = am_json_str(installed, "id");
    const char *version = am_json_str(installed, "version");
    json_t *service = json_object_get(installed, "service");
    const char *exec_rel;
    const char *user;
    const char *type;
    char *release = release_path(ctx, id, version);
    char data[AM_MAX_PATH], config[AM_MAX_PATH];
    char exec_path[AM_MAX_PATH];
    char **argv = NULL;
    char **envp = NULL;
    size_t argc = 1, envc = 3, i;
    json_t *args, *env;
    pid_t pid;
    int uid;

    if (!release || !service) {
        free(release);
        am_error_set(err, E_INVALID, "Installed record has no service");
        return -1;
    }
    exec_rel = am_json_str(service, "exec");
    user = am_json_str(service, "user");
    type = am_json_str(service, "type");
    if (!exec_rel || !user || !type) {
        free(release);
        am_error_set(err, E_INVALID, "Service definition is incomplete");
        return -1;
    }
    snprintf(data, sizeof(data), "%s/data/%s", ctx->storage_root, id);
    snprintf(config, sizeof(config), "%s/config", data);
    am_mkdir_p(data, 0750);
    am_mkdir_p(config, 0750);
    if (!strcmp(user, "addon")) {
        uid = uid_for_id(id);
        if (chown_tree(data, (uid_t)uid, (gid_t)uid) != 0) {
            free(release);
            am_error_set(err, E_PERMISSION,
                         "Cannot give the service ownership of its data directory");
            return -1;
        }
    }
    if (strstr(exec_rel, "{{")) {
        free(release);
        am_error_set(err, E_INVALID, "Service exec may not contain placeholders");
        return -1;
    }
    snprintf(exec_path, sizeof(exec_path), "%s/%s", release, exec_rel);
    args = json_object_get(service, "args");
    argc = 1;
    if (json_is_array(args))
        argc += json_array_size(args);
    argv = calloc(argc + 1, sizeof(*argv));
    if (!argv) {
        free(release);
        am_error_set(err, E_IO, "Out of memory");
        return -1;
    }
    argv[0] = strdup(exec_path);
    for (i = 0; json_is_array(args) && i < json_array_size(args); i++) {
        const char *a = json_string_value(json_array_get(args, i));
        char tmp[2048];
        if (!a || expand_placeholders(a, release, data, config,
                                      json_object_get(installed, "config"),
                                      tmp, sizeof(tmp)) != 0) {
            am_error_set(err, E_INVALID, "Service argument placeholder invalid");
            goto fail;
        }
        argv[i + 1] = strdup(tmp);
    }
    env = json_object_get(service, "env");
    envc = 4;
    if (json_is_object(env))
        envc += json_object_size(env);
    envp = calloc(envc + 1, sizeof(*envp));
    if (!envp) {
        am_error_set(err, E_IO, "Out of memory");
        goto fail;
    }
    envp[0] = strdup("PATH=/usr/sbin:/usr/bin:/sbin:/bin");
    {
        char tmp[AM_MAX_PATH + 16];
        snprintf(tmp, sizeof(tmp), "HOME=%s", data);
        envp[1] = strdup(tmp);
        snprintf(tmp, sizeof(tmp), "TMPDIR=%s/tmp", data);
        envp[2] = strdup(tmp);
        snprintf(tmp, sizeof(tmp), "ADDON_DATA=%s", data);
        envp[3] = strdup(tmp);
        envc = 4;
    }
    if (json_is_object(env)) {
        const char *key;
        json_t *value;
        json_object_foreach(env, key, value) {
            char tmp[2048];
            char entry[4096];
            const char *v = json_string_value(value);
            if (!v || expand_placeholders(v, release, data, config,
                                          json_object_get(installed, "config"),
                                          tmp, sizeof(tmp)) != 0) {
                am_error_set(err, E_INVALID, "Service env placeholder invalid");
                goto fail;
            }
            snprintf(entry, sizeof(entry), "%s=%s", key, tmp);
            envp[envc++] = strdup(entry);
        }
    }
    envp[envc] = NULL;
    uid = uid_for_id(id);
    if (ctx->settings.dry_run) {
        *pidout = -1;
        goto success;
    }
    pid = fork();
    if (pid < 0) {
        am_error_set(err, E_IO, "Cannot fork service: %s", strerror(errno));
        goto fail;
    }
    if (pid == 0) {
        struct rlimit rl;
        if (chdir(release) != 0)
            _exit(126);
#ifdef __linux__
        prctl(PR_SET_PDEATHSIG, SIGTERM, 0, 0, 0);
        prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
#endif
        if (!strcmp(user, "addon")) {
            if (setgroups(0, NULL) != 0 || setgid((gid_t)uid) != 0 ||
                setuid((uid_t)uid) != 0)
                _exit(126);
        }
        rl.rlim_cur = rl.rlim_max = 1024;
        setrlimit(RLIMIT_NOFILE, &rl);
        rl.rlim_cur = rl.rlim_max = 256;
        setrlimit(RLIMIT_NPROC, &rl);
        umask(027);
        execve(exec_path, argv, envp);
        _exit(127);
    }
    if (am_service_write_pidfile(ctx, id, pid, err) != 0) {
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        goto fail;
    }
    *pidout = (int)pid;
success:
    for (i = 0; argv && argv[i]; i++)
        free(argv[i]);
    free(argv);
    for (i = 0; envp && envp[i]; i++)
        free(envp[i]);
    free(envp);
    free(release);
    return 0;
fail:
    for (i = 0; argv && argv[i]; i++)
        free(argv[i]);
    free(argv);
    for (i = 0; envp && envp[i]; i++)
        free(envp[i]);
    free(envp);
    free(release);
    return -1;
}

static int tcp_connect_check(const char *host, int port, int timeout_ms)
{
    struct addrinfo hints, *res = NULL;
    char portbuf[16];
    int fd = -1, rc;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    snprintf(portbuf, sizeof(portbuf), "%d", port);
    if (getaddrinfo(host, portbuf, &hints, &res) != 0)
        return -1;
    fd = socket(res->ai_family, res->ai_socktype | SOCK_CLOEXEC, res->ai_protocol);
    if (fd < 0) {
        freeaddrinfo(res);
        return -1;
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    rc = connect(fd, res->ai_addr, res->ai_addrlen);
    if (rc != 0 && errno != EINPROGRESS) {
        close(fd);
        freeaddrinfo(res);
        return -1;
    }
    if (rc != 0) {
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLOUT;
        rc = poll(&pfd, 1, timeout_ms);
        if (rc <= 0) {
            close(fd);
            freeaddrinfo(res);
            return -1;
        }
        {
            int soerr = 0;
            socklen_t slen = sizeof(soerr);
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &slen) != 0 || soerr) {
                close(fd);
                freeaddrinfo(res);
                return -1;
            }
        }
    }
    close(fd);
    freeaddrinfo(res);
    return 0;
}

int am_service_health_check(am_ctx *ctx, json_t *health, am_error *err)
{
    const char *type = am_json_str(health, "type");
    int timeout = (int)am_json_int_default(health, "timeout_ms", 2000);
    const char *host;
    int port;

    (void)ctx;
    if (!type || strcmp(type, "process") == 0)
        return 0;
    if (timeout < 100 || timeout > 30000)
        timeout = 2000;
    host = am_json_str(health, "host");
    port = (int)am_json_int_default(health, "port", 0);
    if (!host || port < 1 || port > 65535 ||
        (strcmp(host, "127.0.0.1") && strcmp(host, "localhost") &&
         strcmp(host, "::1"))) {
        am_error_set(err, E_INVALID, "Health check host must be localhost");
        return -1;
    }
    if (tcp_connect_check(host, port, timeout) != 0) {
        am_error_set(err, E_SERVICE_FAILED, "Health check %s failed", type);
        return -1;
    }
    return 0;
}

static int verify_installed_release(am_ctx *ctx, json_t *installed, am_error *err)
{
    const char *id = am_json_str(installed, "id");
    const char *version = am_json_str(installed, "version");
    char *release = release_path(ctx, id, version);
    json_t *manifest = NULL;
    int rc;

    if (!release) {
        am_error_set(err, E_INVALID, "Invalid release identity");
        return -1;
    }
    if (manifest_for_release(ctx, id, version, &manifest, err) != 0) {
        free(release);
        am_error_set(err, E_HASH, "Installed manifest is unavailable");
        return -1;
    }
    rc = am_manifest_verify(release, manifest, err);
    json_decref(manifest);
    free(release);
    return rc;
}

json_t *am_service_state(am_ctx *ctx, const char *id)
{
    json_t *installed;
    am_error err;
    pid_t pid;
    const char *state;
    int uid;

    am_error_clear(&err);
    installed = am_installed_load(ctx, id, &err);
    if (!installed)
        return json_pack("{s:s,s:s}", "id", id, "state", "not_installed");
    state = am_json_str(installed, "state");
    pid = read_pidfile(ctx, id);
    uid = (int)am_json_int_default(installed, "uid", uid_for_id(id));
    {
        json_t *out = json_pack("{s:s,s:s,s:i,s:i,s:b}",
                                "id", id,
                                "state", state ? state : "installed",
                                "pid", process_alive(pid) ? (int)pid : 0,
                                "uid", uid,
                                "autostart",
                                am_json_bool_default(installed, "autostart", 0));
        json_decref(installed);
        return out;
    }
}

int am_service_start(am_ctx *ctx, const char *id, int from_autostart, am_error *err)
{
    json_t *installed;
    json_t *service;
    json_t *health;
    pid_t existing;
    const char *state;
    int pid = -1;
    int autostart;

    if (!am_storage_ready(ctx, NULL, 0)) {
        am_error_set(err, E_STORAGE_OFFLINE, "Storage is not ready");
        return -1;
    }
    installed = am_installed_load(ctx, id, err);
    if (!installed) {
        am_error_set(err, E_NOT_FOUND, "Add-on is not installed");
        return -1;
    }
    service = json_object_get(installed, "service");
    if (!service) {
        json_decref(installed);
        am_error_set(err, E_INVALID, "Add-on has no supervised service");
        return -1;
    }
    autostart = am_json_bool_default(installed, "autostart", 0);
    if (from_autostart && (!autostart || ctx->settings.safe_mode)) {
        json_decref(installed);
        am_error_set(err, E_PERMISSION, "Autostart is disabled");
        return -1;
    }
    state = am_json_str(installed, "state");
    if (state && !strcmp(state, "needs_review")) {
        json_decref(installed);
        am_error_set(err, E_PERMISSION, "Add-on needs review before start");
        return -1;
    }
    {
        am_error rev;
        am_error_clear(&rev);
        if (am_revocation_check_for(ctx, id, am_json_str(installed, "version"),
                                    AM_REVOCATION_START, NULL, 0, &rev) != 0 &&
            !strcmp(rev.code, E_REVOKED)) {
            json_decref(installed);
            am_error_set(err, E_REVOKED, "Add-on version is revoked");
            return -1;
        }
    }
    existing = read_pidfile(ctx, id);
    if (process_alive(existing)) {
        json_decref(installed);
        return 0;
    }
    if (verify_installed_release(ctx, installed, err) != 0) {
        json_object_set_new(installed, "state", json_string("needs_review"));
        am_installed_save(ctx, id, installed, NULL);
        json_decref(installed);
        am_error_set(err, E_HASH, "Installed files failed verification");
        return -1;
    }
    if (spawn_service(ctx, installed, &pid, err) != 0) {
        json_decref(installed);
        return -1;
    }
    health = json_object_get(service, "health");
    if (health && pid > 0) {
        am_sleep_ms(100);
        if (am_service_health_check(ctx, health, err) != 0 ||
            (!strcmp(am_json_str(health, "type") ? am_json_str(health, "type") : "process",
                     "process") && !process_alive(pid))) {
            if (pid > 0)
                kill(pid, SIGTERM);
            if (pid > 0)
                waitpid(pid, NULL, 0);
            json_object_set_new(installed, "state", json_string("failed"));
            am_installed_save(ctx, id, installed, NULL);
            json_decref(installed);
            am_error_set(err, E_SERVICE_FAILED, "Service health check failed");
            return -1;
        }
    }
    json_object_set_new(installed, "state", json_string("running"));
    json_object_set_new(installed, "pid", json_integer(pid > 0 ? pid : 0));
    json_object_set_new(installed, "restart_count", json_integer(0));
    am_installed_save(ctx, id, installed, NULL);
    json_decref(installed);
    am_audit(ctx, "service.start", json_pack("{s:s,s:i}", "id", id, "pid", pid));
    return 0;
}

int am_service_stop(am_ctx *ctx, const char *id, am_error *err)
{
    json_t *installed;
    pid_t pid;
    int i;

    pid = read_pidfile(ctx, id);
    if (pid > 0 && process_alive(pid)) {
        kill(pid, SIGTERM);
        for (i = 0; i < 100; i++) {
            if (!process_alive(pid))
                break;
            am_sleep_ms(50);
        }
        if (process_alive(pid))
            kill(pid, SIGKILL);
    }
    {
        char *path = pid_path(ctx, id);
        if (path) {
            unlink(path);
            free(path);
        }
    }
    installed = am_installed_load(ctx, id, err);
    if (installed) {
        json_object_set_new(installed, "state", json_string("stopped"));
        json_object_set_new(installed, "pid", json_integer(0));
        am_installed_save(ctx, id, installed, NULL);
        json_decref(installed);
    } else {
        am_error_clear(err);
    }
    am_audit(ctx, "service.stop", json_pack("{s:s,s:i}", "id", id, "pid", (int)pid));
    return 0;
}

int am_service_restart(am_ctx *ctx, const char *id, am_error *err)
{
    if (am_service_stop(ctx, id, err) != 0)
        return -1;
    return am_service_start(ctx, id, 0, err);
}

int am_service_tick(am_ctx *ctx)
{
    json_t *installed = am_installed_list(ctx);
    size_t i;
    int status;

    while (waitpid(-1, &status, WNOHANG) > 0)
        ;
    if (!json_is_array(installed))
        return 0;
    for (i = 0; i < json_array_size(installed); i++) {
        json_t *doc = json_array_get(installed, i);
        const char *id = am_json_str(doc, "id");
        const char *state = am_json_str(doc, "state");
        json_t *service = json_object_get(doc, "service");
        json_t *restart;
        pid_t pid;
        const char *policy;
        int retries;
        if (!id || !service || !state || strcmp(state, "running"))
            continue;
        pid = read_pidfile(ctx, id);
        if (process_alive(pid))
            continue;
        restart = json_object_get(service, "restart");
        policy = am_json_str(restart, "policy");
        retries = (int)am_json_int_default(doc, "restart_count", 0);
        if (!policy || !strcmp(policy, "never"))
            continue;
        if (retries >= (int)am_json_int_default(restart, "max_retries", 3)) {
            json_object_set_new(doc, "state", json_string("failed"));
            am_installed_save(ctx, id, doc, NULL);
            continue;
        }
        json_object_set_new(doc, "restart_count", json_integer(retries + 1));
        am_installed_save(ctx, id, doc, NULL);
        am_sleep_ms((int)am_json_int_default(restart, "backoff_ms", 1000));
        {
            am_error err;
            am_error_clear(&err);
            if (am_service_start(ctx, id, 0, &err) != 0) {
                /* Failure remains visible in state; next tick may retry. */
            }
        }
    }
    json_decref(installed);
    return 0;
}

void am_service_shutdown(am_ctx *ctx)
{
    json_t *installed = am_installed_list(ctx);
    size_t i;
    for (i = 0; json_is_array(installed) && i < json_array_size(installed); i++) {
        const char *id = am_json_str(json_array_get(installed, i), "id");
        if (id)
            am_service_stop(ctx, id, NULL);
    }
    json_decref(installed);
}
