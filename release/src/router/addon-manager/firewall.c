#include "addon_manager.h"

#include <arpa/inet.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static const int reserved_ports[] = {
    22, 53, 80, 443, 515, 631, 1900, 8080, 8443, 9100, 0
};

/*
 * TODO(firewall): derive the reserved-port set from live firmware state
 * (httpd/SSH/VPN/DNS/DHCP listeners) instead of this static v1 seed list.
 */

static int is_reserved_port(int port)
{
    int i;
    for (i = 0; reserved_ports[i]; i++)
        if (reserved_ports[i] == port)
            return 1;
    return 0;
}

static int valid_protocol(const char *p)
{
    return p && (!strcmp(p, "tcp") || !strcmp(p, "udp"));
}

static int valid_family(const char *f)
{
    return f && (!strcmp(f, "ipv4") || !strcmp(f, "ipv6") || !strcmp(f, "both"));
}

static int valid_lan_host(const char *host, char *resolved, size_t resolvedlen)
{
    unsigned char buf[sizeof(struct in6_addr)];
    if (!host || !*host)
        return 0;
    if (!strcmp(host, "{{router.lan_ip}}")) {
        const char *ip = getenv("ADDON_MANAGER_LAN_IP");
        if (!ip || !*ip || inet_pton(AF_INET, ip, buf) != 1)
            return 0;
        snprintf(resolved, resolvedlen, "%s", ip);
        return 1;
    }
    if (inet_pton(AF_INET, host, buf) == 1) {
        uint32_t addr = ntohl(*(uint32_t *)buf);
        if ((addr >> 24) == 127 || (addr >> 28) == 0xe ||
            (addr >> 24) == 224 || addr == 0)
            return 0;
        snprintf(resolved, resolvedlen, "%s", host);
        return 1;
    }
    if (inet_pton(AF_INET6, host, buf) == 1) {
        const unsigned char *b = buf;
        if (b[0] == 0xff || (b[0] == 0xfe && (b[1] & 0xc0) == 0x80))
            return 0;
        if (!memcmp(b, "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 16) ||
            !memcmp(b, "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\1", 16))
            return 0;
        snprintf(resolved, resolvedlen, "%s", host);
        return 1;
    }
    return 0;
}

static int run_rule(am_ctx *ctx, const char *binary, char *const argv[],
                    am_error *err)
{
    pid_t pid;
    int status;

    if (ctx->settings.dry_run)
        return 0;
    pid = fork();
    if (pid < 0) {
        am_error_set(err, E_IO, "Cannot fork firewall command");
        return -1;
    }
    if (pid == 0) {
        setenv("PATH", "/usr/sbin:/usr/bin:/sbin:/bin", 1);
        execv(binary, argv);
        _exit(127);
    }
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            am_error_set(err, E_IO, "waitpid failed");
            return -1;
        }
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        am_error_set(err, E_PERMISSION, "Firewall command failed (%d)",
                     WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        return -1;
    }
    return 0;
}

static int rule_exists(am_ctx *ctx, const char *bin, const char *table,
                       const char *chain, const char *target,
                       int *exists, am_error *err)
{
    pid_t pid;
    int status;
    char *check[12];
    int argc = 0;

    *exists = 0;
    if (ctx->settings.dry_run)
        return 0;
    check[argc++] = (char *)bin;
    if (table && *table) {
        check[argc++] = "-t";
        check[argc++] = (char *)table;
    }
    check[argc++] = "-w";
    check[argc++] = "-C";
    check[argc++] = (char *)chain;
    check[argc++] = "-j";
    check[argc++] = (char *)target;
    check[argc] = NULL;
    pid = fork();
    if (pid < 0) {
        am_error_set(err, E_IO, "Cannot fork firewall check");
        return -1;
    }
    if (pid == 0) {
        execv(bin, check);
        _exit(127);
    }
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            am_error_set(err, E_IO, "waitpid failed");
            return -1;
        }
    }
    *exists = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    return 0;
}

static int append_argv(char **argv, int *argc, const char *s)
{
    if (*argc >= 24)
        return -1;
    argv[(*argc)++] = (char *)s;
    return 0;
}

static int ensure_chain(am_ctx *ctx, const char *bin, const char *table,
                        const char *chain, am_error *err)
{
    char *argv[8];
    int argc = 0;
    argv[argc++] = (char *)bin;
    if (table && *table) {
        argv[argc++] = "-t";
        argv[argc++] = (char *)table;
    }
    argv[argc++] = "-w";
    argv[argc++] = "-N";
    argv[argc++] = (char *)chain;
    argv[argc] = NULL;
    if (run_rule(ctx, bin, argv, err) != 0) {
        if (err && !strcmp(err->code, E_PERMISSION)) {
            am_error_clear(err);
            return 0; /* already exists */
        }
        return -1;
    }
    return 0;
}

static int jump_chain(am_ctx *ctx, const char *bin, const char *table,
                      const char *from, const char *chain, am_error *err)
{
    char *argv[12];
    int exists = 0;
    int argc = 0;

    if (rule_exists(ctx, bin, table, from, chain, &exists, err) != 0)
        return -1;
    if (exists)
        return 0;
    argv[argc++] = (char *)bin;
    if (table && *table) {
        argv[argc++] = "-t";
        argv[argc++] = (char *)table;
    }
    argv[argc++] = "-w";
    argv[argc++] = "-A";
    argv[argc++] = (char *)from;
    argv[argc++] = "-j";
    argv[argc++] = (char *)chain;
    argv[argc] = NULL;
    return run_rule(ctx, bin, argv, err);
}

static int delete_jump(am_ctx *ctx, const char *bin, const char *table,
                       const char *from, const char *chain, am_error *err)
{
    char *argv[12];
    int exists = 0;
    int argc = 0;

    if (rule_exists(ctx, bin, table, from, chain, &exists, err) != 0)
        return -1;
    if (!exists)
        return 0;
    argv[argc++] = (char *)bin;
    if (table && *table) {
        argv[argc++] = "-t";
        argv[argc++] = (char *)table;
    }
    argv[argc++] = "-w";
    argv[argc++] = "-D";
    argv[argc++] = (char *)from;
    argv[argc++] = "-j";
    argv[argc++] = (char *)chain;
    argv[argc] = NULL;
    return run_rule(ctx, bin, argv, err);
}

static void chain_name(const char *id, char out[32])
{
    unsigned char raw[32];
    char hex[65];
    am_sha256_buf(id, strlen(id), raw);
    am_sha256_hex(raw, hex);
    snprintf(out, 32, "MERLIN_ADDON_%.8s", hex);
}

static int apply_one(am_ctx *ctx, const char *chain, json_t *rule,
                     int wan_exposure, int step_up_ok, am_error *err)
{
    const char *op = am_json_str(rule, "op");
    const char *proto = am_json_str(rule, "protocol");
    const char *family = am_json_str(rule, "family");
    int port = (int)am_json_int_default(rule, "port", 0);
    int wan_port = (int)am_json_int_default(rule, "wan_port", 0);
    int lan_port = (int)am_json_int_default(rule, "lan_port", 0);
    const char *lan_host = am_json_str(rule, "lan_host");
    char host[128] = "";
    char portbuf[16], wanbuf[16], lanbuf[16], dest[192];
    const char *bins[2];
    int nbins = 0, b;
    int rc = 0;

    if (!op) {
        am_error_set(err, E_INVALID, "Firewall rule has no op");
        return -1;
    }
    if (!strcmp(op, "join_chain")) {
        const char *join = am_json_str(rule, "chain");
        if (!join || (strcmp(join, "ADDONS_INPUT") && strcmp(join, "ADDONS_FORWARD"))) {
            am_error_set(err, E_INVALID, "join_chain must name a manager chain");
            return -1;
        }
        return 0;
    }
    if (strcmp(op, "open_lan_port") && strcmp(op, "open_wan_port") &&
        strcmp(op, "forward_port")) {
        am_error_set(err, E_INVALID, "Unknown typed firewall op");
        return -1;
    }
    if (!valid_protocol(proto) || !valid_family(family)) {
        am_error_set(err, E_INVALID, "Firewall protocol/family invalid");
        return -1;
    }
    if (!strcmp(op, "forward_port")) {
        if (wan_port < 1 || wan_port > 65535 || lan_port < 1 || lan_port > 65535) {
            am_error_set(err, E_INVALID, "Forward ports are invalid");
            return -1;
        }
        if (!valid_lan_host(lan_host, host, sizeof(host))) {
            am_error_set(err, E_INVALID, "Forward lan_host is not a LAN IP");
            return -1;
        }
        if (is_reserved_port(wan_port)) {
            am_error_set(err, E_PERMISSION, "Forwarding a reserved port is refused");
            return -1;
        }
        if (!step_up_ok) {
            am_error_set(err, E_PERMISSION, "Port forwarding requires re-auth");
            return -1;
        }
    } else {
        if (port < 1 || port > 65535) {
            am_error_set(err, E_INVALID, "Firewall port is invalid");
            return -1;
        }
    }
    if (!strcmp(op, "open_wan_port")) {
        const char *consent = am_json_str(rule, "consent");
        if (!wan_exposure || !ctx->settings.allow_wan_exposure || !step_up_ok ||
            !consent || strcmp(consent, "step_up")) {
            am_error_set(err, E_PERMISSION,
                         "WAN exposure requires catalog consent, local setting, and re-auth");
            return -1;
        }
    }
    if (!strcmp(family, "ipv6")) {
        bins[nbins++] = ctx->settings.ip6tables_bin;
    } else if (!strcmp(family, "ipv4")) {
        bins[nbins++] = ctx->settings.iptables_bin;
    } else {
        bins[nbins++] = ctx->settings.iptables_bin;
        bins[nbins++] = ctx->settings.ip6tables_bin;
    }
    for (b = 0; b < nbins; b++) {
        char *argv[24];
        int argc = 0;
        const char *table = !strcmp(op, "forward_port") ? "nat" : NULL;
        const char *from = !strcmp(op, "forward_port") ? "ADDONS_FORWARD" :
                                                          "ADDONS_INPUT";
        if (ensure_chain(ctx, bins[b], NULL, "ADDONS_INPUT", err) != 0 ||
            jump_chain(ctx, bins[b], NULL, "INPUT", "ADDONS_INPUT", err) != 0 ||
            ensure_chain(ctx, bins[b], "nat", "ADDONS_FORWARD", err) != 0 ||
            jump_chain(ctx, bins[b], "nat", "PREROUTING", "ADDONS_FORWARD", err) != 0) {
            rc = -1;
            break;
        }
        if (ensure_chain(ctx, bins[b], table, chain, err) != 0) {
            rc = -1;
            break;
        }
        if (jump_chain(ctx, bins[b], table, from, chain, err) != 0) {
            rc = -1;
            break;
        }
        argv[argc++] = (char *)bins[b];
        if (table && *table) {
            argv[argc++] = "-t";
            argv[argc++] = (char *)table;
        }
        argv[argc++] = "-w";
        argv[argc++] = "-A";
        argv[argc++] = (char *)chain;
        argv[argc++] = "-p";
        argv[argc++] = (char *)proto;
        if (!strcmp(op, "forward_port")) {
            snprintf(wanbuf, sizeof(wanbuf), "%d", wan_port);
            snprintf(lanbuf, sizeof(lanbuf), "%d", lan_port);
            append_argv(argv, &argc, "--dport");
            append_argv(argv, &argc, wanbuf);
            append_argv(argv, &argc, "-j");
            append_argv(argv, &argc, "DNAT");
            if (strchr(host, ':'))
                snprintf(dest, sizeof(dest), "[%s]:%s", host, lanbuf);
            else
                snprintf(dest, sizeof(dest), "%s:%s", host, lanbuf);
            append_argv(argv, &argc, "--to-destination");
            append_argv(argv, &argc, dest);
        } else {
            snprintf(portbuf, sizeof(portbuf), "%d", port);
            append_argv(argv, &argc, "--dport");
            append_argv(argv, &argc, portbuf);
            append_argv(argv, &argc, "-j");
            append_argv(argv, &argc, "ACCEPT");
        }
        argv[argc] = NULL;
        if (run_rule(ctx, bins[b], argv, err) != 0) {
            rc = -1;
            break;
        }
    }
    return rc;
}

int am_firewall_apply(am_ctx *ctx, const char *id, json_t *firewall,
                      int step_up_ok, am_error *err)
{
    static const char *const fw_keys[] = { "wan_exposure", "rules", NULL };
    static const char *const rule_keys[] = {
        "op", "protocol", "port", "wan_port", "lan_port", "family", "lan_host",
        "purpose", "consent", "chain", NULL
    };
    json_t *rules;
    size_t i;
    char chain[32];
    int wan_exposure;

    if (!json_is_object(firewall) || !am_json_has_only(firewall, fw_keys)) {
        am_error_set(err, E_INVALID, "Firewall object is invalid");
        return -1;
    }
    rules = json_object_get(firewall, "rules");
    if (rules && (!json_is_array(rules) || json_array_size(rules) > 32)) {
        am_error_set(err, E_INVALID, "Firewall rules array invalid");
        return -1;
    }
    wan_exposure = am_json_bool_default(firewall, "wan_exposure", 0);
    chain_name(id, chain);
    for (i = 0; json_is_array(rules) && i < json_array_size(rules); i++) {
        json_t *rule = json_array_get(rules, i);
        if (!json_is_object(rule) || !am_json_has_only(rule, rule_keys)) {
            am_error_set(err, E_INVALID, "Typed firewall rule has unknown fields");
            return -1;
        }
        if (apply_one(ctx, chain, rule, wan_exposure, step_up_ok, err) != 0)
            return -1;
    }
    am_audit(ctx, "firewall.apply", json_pack("{s:s,s:s}", "id", id, "chain", chain));
    return 0;
}

int am_firewall_remove(am_ctx *ctx, const char *id, am_error *err)
{
    char chain[32];
    char *argv[10];
    const char *bins[2] = { ctx->settings.iptables_bin, ctx->settings.ip6tables_bin };
    const char *tables[2] = { NULL, "nat" };
    int b, t;

    chain_name(id, chain);
    for (b = 0; b < 2; b++) {
        for (t = 0; t < 2; t++) {
            const char *table = tables[t];
            const char *from = table ? "ADDONS_FORWARD" : "ADDONS_INPUT";
            am_error_clear(err);
            if (delete_jump(ctx, bins[b], table, from, chain, err) != 0)
                return -1;
            {
                int argc = 0;
                argv[argc++] = (char *)bins[b];
                if (table) {
                    argv[argc++] = "-t";
                    argv[argc++] = (char *)table;
                }
                argv[argc++] = "-w";
                argv[argc++] = "-F";
                argv[argc++] = chain;
                argv[argc] = NULL;
                if (run_rule(ctx, bins[b], argv, err) != 0) {
                    /* The chain may not exist in this table/family. */
                    am_error_clear(err);
                    continue;
                }
                argv[argc - 2] = "-X";
                if (run_rule(ctx, bins[b], argv, err) != 0) {
                    am_error_clear(err);
                    continue;
                }
            }
        }
    }
    am_audit(ctx, "firewall.remove", json_pack("{s:s,s:s}", "id", id, "chain", chain));
    return 0;
}
