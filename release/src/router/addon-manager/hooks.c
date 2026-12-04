#include "addon_manager.h"

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int hook_path_ok(const char *p)
{
    char tmp[AM_MAX_PATH];
    char *s, *save = NULL;
    if (!p || !*p || p[0] == '/' || strlen(p) > 255 || strchr(p, '\\'))
        return 0;
    snprintf(tmp, sizeof(tmp), "%s", p);
    s = strtok_r(tmp, "/", &save);
    while (s) {
        if (!strcmp(s, "..") || !strcmp(s, "."))
            return 0;
        s = strtok_r(NULL, "/", &save);
    }
    return 1;
}

int am_hook_run(am_ctx *ctx, const char *release_root, json_t *hook,
                uid_t uid, am_error *err)
{
    static const char *const keys[] = { "path", "timeout", NULL };
    const char *rel;
    char path[AM_MAX_PATH];
    struct stat st;
    int timeout = (int)am_json_int_default(hook, "timeout", 60);
    pid_t pid;
    int status = 0;
    long long deadline;

    if (!json_is_object(hook) || !am_json_has_only(hook, keys)) {
        am_error_set(err, E_INVALID, "Hook object is invalid");
        return -1;
    }
    rel = am_json_str(hook, "path");
    if (!hook_path_ok(rel)) {
        am_error_set(err, E_INVALID, "Hook path is unsafe");
        return -1;
    }
    if (timeout < 1 || timeout > 120) {
        am_error_set(err, E_INVALID, "Hook timeout is out of range");
        return -1;
    }
    snprintf(path, sizeof(path), "%s/%s", release_root, rel);
    if (lstat(path, &st) != 0 || !S_ISREG(st.st_mode) || (st.st_mode & 0111) == 0) {
        am_error_set(err, E_INVALID, "Hook is not an executable regular file");
        return -1;
    }
    if (ctx->settings.dry_run)
        return 0;
    pid = fork();
    if (pid < 0) {
        am_error_set(err, E_IO, "Cannot fork hook");
        return -1;
    }
    if (pid == 0) {
        char *argv[2];
        char *envp[8];
        char home[AM_MAX_PATH];
        if (chdir(release_root) != 0)
            _exit(126);
        if (uid != 0 && (setgroups(0, NULL) != 0 || setgid(uid) != 0 ||
                         setuid(uid) != 0))
            _exit(126);
#ifdef __linux__
        prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
#endif
        argv[0] = (char *)path;
        argv[1] = NULL;
        envp[0] = "PATH=/usr/sbin:/usr/bin:/sbin:/bin";
        envp[1] = "HOME=/tmp";
        envp[2] = "TMPDIR=/tmp";
        snprintf(home, sizeof(home), "ADDON_HOME=%s", ctx->storage_root);
        envp[3] = home;
        envp[4] = NULL;
        execve(path, argv, envp);
        _exit(127);
    }
    deadline = am_now_ms() + (long long)timeout * 1000;
    for (;;) {
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid)
            break;
        if (r < 0 && errno != EINTR) {
            am_error_set(err, E_IO, "waitpid failed");
            return -1;
        }
        if (am_now_ms() > deadline) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            am_error_set(err, E_TIMEOUT, "Hook timed out");
            return -1;
        }
        am_sleep_ms(20);
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        am_error_set(err, E_SERVICE_FAILED, "Hook exited with status %d",
                     WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        return -1;
    }
    return 0;
}
