#include "addon_manager.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int private_zone(const char *name)
{
    size_t len;
    if (!name || !*name || name[strlen(name) - 1] == '.')
        return 0;
    len = strlen(name);
    return (len > 4 && !strcmp(name + len - 4, ".lan")) ||
           (len > 6 && !strcmp(name + len - 6, ".local")) ||
           (len > 9 && !strcmp(name + len - 9, ".home.arpa"));
}

static int dns_name_ok(const char *name)
{
    const char *p;
    size_t len;
    if (!name || (len = strlen(name)) == 0 || len > 253)
        return 0;
    if (name[0] == '.' || name[len - 1] == '.')
        return 0;
    for (p = name; *p; p++) {
        if (*p == '*')
            return 0;
        if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') ||
              *p == '-' || *p == '.'))
            return 0;
    }
    return 1;
}

static int ip_literal_ok(const char *s, int allow_router_placeholder,
                         char *out, size_t outlen)
{
    unsigned char buf[sizeof(struct in6_addr)];
    if (allow_router_placeholder && s && !strcmp(s, "{{router.lan_ip}}")) {
        const char *ip = getenv("ADDON_MANAGER_LAN_IP");
        if (!ip || inet_pton(AF_INET, ip, buf) != 1)
            return 0;
        snprintf(out, outlen, "%s", ip);
        return 1;
    }
    if (!s)
        return 0;
    if (inet_pton(AF_INET, s, buf) == 1) {
        uint32_t a = ntohl(*(uint32_t *)buf);
        if ((a >> 24) == 127 || (a >> 28) == 0xe || (a >> 24) == 224 || a == 0)
            return 0;
        snprintf(out, outlen, "%s", s);
        return 1;
    }
    if (inet_pton(AF_INET6, s, buf) == 1) {
        const unsigned char *b = buf;
        if (b[0] == 0xff || (b[0] == 0xfe && (b[1] & 0xc0) == 0x80))
            return 0;
        if (!memcmp(b, "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 16) ||
            !memcmp(b, "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\1", 16))
            return 0;
        snprintf(out, outlen, "%s", s);
        return 1;
    }
    return 0;
}

static int include_present(am_ctx *ctx, char *why, size_t whylen)
{
    char *buf = NULL;
    size_t len = 0;
    char needle[AM_MAX_PATH + 16];
    int found = 0;

    if (am_read_file(ctx->settings.dnsmasq_conf, &buf, &len, 1024 * 1024) != 0) {
        snprintf(why, whylen, "main dnsmasq config is unreadable");
        return 0;
    }
    snprintf(needle, sizeof(needle), "conf-dir=%s", ctx->settings.dns_include_dir);
    if (strstr(buf, needle))
        found = 1;
    snprintf(needle, sizeof(needle), "conf-file=%s/", ctx->settings.dns_include_dir);
    if (strstr(buf, needle))
        found = 1;
    free(buf);
    if (!found)
        snprintf(why, whylen,
                 "firmware dnsmasq config has no manager-native include for %s",
                 ctx->settings.dns_include_dir);
    return found;
}

static int test_config(am_ctx *ctx, const char *path, am_error *err)
{
    pid_t pid;
    int status;
    char *argv[6];

    if (ctx->settings.dry_run)
        return 0;
    pid = fork();
    if (pid < 0) {
        am_error_set(err, E_IO, "Cannot fork dnsmasq --test");
        return -1;
    }
    if (pid == 0) {
        argv[0] = ctx->settings.dnsmasq_bin;
        argv[1] = "--test";
        argv[2] = "--conf-file";
        argv[3] = (char *)path;
        argv[4] = NULL;
        execv(argv[0], argv);
        _exit(127);
    }
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            am_error_set(err, E_IO, "waitpid failed");
            return -1;
        }
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        am_error_set(err, E_DNS_APPLY, "dnsmasq --test rejected the generated include");
        return -1;
    }
    return 0;
}

static int covered_by_ownership(const char *name, json_t *ownership)
{
    size_t i;
    size_t namelen;
    if (!name)
        return 0;
    namelen = strlen(name);
    for (i = 0; json_is_array(ownership) && i < json_array_size(ownership); i++) {
        const char *zone = json_string_value(json_array_get(ownership, i));
        size_t n;
        if (!zone || !*zone)
            continue;
        if (!strcasecmp(name, zone))
            return 1;
        n = strlen(zone);
        if (namelen > n + 1 && name[namelen - n - 1] == '.' &&
            !strcasecmp(name + namelen - n, zone))
            return 1;
    }
    return 0;
}

static int reload_dnsmasq(void)
{
    pid_t pid = fork();
    int status;
    if (pid < 0)
        return -1;
    if (pid == 0) {
        execlp("killall", "killall", "-HUP", "dnsmasq", (char *)NULL);
        _exit(127);
    }
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR)
            return -1;
    }
    return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : -1;
}

int am_dns_apply(am_ctx *ctx, const char *id, json_t *dns, am_error *err)
{
    static const char *const dns_keys[] = {
        "ownership", "records", "forwarders", NULL
    };
    static const char *const record_keys[] = {
        "op", "name", "type", "value", "ttl", NULL
    };
    static const char *const forward_keys[] = {
        "op", "domain", "upstreams", NULL
    };
    json_t *ownership, *records, *forwarders;
    size_t i, j;
    char why[AM_MAX_PATH + 128];
    char staging[AM_MAX_PATH], final[AM_MAX_PATH];
    FILE *fp;
    char *oldbuf = NULL;
    size_t oldlen = 0;
    int had_old = 0;
    int rc = -1;

    if (!json_is_object(dns) || !am_json_has_only(dns, dns_keys)) {
        am_error_set(err, E_INVALID, "DNS object is invalid");
        return -1;
    }
    if (!include_present(ctx, why, sizeof(why))) {
        am_error_set(err, E_DNS_APPLY, "%s", why);
        return -1;
    }
    ownership = json_object_get(dns, "ownership");
    records = json_object_get(dns, "records");
    forwarders = json_object_get(dns, "forwarders");
    if (!json_is_array(ownership) || json_array_size(ownership) > 64 ||
        (records && (!json_is_array(records) || json_array_size(records) > 128)) ||
        (forwarders && (!json_is_array(forwarders) ||
                        json_array_size(forwarders) > 64))) {
        am_error_set(err, E_INVALID, "DNS arrays are invalid");
        return -1;
    }
    for (i = 0; i < json_array_size(ownership); i++) {
        const char *n = json_string_value(json_array_get(ownership, i));
        if (!dns_name_ok(n) || !private_zone(n)) {
            am_error_set(err, E_INVALID, "DNS ownership name is not a private zone");
            return -1;
        }
    }
    snprintf(staging, sizeof(staging), "%s/.%s.conf.tmp.%ld",
             ctx->settings.dns_include_dir, id, (long)getpid());
    snprintf(final, sizeof(final), "%s/%s.conf", ctx->settings.dns_include_dir, id);
    fp = fopen(staging, "w");
    if (!fp) {
        am_error_set(err, E_DNS_APPLY, "Cannot write DNS staging file");
        return -1;
    }
    if (fchmod(fileno(fp), 0644) != 0)
        goto done;
    for (i = 0; records && i < json_array_size(records); i++) {
        json_t *r = json_array_get(records, i);
        const char *op, *name, *type, *value;
        int ttl;
        if (!json_is_object(r) || !am_json_has_only(r, record_keys)) {
            am_error_set(err, E_INVALID, "DNS record has unknown fields");
            goto done;
        }
        op = am_json_str(r, "op");
        name = am_json_str(r, "name");
        type = am_json_str(r, "type");
        value = am_json_str(r, "value");
        ttl = (int)am_json_int_default(r, "ttl", 0);
        if (!dns_name_ok(name) || !private_zone(name)) {
            am_error_set(err, E_INVALID, "DNS record name is outside private zones");
            goto done;
        }
        if (!covered_by_ownership(name, ownership)) {
            am_error_set(err, E_DNS_APPLY,
                         "DNS record name is not covered by declared ownership");
            goto done;
        }
        if (ttl < 60 || ttl > 86400) {
            am_error_set(err, E_INVALID, "DNS TTL is out of range");
            goto done;
        }
        if (!strcmp(type, "A") || !strcmp(type, "AAAA")) {
            char ip[128];
            if (!op || strcmp(op, "host_record") ||
                !ip_literal_ok(value, 1, ip, sizeof(ip))) {
                am_error_set(err, E_INVALID, "DNS address record is invalid");
                goto done;
            }
            fprintf(fp, "address=/%s/%s\n", name, ip);
        } else if (!strcmp(type, "CNAME")) {
            if (!op || strcmp(op, "cname") || !dns_name_ok(value) ||
                !private_zone(value)) {
                am_error_set(err, E_INVALID, "DNS CNAME record is invalid");
                goto done;
            }
            fprintf(fp, "cname=%s,%s\n", name, value);
        } else {
            am_error_set(err, E_INVALID, "DNS record type is invalid");
            goto done;
        }
    }
    for (i = 0; forwarders && i < json_array_size(forwarders); i++) {
        json_t *f = json_array_get(forwarders, i);
        const char *op, *domain;
        json_t *ups;
        if (!json_is_object(f) || !am_json_has_only(f, forward_keys)) {
            am_error_set(err, E_INVALID, "DNS forwarder has unknown fields");
            goto done;
        }
        op = am_json_str(f, "op");
        domain = am_json_str(f, "domain");
        if (!op || strcmp(op, "forward_domain") || !dns_name_ok(domain) ||
            !private_zone(domain)) {
            am_error_set(err, E_INVALID, "DNS forwarder domain is invalid");
            goto done;
        }
        if (!covered_by_ownership(domain, ownership)) {
            am_error_set(err, E_DNS_APPLY,
                         "DNS forwarder domain is not covered by declared ownership");
            goto done;
        }
        ups = json_object_get(f, "upstreams");
        if (!json_is_array(ups) || json_array_size(ups) < 1 ||
            json_array_size(ups) > 4) {
            am_error_set(err, E_INVALID, "DNS upstreams are invalid");
            goto done;
        }
        for (j = 0; j < json_array_size(ups); j++) {
            json_t *u = json_array_get(ups, j);
            const char *addr = am_json_str(u, "address");
            const char *proto = am_json_str(u, "protocol");
            int port = (int)am_json_int_default(u, "port", 0);
            char ip[128];
            if (!ip_literal_ok(addr, 0, ip, sizeof(ip)) ||
                !proto || (strcmp(proto, "udp") && strcmp(proto, "tcp") &&
                           strcmp(proto, "tls"))) {
                am_error_set(err, E_INVALID, "DNS upstream is invalid");
                goto done;
            }
            if ((!strcmp(proto, "tls") && port != 853) ||
                (strcmp(proto, "tls") && port != 53)) {
                am_error_set(err, E_INVALID, "DNS upstream port is invalid");
                goto done;
            }
            fprintf(fp, "server=/%s/%s#%d\n", domain, ip, port);
        }
    }
    if (fflush(fp) != 0 || fsync(fileno(fp)) != 0)
        goto done;
    fclose(fp);
    fp = NULL;
    if (test_config(ctx, staging, err) != 0)
        goto fail;
    if (am_read_file(final, &oldbuf, &oldlen, 1024 * 1024) == 0) {
        had_old = 1;
    } else if (errno != ENOENT) {
        am_error_set(err, E_DNS_APPLY, "Cannot read the existing DNS include");
        goto fail;
    }
    if (rename(staging, final) != 0) {
        am_error_set(err, E_DNS_APPLY, "Cannot install DNS include");
        goto fail;
    }
    am_fsync_dir(ctx->settings.dns_include_dir);
    if (!ctx->host_test && !ctx->settings.dry_run && reload_dnsmasq() != 0) {
        if (had_old)
            am_write_file_atomic(final, oldbuf, oldlen, 0644);
        else
            unlink(final);
        am_error_set(err, E_DNS_APPLY, "dnsmasq reload failed");
        goto fail;
    }
    am_audit(ctx, "dns.apply", json_pack("{s:s,s:s}", "id", id, "file", final));
    free(oldbuf);
    return 0;

done:
    if (fp)
        fclose(fp);
fail:
    unlink(staging);
    free(oldbuf);
    rc = -1;
    if (err && !err->set)
        am_error_set(err, E_DNS_APPLY, "DNS apply failed");
    return rc;
}

int am_dns_remove(am_ctx *ctx, const char *id, am_error *err)
{
    char final[AM_MAX_PATH];
    char *oldbuf = NULL;
    size_t oldlen = 0;
    snprintf(final, sizeof(final), "%s/%s.conf", ctx->settings.dns_include_dir, id);
    if (am_read_file(final, &oldbuf, &oldlen, 1024 * 1024) != 0) {
        if (errno == ENOENT)
            return 0;
        am_error_set(err, E_DNS_APPLY, "Cannot read DNS include");
        return -1;
    }
    if (unlink(final) != 0) {
        free(oldbuf);
        am_error_set(err, E_DNS_APPLY, "Cannot remove DNS include");
        return -1;
    }
    if (!ctx->host_test && !ctx->settings.dry_run && reload_dnsmasq() != 0) {
        am_write_file_atomic(final, oldbuf, oldlen, 0644);
        free(oldbuf);
        am_error_set(err, E_DNS_APPLY, "dnsmasq reload failed after DNS removal");
        return -1;
    }
    free(oldbuf);
    am_audit(ctx, "dns.remove", json_pack("{s:s,s:s}", "id", id, "file", final));
    return 0;
}
