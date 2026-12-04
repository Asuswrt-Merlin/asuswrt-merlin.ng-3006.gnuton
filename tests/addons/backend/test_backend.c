/*
 * Host tests for the add-on manager backend.
 *
 * These tests never touch a router: they use a temporary state/storage root,
 * a generated Ed25519 test key, and generated tar.gz fixtures. Run with:
 *   make -C release/src/router/addon-manager host-test
 */
#include "addon_manager.h"
#include "addon_http.h"

#include <errno.h>
#include <fcntl.h>
#include <openssl/evp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <zlib.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        failures++; \
    } else { \
        printf("ok %s:%d %s\n", __FILE__, __LINE__, #cond); \
    } \
} while (0)

static int failures;
static char g_root[AM_MAX_PATH];
static char g_storage[AM_MAX_PATH];
static char g_keys[AM_MAX_PATH];
static am_ctx g_ctx;
static EVP_PKEY *g_key;

static const char *g_state_root(void);

static void join(char *out, size_t outlen, const char *a, const char *b)
{
    snprintf(out, outlen, "%s/%s", a, b);
}

static void write_text(const char *path, const char *text)
{
    CHECK(am_write_file_atomic(path, text, strlen(text), 0600) == 0);
}

static int tar_header(gzFile gz, const char *name, int mode, unsigned long long size,
                      char type, const char *linkname)
{
    struct {
        char name[100];
        char mode[8];
        char uid[8];
        char gid[8];
        char size[12];
        char mtime[12];
        char chksum[8];
        char typeflag;
        char linkname[100];
        char magic[6];
        char version[2];
        char uname[32];
        char gname[32];
        char devmajor[8];
        char devminor[8];
        char prefix[155];
        char pad[12];
    } h;
    unsigned long sum = 0;
    size_t i;
    char *p = (char *)&h;

    memset(&h, 0, sizeof(h));
    snprintf(h.name, sizeof(h.name), "%s", name);
    snprintf(h.mode, sizeof(h.mode), "%07o", mode);
    snprintf(h.uid, sizeof(h.uid), "%07o", 0);
    snprintf(h.gid, sizeof(h.gid), "%07o", 0);
    snprintf(h.size, sizeof(h.size), "%011llo", size);
    snprintf(h.mtime, sizeof(h.mtime), "%011o", 0);
    memset(h.chksum, ' ', sizeof(h.chksum));
    h.typeflag = type;
    if (linkname)
        snprintf(h.linkname, sizeof(h.linkname), "%s", linkname);
    memcpy(h.magic, "ustar", 6);
    memcpy(h.version, "00", 2);
    for (i = 0; i < sizeof(h); i++)
        sum += (unsigned char)p[i];
    snprintf(h.chksum, sizeof(h.chksum), "%06lo", sum);
    h.chksum[6] = '\0';
    h.chksum[7] = ' ';
    if (gzwrite(gz, &h, sizeof(h)) != (int)sizeof(h))
        return -1;
    return 0;
}

static int tar_add(gzFile gz, const char *name, int mode, const char *data,
                   char type, const char *linkname)
{
    unsigned long long size = (type == '0') ? (data ? strlen(data) : 0) : 0;
    char pad[512] = {0};
    if (tar_header(gz, name, mode, size, type, linkname) != 0)
        return -1;
    if (size && gzwrite(gz, data, (unsigned)size) != (int)size)
        return -1;
    if (size % 512 && gzwrite(gz, pad, (unsigned)(512 - size % 512)) !=
                          (int)(512 - size % 512))
        return -1;
    return 0;
}

static int make_tar(const char *path, int bad)
{
    gzFile gz = gzopen(path, "wb");
    if (!gz)
        return -1;
    if (!bad) {
        tar_add(gz, "addon.json", 0644, "{\"id\":\"test.addon\"}\n", '0', NULL);
        tar_add(gz, "files/", 0755, NULL, '5', NULL);
        tar_add(gz, "files/bin/", 0755, NULL, '5', NULL);
        tar_add(gz, "files/bin/tool", 0755, "#!/bin/sh\necho ok\n", '0', NULL);
        tar_add(gz, "files/link", 0777, NULL, '2', "bin/tool");
    } else if (bad == 1) {
        tar_add(gz, "../evil", 0644, "x", '0', NULL);
    } else if (bad == 2) {
        tar_add(gz, "/etc/passwd", 0644, "x", '0', NULL);
    } else if (bad == 3) {
        tar_add(gz, "files/hard", 0644, NULL, '1', "files/bin/tool");
    } else if (bad == 4) {
        tar_add(gz, "files/suid", 04755, "x", '0', NULL);
    } else if (bad == 5) {
        tar_add(gz, "files/dup", 0644, "a", '0', NULL);
        tar_add(gz, "files/dup", 0644, "b", '0', NULL);
    } else if (bad == 6) {
        tar_add(gz, "files/escape", 0777, NULL, '2', "../../etc/passwd");
    } else if (bad == 7) {
        tar_add(gz, "files/pax", 0644, "x", 'x', NULL);
    }
    {
        char zero[1024] = {0};
        gzwrite(gz, zero, sizeof(zero));
    }
    gzclose(gz);
    return 0;
}

static json_t *build_index(const char *version, const char *sha, long long size,
                           const char *artifact_sig, long long serial,
                           const char *generated, const char *expires)
{
    json_t *doc = json_object();
    json_t *addon = json_object();
    json_t *ver = json_object();
    json_t *addons = json_array();
    char *canon = NULL;
    size_t canonlen = 0;
    unsigned char *sig = NULL;
    size_t siglen = 128;
    EVP_MD_CTX *md = EVP_MD_CTX_new();
    am_error err;

    am_error_clear(&err);
    json_object_set_new(addon, "id", json_string("test.addon"));
    json_object_set_new(addon, "publisher", json_string("Test"));
    json_object_set_new(addon, "name", json_string("Test Addon"));
    json_object_set_new(addon, "summary", json_string("Test summary"));
    json_object_set_new(addon, "description", json_string("Test description"));
    json_object_set_new(addon, "category", json_string("utilities"));
    json_object_set_new(addon, "license", json_string("MIT"));
    json_object_set_new(addon, "source", json_string("https://example.invalid/source"));
    json_object_set_new(addon, "support",
                        json_pack("{s:s}", "url", "https://example.invalid/support"));
    json_object_set_new(addon, "trust",
                        json_pack("{s:s,s:s,s:s}", "level", "verified",
                                  "reviewer", "Test", "reviewed", "2026-01-01"));
    json_object_set_new(ver, "version", json_string(version));
    json_object_set_new(ver, "released", json_string("2026-01-01"));
    json_object_set_new(ver, "min_fw", json_string("3006.0.0_0-test"));
    json_object_set_new(ver, "models", json_pack("[s]", "*"));
    json_object_set_new(ver, "arch", json_pack("[s]", "aarch64"));
    json_object_set_new(ver, "compat", json_object());
    json_object_set_new(ver, "artifact_type", json_string("bundle"));
    json_object_set_new(ver, "dependency_mode", json_string("private-bundle"));
    json_object_set_new(ver, "url",
                        json_string("https://example.invalid/test.addon.tar.gz"));
    json_object_set_new(ver, "sha256", json_string(sha));
    json_object_set_new(ver, "size", json_integer(size));
    json_object_set_new(ver, "signature", json_string(artifact_sig));
    json_object_set_new(ver, "key_id", json_string("test-key"));
    json_object_set_new(ver, "permissions", json_array());
    json_object_set_new(ver, "update_policy", json_string("manual"));
    json_object_set_new(ver, "breaking", json_false());
    json_object_set_new(ver, "manual_update", json_true());
    json_object_set_new(ver, "security", json_false());
    json_object_set_new(ver, "changelog", json_string("Test release"));
    {
        json_t *versions = json_array();
        json_array_append_new(versions, ver);
        json_object_set_new(addon, "versions", versions);
    }
    json_array_append_new(addons, addon);
    json_object_set_new(doc, "schema", json_integer(1));
    json_object_set_new(doc, "line", json_string("3006"));
    json_object_set_new(doc, "channel", json_string("stable"));
    json_object_set_new(doc, "serial", json_integer(serial));
    json_object_set_new(doc, "generated", json_string(generated));
    json_object_set_new(doc, "expires", json_string(expires));
    json_object_set_new(doc, "min_manager", json_string("1.0.0"));
    json_object_set_new(doc, "key_id", json_string("test-key"));
    json_object_set_new(doc, "addons", addons);
    if (am_canonical_json(doc, &canon, &canonlen, &err) != 0) {
        json_decref(doc);
        return NULL;
    }
    {
        unsigned char *msg = malloc(strlen("ASUSWRT-MERLIN-ADDONS/INDEX/V1\n") + canonlen);
        size_t msglen;
        memcpy(msg, "ASUSWRT-MERLIN-ADDONS/INDEX/V1\n",
               strlen("ASUSWRT-MERLIN-ADDONS/INDEX/V1\n"));
        memcpy(msg + strlen("ASUSWRT-MERLIN-ADDONS/INDEX/V1\n"), canon, canonlen);
        msglen = strlen("ASUSWRT-MERLIN-ADDONS/INDEX/V1\n") + canonlen;
        sig = malloc(128);
        EVP_DigestSignInit(md, NULL, NULL, NULL, g_key);
        EVP_DigestSign(md, sig, &siglen, msg, msglen);
        free(msg);
    }
    free(canon);
    EVP_MD_CTX_free(md);
    {
        char *b64 = am_base64_encode(sig, siglen);
        json_object_set_new(doc, "signature", json_string(b64));
        free(b64);
    }
    free(sig);
    return doc;
}

static char *artifact_sig(const unsigned char digest[32])
{
    EVP_MD_CTX *md = EVP_MD_CTX_new();
    unsigned char *sig = malloc(128);
    size_t siglen = 128;
    char *b64;
    unsigned char msg[128];
    memcpy(msg, "ASUSWRT-MERLIN-ADDONS/ARTIFACT/V1\n",
           strlen("ASUSWRT-MERLIN-ADDONS/ARTIFACT/V1\n"));
    memcpy(msg + strlen("ASUSWRT-MERLIN-ADDONS/ARTIFACT/V1\n"), digest, 32);
    EVP_DigestSignInit(md, NULL, NULL, NULL, g_key);
    EVP_DigestSign(md, sig, &siglen, msg,
                   strlen("ASUSWRT-MERLIN-ADDONS/ARTIFACT/V1\n") + 32);
    EVP_MD_CTX_free(md);
    b64 = am_base64_encode(sig, siglen);
    free(sig);
    return b64;
}

static int setup_keys(void)
{
    EVP_PKEY_CTX *pctx = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, NULL);
    unsigned char pub[32];
    size_t publen = sizeof(pub);
    char path[AM_MAX_PATH], *b64;

    if (!pctx || EVP_PKEY_keygen_init(pctx) != 1 ||
        EVP_PKEY_keygen(pctx, &g_key) != 1) {
        EVP_PKEY_CTX_free(pctx);
        return -1;
    }
    EVP_PKEY_CTX_free(pctx);
    if (EVP_PKEY_get_raw_public_key(g_key, pub, &publen) != 1 || publen != 32)
        return -1;
    b64 = am_base64_encode(pub, sizeof(pub));
    if (!b64)
        return -1;
    am_mkdir_p(g_keys, 0700);
    join(path, sizeof(path), g_keys, "test-key.pub");
    write_text(path, b64);
    free(b64);
    return 0;
}

static void test_canonical(void)
{
    am_error err;
    char *canon = NULL;
    size_t len = 0;
    json_t *doc = json_pack("{s:s,s:i}", "b", "x\n", "a", 1);
    am_error_clear(&err);
    CHECK(am_canonical_json(doc, &canon, &len, &err) == 0);
    CHECK(canon && !strcmp(canon, "{\"a\":1,\"b\":\"x\\u000a\"}"));
    free(canon);
    json_decref(doc);
}

static void test_index(void)
{
    char *canon = NULL;
    size_t canonlen = 0;
    char sha[65] = "2222222222222222222222222222222222222222222222222222222222222222";
    char ts[32], exp[32];
    char *sig = artifact_sig((unsigned char *)"01234567890123456789012345678901");
    time_t now = time(NULL);
    struct tm tm;
    json_t *doc;
    json_t *out = NULL;
    am_error err;

    gmtime_r(&now, &tm);
    strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%SZ", &tm);
    tm.tm_mday += 30;
    now = timegm(&tm);
    strftime(exp, sizeof(exp), "%Y-%m-%dT%H:%M:%SZ", &tm);
    (void)now;
    doc = build_index("1.0.0", sha, 100, sig, 10, ts, exp);
    free(sig);
    CHECK(doc != NULL);
    am_error_clear(&err);
    {
        char *zero = json_dumps(doc, JSON_COMPACT);
        CHECK(am_index_verify_bytes(&g_ctx, "3006", "stable", zero, 0,
                                    &out, &err) != 0);
        free(zero);
    }
    /* json_dumps returns an allocation; the zero length above must fail. */
    {
        char *dump = json_dumps(doc, JSON_COMPACT);
        am_error_clear(&err);
        CHECK(am_index_verify_bytes(&g_ctx, "3006", "stable", dump, strlen(dump),
                                    &out, &err) == 0);
        if (err.set)
            fprintf(stderr, "index verify: %s: %s\n", err.code, err.message);
        CHECK(out != NULL);
        if (out)
            json_decref(out);
        CHECK(am_catalog_store(&g_ctx, doc, &err) == 0);
        if (err.set)
            fprintf(stderr, "catalog store: %s: %s\n", err.code, err.message);
        /* serial rollback */
        {
            char *oldsig = artifact_sig((unsigned char *)"01234567890123456789012345678901");
            json_t *old = build_index("1.0.0", sha, 100, oldsig, 1, ts, exp);
            char *od;
            free(oldsig);
            od = json_dumps(old, JSON_COMPACT);
            am_error_clear(&err);
            CHECK(am_index_verify_bytes(&g_ctx, "3006", "stable", od,
                                        strlen(od), &out, &err) != 0);
            if (strcmp(err.code, E_INDEX_ROLLBACK))
                fprintf(stderr, "rollback got: %s: %s\n", err.code, err.message);
            CHECK(!strcmp(err.code, E_INDEX_ROLLBACK));
            free(od);
            json_decref(old);
        }
        free(dump);
    }
    json_decref(doc);
    (void)canon;
    (void)canonlen;
}

static int install_from_index(const char *version, const char *path,
                              const char *artifact_file, long long serial,
                              const char *ts, const char *exp, int update)
{
    unsigned char digest[32];
    char sha[65];
    unsigned long long size = 0;
    char *sig;
    json_t *doc, *job;
    json_t *req;
    am_error err;
    char *dump;
    int rc;

    if (am_sha256_file(artifact_file, digest, &size, &err) != 0)
        return -1;
    am_sha256_hex(digest, sha);
    sig = artifact_sig(digest);
    doc = build_index(version, sha, (long long)size, sig, serial, ts, exp);
    free(sig);
    if (!doc)
        return -1;
    am_error_clear(&err);
    if (am_catalog_store(&g_ctx, doc, &err) != 0) {
        json_decref(doc);
        return -1;
    }
    json_decref(doc);
    dump = NULL;
    {
        char dst[AM_MAX_PATH];
        snprintf(dst, sizeof(dst), "%s/cache/artifacts/%s", g_storage, sha);
        if (am_copy_file(artifact_file, dst, 0600) != 0)
            return -1;
    }
    {
        char phash[65];
        json_t *empty = json_array();
        am_error_clear(&err);
        if (!empty || am_json_sha256_hex(empty, phash, &err) != 0) {
            if (empty) json_decref(empty);
            return -1;
        }
        json_decref(empty);
        req = json_pack("{s:s,s:s,s:s,s:s,s:{s:b,s:s,s:s,s:s}}",
                        "op", update ? "update" : "install",
                        "id", "test.addon", "version", version,
                        "idempotency_key", update ? "idem-update" : "idem-install",
                        "consent", "accepted", 1, "typed", "ALLOW",
                        "permissions_hash", phash, "manifest_hash", sha);
    }
    if (!req)
        return -1;
    job = am_job_create(&g_ctx, update ? "update" : "install", req, &err);
    json_decref(req);
    if (!job)
        return -1;
    json_decref(job);
    rc = am_job_process_next(&g_ctx);
    (void)path;
    (void)dump;
    return rc;
}

static void test_lifecycle(void)
{
    char art1[AM_MAX_PATH], art2[AM_MAX_PATH];
    char ts[32], exp[32];
    struct tm tm;
    time_t now = time(NULL);
    json_t *installed;
    am_error err;

    join(art1, sizeof(art1), g_root, "a1.tar.gz");
    join(art2, sizeof(art2), g_root, "a2.tar.gz");
    make_tar(art1, 0);
    make_tar(art2, 0);
    gmtime_r(&now, &tm);
    strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%SZ", &tm);
    tm.tm_mday += 20;
    strftime(exp, sizeof(exp), "%Y-%m-%dT%H:%M:%SZ", &tm);
    CHECK(install_from_index("1.0.0", NULL, art1, 20, ts, exp, 0) == 1);
    am_error_clear(&err);
    installed = am_installed_load(&g_ctx, "test.addon", &err);
    CHECK(installed != NULL);
    if (installed) {
        CHECK(!strcmp(am_json_str(installed, "version"), "1.0.0"));
        json_decref(installed);
    }
    CHECK(install_from_index("1.0.1", NULL, art2, 21, ts, exp, 1) == 1);
    am_error_clear(&err);
    installed = am_installed_load(&g_ctx, "test.addon", &err);
    CHECK(installed && !strcmp(am_json_str(installed, "version"), "1.0.1"));
    if (installed) {
        CHECK(strcmp(am_json_str(installed, "previous_version"), "1.0.0") == 0);
        json_decref(installed);
    }
    /* rollback to 1.0.0 */
    {
        json_t *req = json_pack("{s:s,s:s,s:s}", "op", "rollback",
                                "id", "test.addon", "idempotency_key", "idem-rb");
        json_t *job;
        am_error_clear(&err);
        job = am_job_create(&g_ctx, "rollback", req, &err);
        json_decref(req);
        CHECK(job != NULL);
        if (job)
            json_decref(job);
        CHECK(am_job_process_next(&g_ctx) == 1);
        installed = am_installed_load(&g_ctx, "test.addon", &err);
        CHECK(installed && !strcmp(am_json_str(installed, "version"), "1.0.0"));
        if (installed)
            json_decref(installed);
    }
    /* remove keeps data, removes the managed release record */
    {
        json_t *req = json_pack("{s:s,s:s,s:s}", "op", "remove",
                                "id", "test.addon", "idempotency_key", "idem-rm");
        json_t *job;
        am_error_clear(&err);
        job = am_job_create(&g_ctx, "remove", req, &err);
        json_decref(req);
        CHECK(job != NULL);
        if (job)
            json_decref(job);
        CHECK(am_job_process_next(&g_ctx) == 1);
        am_error_clear(&err);
        CHECK(am_installed_load(&g_ctx, "test.addon", &err) == NULL);
    }
}

static void test_extractor(void)
{
    char path[AM_MAX_PATH], out[AM_MAX_PATH];
    am_error err;
    am_extract_result res;
    int i;

    join(path, sizeof(path), g_root, "good.tar.gz");
    make_tar(path, 0);
    join(out, sizeof(out), g_root, "extract-good");
    am_error_clear(&err);
    CHECK(am_tar_extract_gz(&g_ctx, path, out, &res, &err) == 0);
    CHECK(res.files == 2);
    CHECK(res.symlinks == 1);
    CHECK(am_path_exists(out));
    {
        char full[AM_MAX_PATH];
        join(full, sizeof(full), out, "files/bin/tool");
        CHECK(am_path_exists(full));
    }
    for (i = 1; i <= 7; i++) {
        char bad[AM_MAX_PATH], badout[AM_MAX_PATH];
        join(bad, sizeof(bad), g_root, "bad.tar.gz");
        unlink(bad);
        make_tar(bad, i);
        join(badout, sizeof(badout), g_root, "extract-bad");
        am_rm_rf(badout);
        am_error_clear(&err);
        CHECK(am_tar_extract_gz(&g_ctx, bad, badout, &res, &err) != 0);
    }
    am_error_clear(&err);
    CHECK(am_tar_check_name("files/ok", out, sizeof(out), &err) == 0);
    CHECK(am_tar_check_name("../x", out, sizeof(out), &err) != 0);
    CHECK(am_tar_check_name("/x", out, sizeof(out), &err) != 0);
    CHECK(am_tar_check_name("other/x", out, sizeof(out), &err) != 0);
}

static void test_manifest(void)
{
    char path[AM_MAX_PATH], out[AM_MAX_PATH], full[AM_MAX_PATH];
    am_error err;
    am_extract_result res;
    json_t *manifest;

    join(path, sizeof(path), g_root, "manifest.tar.gz");
    make_tar(path, 0);
    join(out, sizeof(out), g_root, "extract-manifest");
    am_rm_rf(out);
    am_error_clear(&err);
    CHECK(am_tar_extract_gz(&g_ctx, path, out, &res, &err) == 0);
    manifest = am_manifest_build(out, "test.addon", "1.0.0", &err);
    CHECK(manifest != NULL);
    if (!manifest)
        return;
    am_error_clear(&err);
    CHECK(am_manifest_verify(out, manifest, &err) == 0);
    join(full, sizeof(full), out, "files/bin/tool");
    write_text(full, "#!/bin/sh\necho tampered\n");
    am_error_clear(&err);
    CHECK(am_manifest_verify(out, manifest, &err) != 0);
    CHECK(!strcmp(err.code, E_HASH));
    json_decref(manifest);
}

static void test_state_journal(void)
{
    am_error err;
    json_t *state;
    json_t *req;
    json_t *job;
    char statepath[AM_MAX_PATH];
    char *buf;
    size_t len;

    am_error_clear(&err);
    state = am_state_load(&g_ctx, &err);
    CHECK(state != NULL);
    if (state)
        json_decref(state);
    join(statepath, sizeof(statepath), g_state_root(), "state.json");
    CHECK(am_read_file(statepath, &buf, &len, 1024 * 1024) == 0);
    if (buf) {
        if (len > 2)
            buf[len / 2] ^= 0x01;
        CHECK(am_write_file_atomic(statepath, buf, len, 0600) == 0);
        free(buf);
        am_error_clear(&err);
        CHECK(am_state_load(&g_ctx, &err) == NULL);
        CHECK(!strcmp(err.code, E_STATE_CORRUPT));
    }
    /* Rebuild a clean state and test interrupted job recovery. */
    unlink(statepath);
    am_error_clear(&err);
    state = am_state_load(&g_ctx, &err);
    CHECK(state != NULL);
    if (state)
        json_decref(state);
    req = json_pack("{s:s}", "op", "start");
    job = am_job_create(&g_ctx, "start", req, &err);
    json_decref(req);
    CHECK(job != NULL);
    if (err.set)
        fprintf(stderr, "job create: %s: %s\n", err.code, err.message);
    if (job) {
        const char *jid = am_json_str(job, "id");
        char idcopy[96];
        snprintf(idcopy, sizeof(idcopy), "%s", jid);
        json_decref(job);
        am_job_update(&g_ctx, idcopy, "running", "applying", 0.5, 0, NULL, NULL, &err);
        am_job_recover(&g_ctx, &err);
        job = am_job_load(&g_ctx, idcopy, &err);
        CHECK(job && !strcmp(am_json_str(job, "state"), "interrupted"));
        if (job)
            json_decref(job);
        {
            char jpath[AM_MAX_PATH];
            char *jbuf = NULL;
            size_t jlen = 0;
            snprintf(jpath, sizeof(jpath), "%s/jobs/%s.json", g_ctx.state_root,
                     idcopy);
            CHECK(am_read_file(jpath, &jbuf, &jlen, 1024 * 1024) == 0);
            if (jbuf && jlen > 2) {
                jbuf[jlen / 2] ^= 0x01;
                CHECK(am_write_file_atomic(jpath, jbuf, jlen, 0600) == 0);
                am_error_clear(&err);
                CHECK(am_job_load(&g_ctx, idcopy, &err) == NULL);
                CHECK(!strcmp(err.code, E_STATE_CORRUPT));
            }
            free(jbuf);
        }
    }
    /* malformed job checksum */
    {
        char *files[1] = { NULL };
        (void)files;
    }
}

static const char *g_state_root(void)
{
    return g_ctx.state_root;
}

static void test_protocol(void)
{
    int sv[2];
    char request[256];
    char response[4096];
    ssize_t n;
    json_t *doc;
    json_error_t jerr;

    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    snprintf(request, sizeof(request),
             "{\"op\":\"status\",\"request_id\":\"req-test\"}\n");
    CHECK(write(sv[1], request, strlen(request)) == (ssize_t)strlen(request));
    shutdown(sv[1], SHUT_WR);
    am_handle_connection(&g_ctx, sv[0]);
    n = read(sv[1], response, sizeof(response) - 1);
    CHECK(n > 0);
    if (n > 0) {
        response[n] = '\0';
        doc = json_loads(response, JSON_REJECT_DUPLICATES, &jerr);
        CHECK(json_is_object(doc));
        CHECK(am_json_bool_default(doc, "ok", 0));
        if (doc && !am_json_bool_default(doc, "ok", 0))
            fprintf(stderr, "status response: %s\n", response);
        CHECK(!strcmp(am_json_str(doc, "request_id"), "req-test"));
        json_decref(doc);
    }
    close(sv[0]);
    close(sv[1]);
    /* bad JSON gets an error envelope */
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    CHECK(write(sv[1], "{bad\n", 5) == 5);
    shutdown(sv[1], SHUT_WR);
    am_handle_connection(&g_ctx, sv[0]);
    n = read(sv[1], response, sizeof(response) - 1);
    CHECK(n > 0);
    if (n > 0) {
        response[n] = '\0';
        doc = json_loads(response, JSON_REJECT_DUPLICATES, &jerr);
        CHECK(doc && !am_json_bool_default(doc, "ok", 1));
        if (doc)
            json_decref(doc);
    }
    close(sv[0]);
    close(sv[1]);
}

static void test_typed_rejection(void)
{
    am_error err;
    char conf[AM_MAX_PATH];
    json_t *dns = json_object();
    json_t *fw = json_object();
    json_t *rules = json_array();
    json_t *rule = json_object();

    json_object_set_new(dns, "ownership", json_pack("[s]", "test.lan"));
    json_object_set_new(dns, "records", json_array());
    json_object_set_new(dns, "forwarders", json_array());

    json_object_set_new(rule, "op", json_string("open_wan_port"));
    json_object_set_new(rule, "protocol", json_string("tcp"));
    json_object_set_new(rule, "port", json_integer(8080));
    json_object_set_new(rule, "family", json_string("ipv4"));
    json_object_set_new(rule, "consent", json_string("step_up"));
    json_array_append_new(rules, rule);
    json_object_set_new(fw, "wan_exposure", json_true());
    json_object_set_new(fw, "rules", rules);

    join(conf, sizeof(conf), g_root, "dnsmasq.conf");
    write_text(conf, "conf-dir=/nonexistent\n");
    snprintf(g_ctx.settings.dnsmasq_conf, sizeof(g_ctx.settings.dnsmasq_conf),
             "%s", conf);
    am_error_clear(&err);
    CHECK(am_dns_apply(&g_ctx, "test.addon", dns, &err) != 0);
    if (strcmp(err.code, E_DNS_APPLY))
        fprintf(stderr, "dns error: %s: %s\n", err.code, err.message);
    CHECK(!strcmp(err.code, E_DNS_APPLY));
    json_decref(dns);
    g_ctx.settings.allow_wan_exposure = 0;
    am_error_clear(&err);
    CHECK(am_firewall_apply(&g_ctx, "test.addon", fw, 0, &err) != 0);
    CHECK(!strcmp(err.code, E_PERMISSION));
    json_decref(fw);
}

static char g_prog[AM_MAX_PATH];

static void test_cli_rc_json(void)
{
    char sock[AM_MAX_PATH], daemon[AM_MAX_PATH];
    pid_t pid;
    int status;
    int i;

    if (geteuid() != 0) {
        printf("SKIP cli rc json test (not root)\n");
        return;
    }
    snprintf(daemon, sizeof(daemon), "%s", g_prog);
    {
        char *slash = strrchr(daemon, '/');
        if (slash)
            snprintf(slash + 1, sizeof(daemon) - (size_t)(slash + 1 - daemon),
                     "addon-manager");
        else
            snprintf(daemon, sizeof(daemon), "host/addon-manager");
    }
    join(sock, sizeof(sock), g_root, "rc.sock");
    pid = fork();
    if (pid == 0) {
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, 2);
            close(devnull);
        }
        execl(daemon, "addon-managerd", "--daemon", "--root", g_root,
              "--storage", g_storage, "--socket", sock, NULL);
        _exit(127);
    }
    CHECK(pid > 0);
    for (i = 0; i < 100; i++) {
        if (am_path_exists(sock))
            break;
        am_sleep_ms(20);
    }
    CHECK(am_path_exists(sock));
    if (!am_path_exists(sock)) {
        kill(pid, SIGTERM);
        waitpid(pid, &status, 0);
        return;
    }
    {
        char secret[AM_MAX_PATH];
        char errbuf[256] = "";
        int hstatus = 0;
        char *state;
        char *read;
        char *exec;
        json_t *doc;
        json_error_t jerr;
        snprintf(secret, sizeof(secret), "%s/httpd-csrf.key", g_ctx.state_root);
        state = am_http_state(sock, "cookie=test", secret, 0, 1, &hstatus,
                              errbuf, sizeof(errbuf));
        CHECK(state != NULL);
        if (state) {
            doc = json_loads(state, JSON_REJECT_DUPLICATES, &jerr);
            CHECK(doc && json_is_object(json_object_get(doc, "manager")));
            CHECK(doc && json_is_object(json_object_get(doc, "capabilities")));
            if (doc) json_decref(doc);
            free(state);
        }
        read = am_http_read(sock, "settings.get", NULL, &hstatus, errbuf,
                            sizeof(errbuf));
        CHECK(read != NULL);
        if (read) {
            doc = json_loads(read, JSON_REJECT_DUPLICATES, &jerr);
            CHECK(doc && json_is_object(json_object_get(doc, "settings")));
            if (doc) json_decref(doc);
            free(read);
        }
        exec = am_http_execute(sock,
                               "{\"op\":\"settings.set\",\"settings\":{\"safe_mode\":false}}",
                               1, &hstatus, errbuf, sizeof(errbuf));
        CHECK(exec != NULL && hstatus == 200);
        if (exec) {
            doc = json_loads(exec, JSON_REJECT_DUPLICATES, &jerr);
            CHECK(doc && am_json_bool_default(doc, "ok", 0));
            if (doc) json_decref(doc);
            free(exec);
        }
        exec = am_http_execute(sock, "{\"op\":\"gate\"}", 1, &hstatus,
                               errbuf, sizeof(errbuf));
        CHECK(exec != NULL && hstatus == 400);
        if (exec) {
            doc = json_loads(exec, JSON_REJECT_DUPLICATES, &jerr);
            CHECK(doc && !am_json_bool_default(doc, "ok", 1));
            CHECK(doc && !strcmp(am_json_str(json_object_get(doc, "error"), "code"),
                                 E_INVALID));
            if (doc) json_decref(doc);
            free(exec);
        }
    }
    {
        int pipefd[2];
        pid_t cli;
        char out[8192];
        ssize_t n;
        json_t *doc = NULL;
        json_error_t jerr;
        CHECK(pipe(pipefd) == 0);
        cli = fork();
        if (cli == 0) {
            dup2(pipefd[1], 1);
            close(pipefd[0]);
            close(pipefd[1]);
            execl(daemon, "addon-manager", "--socket", sock, "gate",
                  "{\"op\":\"gate\",\"request_id\":\"rc-gate\"}", NULL);
            _exit(127);
        }
        close(pipefd[1]);
        n = read(pipefd[0], out, sizeof(out) - 1);
        close(pipefd[0]);
        if (n > 0) {
            out[n] = '\0';
            doc = json_loads(out, JSON_REJECT_DUPLICATES, &jerr);
        }
        waitpid(cli, &status, 0);
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        CHECK(doc != NULL);
        if (doc) {
            CHECK(am_json_bool_default(doc, "ok", 0));
            CHECK(am_json_bool_default(json_object_get(doc, "data"), "allow", 0));
            CHECK(!strcmp(am_json_str(doc, "request_id"), "rc-gate"));
            json_decref(doc);
        }
        /* rc also forwards a prebuilt settings.set JSON body. */
        {
            int p2[2];
            char out2[8192];
            ssize_t n2;
            json_t *doc2 = NULL;
            CHECK(pipe(p2) == 0);
            cli = fork();
            if (cli == 0) {
                dup2(p2[1], 1);
                close(p2[0]);
                close(p2[1]);
                execl(daemon, "addon-manager", "--socket", sock, "settings.set",
                      "{\"op\":\"settings.set\",\"settings\":{\"safe_mode\":false}}",
                      NULL);
                _exit(127);
            }
            close(p2[1]);
            n2 = read(p2[0], out2, sizeof(out2) - 1);
            close(p2[0]);
            if (n2 > 0) {
                out2[n2] = '\0';
                doc2 = json_loads(out2, JSON_REJECT_DUPLICATES, &jerr);
            }
            waitpid(cli, &status, 0);
            CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
            CHECK(doc2 && am_json_bool_default(doc2, "ok", 0));
            if (doc2) json_decref(doc2);
        }
    }
    kill(pid, SIGTERM);
    waitpid(pid, &status, 0);
}

static void test_adapters(void)
{
    am_error err;
    char statuspath[AM_MAX_PATH], conf[AM_MAX_PATH], includefile[AM_MAX_PATH];
    json_t *dns = json_object();
    json_t *records = json_array();
    json_t *record = json_object();
    json_t *fw = json_object();
    json_t *rules = json_array();
    json_t *rule = json_object();

    join(statuspath, sizeof(statuspath), g_root, "opkg-status");
    write_text(statuspath, "Package: test\n");
    chmod(statuspath, 0666);
    snprintf(g_ctx.settings.opkg_status, sizeof(g_ctx.settings.opkg_status),
             "%s", statuspath);
    snprintf(g_ctx.settings.opkg_lock, sizeof(g_ctx.settings.opkg_lock),
             "%s/opkg.lock", g_root);
    g_ctx.settings.dry_run = 0;
    am_error_clear(&err);
    CHECK(am_opkg_check_trust(&g_ctx, &err) != 0);
    CHECK(!strcmp(err.code, E_PERMISSION));
    chmod(statuspath, 0644);
    am_error_clear(&err);
    CHECK(am_opkg_check_trust(&g_ctx, &err) == 0);
    g_ctx.settings.dry_run = 1;

    join(conf, sizeof(conf), g_root, "dnsmasq.conf");
    {
        char text[AM_MAX_PATH + 32];
        snprintf(text, sizeof(text), "conf-dir=%s\n",
                 g_ctx.settings.dns_include_dir);
        write_text(conf, text);
    }
    snprintf(g_ctx.settings.dnsmasq_conf, sizeof(g_ctx.settings.dnsmasq_conf),
             "%s", conf);
    json_object_set_new(dns, "ownership", json_pack("[s]", "test.lan"));
    json_object_set_new(record, "op", json_string("host_record"));
    json_object_set_new(record, "name", json_string("test.lan"));
    json_object_set_new(record, "type", json_string("A"));
    json_object_set_new(record, "value", json_string("{{router.lan_ip}}"));
    json_object_set_new(record, "ttl", json_integer(300));
    json_array_append_new(records, record);
    json_object_set_new(dns, "records", records);
    json_object_set_new(dns, "forwarders", json_array());
    setenv("ADDON_MANAGER_LAN_IP", "192.168.1.1", 1);
    am_error_clear(&err);
    CHECK(am_dns_apply(&g_ctx, "test.addon", dns, &err) == 0);
    snprintf(includefile, sizeof(includefile), "%s/test.addon.conf",
             g_ctx.settings.dns_include_dir);
    CHECK(am_path_exists(includefile));
    CHECK(am_dns_remove(&g_ctx, "test.addon", &err) == 0);
    json_decref(dns);

    json_object_set_new(fw, "wan_exposure", json_false());
    json_object_set_new(rule, "op", json_string("open_lan_port"));
    json_object_set_new(rule, "protocol", json_string("tcp"));
    json_object_set_new(rule, "port", json_integer(9091));
    json_object_set_new(rule, "family", json_string("ipv4"));
    json_array_append_new(rules, rule);
    json_object_set_new(fw, "rules", rules);
    am_error_clear(&err);
    CHECK(am_firewall_apply(&g_ctx, "test.addon", fw, 0, &err) == 0);
    json_decref(fw);
    {
        json_t *bad = json_object();
        json_t *badrules = json_array();
        json_t *badrule = json_object();
        json_object_set_new(badrule, "op", json_string("open_lan_port"));
        json_object_set_new(badrule, "args", json_string("-A INPUT -j ACCEPT"));
        json_array_append_new(badrules, badrule);
        json_object_set_new(bad, "wan_exposure", json_false());
        json_object_set_new(bad, "rules", badrules);
        am_error_clear(&err);
        CHECK(am_firewall_apply(&g_ctx, "test.addon", bad, 0, &err) != 0);
        CHECK(!strcmp(err.code, E_INVALID));
        json_decref(bad);
    }
}

static void test_net(void)
{
    char script[AM_MAX_PATH], dst[AM_MAX_PATH];
    am_error err;
    char *data = NULL;
    size_t len = 0;

    join(script, sizeof(script), g_root, "fake-curl.sh");
    {
        const char *body =
            "#!/bin/sh\n"
            "out=\"\"\n"
            "while [ $# -gt 0 ]; do\n"
            "  if [ \"$1\" = \"--output\" ]; then out=\"$2\"; shift; fi\n"
            "  shift\n"
            "done\n"
            "printf downloaded > \"$out\"\n"
            "echo https://example.invalid/artifact\n";
        write_text(script, body);
        chmod(script, 0755);
    }
    setenv("ADDON_MANAGER_CURL_BIN", script, 1);
    setenv("ADDON_MANAGER_ALLOWED_HOSTS", "example.invalid", 1);
    join(dst, sizeof(dst), g_root, "download.bin");
    am_error_clear(&err);
    CHECK(am_http_get_to_file(&g_ctx, "http://example.invalid/x", dst, 1024,
                              &err) != 0);
    CHECK(!strcmp(err.code, E_INVALID));
    am_error_clear(&err);
    CHECK(am_http_get_to_file(&g_ctx, "https://example.invalid/x", dst, 1024,
                              &err) == 0);
    CHECK(am_read_file(dst, &data, &len, 1024) == 0);
    CHECK(data && !strcmp(data, "downloaded"));
    free(data);
    unsetenv("ADDON_MANAGER_CURL_BIN");
    unsetenv("ADDON_MANAGER_ALLOWED_HOSTS");
    am_error_clear(&err);
    CHECK(am_http_get_to_file(&g_ctx, "https://example.invalid/x", dst, 1024,
                              &err) != 0);
    CHECK(!strcmp(err.code, E_PERMISSION));
}

static void test_entware(void)
{
    am_error err;
    json_t *req;
    json_t *data;
    char statuspath[AM_MAX_PATH];

    join(statuspath, sizeof(statuspath), g_root, "entware-status");
    write_text(statuspath, "Package: base\n");
    chmod(statuspath, 0644);
    snprintf(g_ctx.settings.opkg_status, sizeof(g_ctx.settings.opkg_status),
             "%s", statuspath);
    snprintf(g_ctx.settings.opkg_lock, sizeof(g_ctx.settings.opkg_lock),
             "%s/opkg.lock", g_root);
    {
        char rel[AM_MAX_PATH];
        join(rel, sizeof(rel), g_storage, "releases/test.addon");
        am_rm_rf(rel);
    }
    g_ctx.settings.dry_run = 0;
    req = json_pack("{s:s}", "op", "entware.adopt");
    am_error_clear(&err);
    data = am_api_execute(&g_ctx, req, &err);
    CHECK(data != NULL && !strcmp(am_json_str(data, "state"), "adopted"));
    if (data) json_decref(data);
    json_decref(req);
    req = json_pack("{s:s}", "op", "entware.repair");
    am_error_clear(&err);
    data = am_api_execute(&g_ctx, req, &err);
    CHECK(data != NULL);
    if (data) json_decref(data);
    json_decref(req);
    req = json_pack("{s:s,s:{s:b,s:s}}", "op", "entware.remove",
                    "consent", "accepted", 1, "typed", "REMOVE");
    am_error_clear(&err);
    data = am_api_execute(&g_ctx, req, &err);
    CHECK(data != NULL && !strcmp(am_json_str(data, "state"), "not_managed"));
    if (data) json_decref(data);
    json_decref(req);
    req = json_pack("{s:s}", "op", "entware.bootstrap");
    am_error_clear(&err);
    data = am_api_execute(&g_ctx, req, &err);
    CHECK(data == NULL && !strcmp(err.code, E_NOT_FOUND));
    json_decref(req);
    g_ctx.settings.dry_run = 1;
    snprintf(g_ctx.settings.opkg_status, sizeof(g_ctx.settings.opkg_status),
             "/opt/lib/opkg/status");
    snprintf(g_ctx.settings.opkg_lock, sizeof(g_ctx.settings.opkg_lock),
             "/opt/lib/opkg/lock");
    printf("NOTE: entware.bootstrap verifies a signed payload but /opt activation requires the hardware gate\n");
}

static void test_icon(void)
{
    unsigned char png[64];
    size_t n = 0;
    am_error err;

    memcpy(png + n, "\x89PNG\r\n\x1a\n", 8);
    n += 8;
    png[n++] = 0; png[n++] = 0; png[n++] = 0; png[n++] = 13;
    memcpy(png + n, "IHDR", 4); n += 4;
    png[n++] = 0; png[n++] = 0; png[n++] = 0; png[n++] = 128;
    png[n++] = 0; png[n++] = 0; png[n++] = 0; png[n++] = 128;
    png[n++] = 8; png[n++] = 6; png[n++] = 0; png[n++] = 0; png[n++] = 0;
    png[n++] = 0; png[n++] = 0; png[n++] = 0; png[n++] = 0;
    png[n++] = 0; png[n++] = 0; png[n++] = 0; png[n++] = 0;
    memcpy(png + n, "IEND", 4); n += 4;
    png[n++] = 0; png[n++] = 0; png[n++] = 0; png[n++] = 0;
    am_error_clear(&err);
    CHECK(am_icon_validate_buf(png, n, &err) == 0);
    memcpy(png + n - 8, "acTL", 4);
    am_error_clear(&err);
    CHECK(am_icon_validate_buf(png, n, &err) != 0);
    memcpy(png + n - 8, "IEND", 4);
    am_error_clear(&err);
    CHECK(am_icon_validate_buf(png, n + 1, &err) != 0);
}

static json_t *build_revocation(const char *version, long long serial,
                                const char *severity, const char *action,
                                const char *generated, const char *expires)
{
    json_t *doc = json_object();
    json_t *rev = json_object();
    json_t *revs = json_array();
    char *canon = NULL;
    size_t canonlen = 0;
    unsigned char *sig = malloc(128);
    size_t siglen = 128;
    EVP_MD_CTX *md = EVP_MD_CTX_new();
    am_error err;
    const char *domain = "ASUSWRT-MERLIN-ADDONS/REVOCATIONS/V1\n";

    am_error_clear(&err);
    json_object_set_new(rev, "id", json_string("test.addon"));
    json_object_set_new(rev, "publisher", json_string("Test"));
    json_object_set_new(rev, "versions", json_pack("[s]", version));
    json_object_set_new(rev, "severity", json_string(severity));
    json_object_set_new(rev, "reason", json_string("security"));
    json_object_set_new(rev, "summary", json_string("test revocation"));
    json_object_set_new(rev, "action", json_string(action));
    json_object_set_new(rev, "issued", json_string(generated));
    json_array_append_new(revs, rev);
    json_object_set_new(doc, "schema", json_integer(1));
    json_object_set_new(doc, "line", json_string("3006"));
    json_object_set_new(doc, "channel", json_string("stable"));
    json_object_set_new(doc, "serial", json_integer(serial));
    json_object_set_new(doc, "generated", json_string(generated));
    json_object_set_new(doc, "expires", json_string(expires));
    json_object_set_new(doc, "key_id", json_string("test-key"));
    json_object_set_new(doc, "revocations", revs);
    if (am_canonical_json(doc, &canon, &canonlen, &err) != 0) {
        json_decref(doc);
        return NULL;
    }
    {
        unsigned char *msg = malloc(strlen(domain) + canonlen);
        memcpy(msg, domain, strlen(domain));
        memcpy(msg + strlen(domain), canon, canonlen);
        EVP_DigestSignInit(md, NULL, NULL, NULL, g_key);
        EVP_DigestSign(md, sig, &siglen, msg, strlen(domain) + canonlen);
        free(msg);
    }
    free(canon);
    EVP_MD_CTX_free(md);
    {
        char *b64 = am_base64_encode(sig, siglen);
        json_object_set_new(doc, "signature", json_string(b64));
        free(b64);
    }
    free(sig);
    return doc;
}

static void store_revocation(const char *version, long long serial,
                              const char *severity, const char *action,
                              const char *ts, const char *exp)
{
    json_t *doc, *out = NULL;
    am_error err;
    char *dump;

    doc = build_revocation(version, serial, severity, action, ts, exp);
    CHECK(doc != NULL);
    dump = doc ? json_dumps(doc, JSON_COMPACT) : NULL;
    am_error_clear(&err);
    CHECK(dump && am_revocations_verify_bytes(&g_ctx, "3006", "stable", dump,
                                              strlen(dump), &out, &err) == 0);
    free(dump);
    if (out) {
        CHECK(am_revocations_store(&g_ctx, out, &err) == 0);
        json_decref(out);
    }
    json_decref(doc);
}

static void test_revocation(void)
{
    char ts[32], exp[32];
    struct tm tm;
    time_t now = time(NULL);
    json_t *doc, *out = NULL;
    am_error err;
    char *dump;

    gmtime_r(&now, &tm);
    strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%SZ", &tm);
    tm.tm_mday += 20;
    strftime(exp, sizeof(exp), "%Y-%m-%dT%H:%M:%SZ", &tm);
    doc = build_revocation("9.9.9", 1, "critical", "stop_and_block", ts, exp);
    CHECK(doc != NULL);
    dump = doc ? json_dumps(doc, JSON_COMPACT) : NULL;
    am_error_clear(&err);
    CHECK(dump && am_revocations_verify_bytes(&g_ctx, "3006", "stable", dump,
                                              strlen(dump), &out, &err) == 0);
    free(dump);
    if (out) {
        CHECK(am_revocations_store(&g_ctx, out, &err) == 0);
        json_decref(out);
    }
    am_error_clear(&err);
    CHECK(am_revocation_check(&g_ctx, "test.addon", "9.9.9", NULL, 0, &err) != 0);
    CHECK(!strcmp(err.code, E_REVOKED));
    am_error_clear(&err);
    CHECK(am_revocation_check(&g_ctx, "test.addon", "1.0.0", NULL, 0, &err) == 0);
    json_decref(doc);

    store_revocation("8.8.8", 2, "low", "warn", ts, exp);
    am_error_clear(&err);
    CHECK(am_revocation_check_for(&g_ctx, "test.addon", "8.8.8",
                                  AM_REVOCATION_INSTALL, NULL, 0, &err) != 0);
    CHECK(!strcmp(err.code, E_REVOKED));
    am_error_clear(&err);
    CHECK(am_revocation_check_for(&g_ctx, "test.addon", "8.8.8",
                                  AM_REVOCATION_UPDATE, NULL, 0, &err) != 0);
    CHECK(!strcmp(err.code, E_REVOKED));
    am_error_clear(&err);
    CHECK(am_revocation_check_for(&g_ctx, "test.addon", "8.8.8",
                                  AM_REVOCATION_START, NULL, 0, &err) == 0);
    CHECK(am_revocation_check(&g_ctx, "test.addon", "8.8.8", NULL, 0, &err) != 0);
    CHECK(!strcmp(err.code, E_REVOKED));

    store_revocation("7.7.7", 3, "high", "block_update", ts, exp);
    am_error_clear(&err);
    CHECK(am_revocation_check_for(&g_ctx, "test.addon", "7.7.7",
                                  AM_REVOCATION_INSTALL, NULL, 0, &err) != 0);
    CHECK(!strcmp(err.code, E_REVOKED));
    am_error_clear(&err);
    CHECK(am_revocation_check_for(&g_ctx, "test.addon", "7.7.7",
                                  AM_REVOCATION_UPDATE, NULL, 0, &err) != 0);
    CHECK(!strcmp(err.code, E_REVOKED));
    am_error_clear(&err);
    CHECK(am_revocation_check_for(&g_ctx, "test.addon", "7.7.7",
                                  AM_REVOCATION_START, NULL, 0, &err) == 0);
    CHECK(am_revocation_check(&g_ctx, "test.addon", "7.7.7", NULL, 0, &err) != 0);
    CHECK(!strcmp(err.code, E_REVOKED));

    store_revocation("6.6.6", 4, "critical", "block_install", ts, exp);
    am_error_clear(&err);
    CHECK(am_revocation_check_for(&g_ctx, "test.addon", "6.6.6",
                                  AM_REVOCATION_INSTALL, NULL, 0, &err) != 0);
    CHECK(!strcmp(err.code, E_REVOKED));
    am_error_clear(&err);
    CHECK(am_revocation_check_for(&g_ctx, "test.addon", "6.6.6",
                                  AM_REVOCATION_UPDATE, NULL, 0, &err) != 0);
    CHECK(!strcmp(err.code, E_REVOKED));
    am_error_clear(&err);
    CHECK(am_revocation_check_for(&g_ctx, "test.addon", "6.6.6",
                                  AM_REVOCATION_START, NULL, 0, &err) == 0);

    store_revocation("5.5.5", 5, "critical", "stop_and_block", ts, exp);
    am_error_clear(&err);
    CHECK(am_revocation_check_for(&g_ctx, "test.addon", "5.5.5",
                                  AM_REVOCATION_START, NULL, 0, &err) != 0);
    CHECK(!strcmp(err.code, E_REVOKED));
}

static void test_key_roles(void)
{
    unsigned char pub[32];
    size_t publen = sizeof(pub);
    char *b64;
    char path[AM_MAX_PATH];
    char json[512];
    am_error err;

    CHECK(EVP_PKEY_get_raw_public_key(g_key, pub, &publen) == 1);
    b64 = am_base64_encode(pub, sizeof(pub));
    CHECK(b64 != NULL);
    snprintf(json, sizeof(json),
             "{\"key_id\":\"role-key\",\"alg\":\"Ed25519\",\"roles\":[\"artifact\"],\"public_key\":\"%s\"}",
             b64 ? b64 : "");
    join(path, sizeof(path), g_keys, "role-key.json");
    write_text(path, json);
    free(b64);
    am_error_clear(&err);
    CHECK(am_key_lookup_public_role(&g_ctx, "role-key", "artifact", pub) == 1);
    CHECK(am_key_lookup_public_role(&g_ctx, "role-key", "index", pub) == 0);
}

static int ar_member(FILE *fp, const char *name, const unsigned char *data,
                     size_t len)
{
    char hdr[61];
    memset(hdr, ' ', 60);
    hdr[60] = '\n';
    snprintf(hdr, 16, "%s/", name);
    snprintf(hdr + 16, 12, "%lld", 0LL);
    snprintf(hdr + 28, 6, "%d", 0);
    snprintf(hdr + 34, 6, "%d", 0);
    snprintf(hdr + 40, 8, "%o", 0100644);
    snprintf(hdr + 48, 10, "%zu", len);
    hdr[58] = '`';
    hdr[59] = '\n';
    if (fwrite(hdr, 1, 60, fp) != 60 || fwrite(data, 1, len, fp) != len)
        return -1;
    if ((len & 1) && fputc('\n', fp) == EOF)
        return -1;
    return 0;
}

static int make_ipk(const char *path, int forbidden)
{
    char tar[AM_MAX_PATH];
    gzFile gz;
    char *data = NULL;
    size_t len = 0;
    FILE *fp;
    const unsigned char debian[] = "2.0\n";

    join(tar, sizeof(tar), g_root, "ipk-data.tar.gz");
    unlink(tar);
    gz = gzopen(tar, "wb");
    if (!gz)
        return -1;
    if (forbidden == 2)
        tar_add(gz, "opt//etc/init.d/S99evil", 0755, "#!/bin/sh\n", '0', NULL);
    else if (forbidden == 3)
        tar_add(gz, "opt/etc/init.d/./S99evil", 0755, "#!/bin/sh\n", '0', NULL);
    else if (forbidden == 4)
        tar_add(gz, "opt/etc/init.d/S99evil", 0777, NULL, '2',
                "/opt/lib/libnano.so");
    else if (forbidden)
        tar_add(gz, "opt/etc/init.d/S99evil", 0755, "#!/bin/sh\n", '0', NULL);
    else
        tar_add(gz, "opt/lib/libnano.so", 0644, "nano", '0', NULL);
    {
        char zero[1024] = {0};
        gzwrite(gz, zero, sizeof(zero));
    }
    gzclose(gz);
    if (am_read_file(tar, &data, &len, 1024 * 1024) != 0) {
        fprintf(stderr, "ipk data read failed for %s: %s\n", tar, strerror(errno));
        return -1;
    }
    fp = fopen(path, "wb");
    if (!fp) {
        free(data);
        return -1;
    }
    fwrite("!<arch>\n", 1, 8, fp);
    ar_member(fp, "debian-binary", debian, sizeof(debian) - 1);
    ar_member(fp, "data.tar.gz", (unsigned char *)data, len);
    fclose(fp);
    free(data);
    unlink(tar);
    return 0;
}

static json_t *find_pkg(json_t *arr, const char *name)
{
    size_t i;
    for (i = 0; json_is_array(arr) && i < json_array_size(arr); i++)
        if (!strcmp(am_json_str(json_array_get(arr, i), "name"), name))
            return json_array_get(arr, i);
    return NULL;
}

static void test_settings_reauth(void)
{
    am_error err;
    json_t *req, *data, *token;
    const char *tok;

    g_ctx.settings.allow_wan_exposure = 0;
    req = json_pack("{s:s,s:{s:b}}", "op", "settings.set",
                    "settings", "allow_wan_exposure", 1);
    am_error_clear(&err);
    data = am_api_execute(&g_ctx, req, &err);
    CHECK(data == NULL && !strcmp(err.code, E_PERMISSION));
    CHECK(g_ctx.settings.allow_wan_exposure == 0);
    json_decref(req);

    req = json_pack("{s:s,s:{s:b,s:i}}", "op", "settings.set",
                    "settings", "allow_wan_exposure", 1,
                    "refresh_hours", 0);
    am_error_clear(&err);
    data = am_api_execute(&g_ctx, req, &err);
    CHECK(data == NULL);
    CHECK(g_ctx.settings.allow_wan_exposure == 0);
    json_decref(req);

    req = json_pack("{s:s,s:s}", "op", "reauth", "password", "secret");
    am_error_clear(&err);
    token = am_api_execute(&g_ctx, req, &err);
    json_decref(req);
    CHECK(token != NULL);
    if (!token)
        return;
    tok = am_json_str(token, "reauth_token");
    req = json_pack("{s:s,s:{s:b},s:s}", "op", "settings.set",
                    "settings", "allow_wan_exposure", 1,
                    "reauth_token", tok);
    am_error_clear(&err);
    data = am_api_execute(&g_ctx, req, &err);
    if (!data) fprintf(stderr, "settings reauth error: %s: %s\n", err.code, err.message);
    CHECK(data != NULL);
    CHECK(g_ctx.settings.allow_wan_exposure == 1);
    if (data) json_decref(data);
    json_decref(req);
    json_decref(token);
    g_ctx.settings.allow_wan_exposure = 0;
}

static void test_raw_external(void)
{
    char good[AM_MAX_PATH], bad[AM_MAX_PATH], bypass[AM_MAX_PATH];
    char dotpath[AM_MAX_PATH], linkpath[AM_MAX_PATH], sha[65];
    char statuspath[AM_MAX_PATH];
    char infodir[AM_MAX_PATH], infolist[AM_MAX_PATH];
    unsigned char raw[32];
    am_error err;
    json_t *req, *data, *token;

    join(good, sizeof(good), g_root, "raw-good.ipk");
    join(bad, sizeof(bad), g_root, "raw-bad.ipk");
    join(bypass, sizeof(bypass), g_root, "raw-bypass.ipk");
    join(dotpath, sizeof(dotpath), g_root, "raw-dotpath.ipk");
    join(linkpath, sizeof(linkpath), g_root, "raw-linkpath.ipk");
    snprintf(g_ctx.settings.opkg_lock, sizeof(g_ctx.settings.opkg_lock),
             "%s/opkg.lock", g_root);
    CHECK(make_ipk(good, 0) == 0);
    CHECK(make_ipk(bad, 1) == 0);
    CHECK(make_ipk(bypass, 2) == 0);
    CHECK(make_ipk(dotpath, 3) == 0);
    CHECK(make_ipk(linkpath, 4) == 0);
    am_error_clear(&err);
    CHECK(am_ipk_has_init_scripts(&g_ctx, bypass, &err) == 1);
    am_error_clear(&err);
    CHECK(am_ipk_has_init_scripts(&g_ctx, dotpath, &err) == 1);
    am_error_clear(&err);
    CHECK(am_ipk_has_init_scripts(&g_ctx, linkpath, &err) == 1);
    am_sha256_file(good, raw, NULL, &err);
    am_sha256_hex(raw, sha);
    {
        char dst[AM_MAX_PATH];
        snprintf(dst, sizeof(dst), "%s/cache/artifacts/%s", g_storage, sha);
        if (am_copy_file(good, dst, 0600) != 0)
            fprintf(stderr, "raw copy failed: %s\n", strerror(errno));
        CHECK(am_copy_file(good, dst, 0600) == 0);
    }
    req = json_pack("{s:s,s:s}", "op", "reauth", "password", "secret");
    am_error_clear(&err);
    token = am_api_execute(&g_ctx, req, &err);
    json_decref(req);
    CHECK(token != NULL);
    if (!token)
        return;
    {
        const char *tok = am_json_str(token, "reauth_token");
        req = json_pack("{s:s,s:s,s:s,s:s,s:{s:b,s:s},s:s}",
                        "op", "raw.install", "name", "nano", "ipk_sha256", sha,
                        "idempotency_key", "raw-1", "consent", "accepted", 1,
                        "typed", "RAW", "reauth_token", tok);
        am_error_clear(&err);
        data = am_api_execute(&g_ctx, req, &err);
        if (!data)
            fprintf(stderr, "raw install error: %s: %s\n", err.code, err.message);
        CHECK(data != NULL);
        if (data) json_decref(data);
        json_decref(req);
    }
    {
        char dst[AM_MAX_PATH];
        const char *tok = am_json_str(token, "reauth_token");
        snprintf(dst, sizeof(dst), "%s/cache/artifacts/%s", g_storage, sha);
        CHECK(am_copy_file(good, dst, 0600) == 0);
        {
            FILE *hfp = fopen(dst, "ab");
            CHECK(hfp != NULL);
            if (hfp) {
                fputc('X', hfp);
                fclose(hfp);
            }
        }
        req = json_pack("{s:s,s:s,s:s,s:s,s:{s:b,s:s},s:s}",
                        "op", "raw.install", "name", "hashpkg",
                        "ipk_sha256", sha, "idempotency_key", "raw-hash",
                        "consent", "accepted", 1, "typed", "RAW",
                        "reauth_token", tok);
        am_error_clear(&err);
        data = am_api_execute(&g_ctx, req, &err);
        if (data || strcmp(err.code, E_HASH))
            fprintf(stderr, "raw hash error: %s: %s\n", err.code, err.message);
        CHECK(data == NULL && !strcmp(err.code, E_HASH));
        json_decref(req);
        CHECK(am_copy_file(good, dst, 0600) == 0);
    }
    am_sha256_file(bad, raw, NULL, &err);
    am_sha256_hex(raw, sha);
    {
        char dst[AM_MAX_PATH];
        snprintf(dst, sizeof(dst), "%s/cache/artifacts/%s", g_storage, sha);
        CHECK(am_copy_file(bad, dst, 0600) == 0);
    }
    {
        const char *tok = am_json_str(token, "reauth_token");
        req = json_pack("{s:s,s:s,s:s,s:s,s:{s:b,s:s},s:s}",
                        "op", "raw.install", "name", "badpkg", "ipk_sha256", sha,
                        "idempotency_key", "raw-2", "consent", "accepted", 1,
                        "typed", "RAW", "reauth_token", tok);
        am_error_clear(&err);
        data = am_api_execute(&g_ctx, req, &err);
        if (data || strcmp(err.code, E_CONFLICT))
            fprintf(stderr, "raw forbidden error: %s: %s\n", err.code, err.message);
        CHECK(data == NULL && !strcmp(err.code, E_CONFLICT));
        json_decref(req);
    }
    json_decref(token);

    join(statuspath, sizeof(statuspath), g_root, "status-pkgs");
    write_text(statuspath,
               "Package: nano\nVersion: 8.2-1\nStatus: install user installed\n"
               "Installed-Size: 100\n\n"
               "Package: curl\nVersion: 8.5-1\nStatus: install user installed\n"
               "Installed-Size: 200\n\n"
               "Package: badpkg\nVersion: 1.0-1\nStatus: install user installed\n"
               "Installed-Size: 10\n\n");
    join(infodir, sizeof(infodir), g_root, "info");
    am_mkdir_p(infodir, 0755);
    join(infolist, sizeof(infolist), infodir, "nano.list");
    write_text(infolist, "/opt/bin/nano\n");
    join(infolist, sizeof(infolist), infodir, "curl.list");
    write_text(infolist, "/opt/bin/curl\n");
    snprintf(g_ctx.settings.opkg_status, sizeof(g_ctx.settings.opkg_status),
             "%s", statuspath);
    {
        char badcache[AM_MAX_PATH], rawpath[AM_MAX_PATH];
        json_t *rec;
        am_sha256_file(bad, raw, NULL, &err);
        am_sha256_hex(raw, sha);
        snprintf(badcache, sizeof(badcache), "%s/cache/artifacts/%s", g_storage, sha);
        CHECK(am_copy_file(bad, badcache, 0600) == 0);
        rec = json_pack("{s:i,s:s,s:s,s:I}", "schema", 1, "name", "badpkg",
                        "ipk_sha256", sha, "size", 100);
        join(rawpath, sizeof(rawpath), g_ctx.state_root, "raw/badpkg.json");
        CHECK(am_state_checked_write(rawpath, rec, 0600, &err) == 0);
        json_decref(rec);
    }
    req = json_pack("{s:s,s:s}", "op", "reauth", "password", "secret");
    am_error_clear(&err);
    token = am_api_execute(&g_ctx, req, &err);
    json_decref(req);
    CHECK(token != NULL);
    if (token) {
        const char *tok = am_json_str(token, "reauth_token");
        req = json_pack("{s:s,s:s,s:{s:b,s:s},s:s}", "op", "external.manage",
                        "name", "curl", "consent", "accepted", 1, "typed",
                        "MANAGE", "reauth_token", tok);
        am_error_clear(&err);
        data = am_api_execute(&g_ctx, req, &err);
        CHECK(data != NULL);
        if (data) json_decref(data);
        json_decref(req);
        {
            json_t *listreq = json_pack("{s:s}", "op", "raw.list");
            json_t *list = am_api_execute(&g_ctx, listreq, &err);
            json_t *pkgs = list ? json_object_get(list, "packages") : NULL;
            json_t *rawitem = find_pkg(pkgs, "nano");
            json_t *extitem = find_pkg(pkgs, "curl");
            json_t *baditem = find_pkg(pkgs, "badpkg");
            CHECK(rawitem != NULL && extitem != NULL);
            CHECK(baditem != NULL &&
                  am_json_bool_default(baditem, "blocked", 0) &&
                  am_json_bool_default(baditem, "init_scripts", 0));
            if (rawitem) {
                CHECK(am_json_bool_default(rawitem, "managed", 0));
                CHECK(!am_json_bool_default(rawitem, "external", 1));
                CHECK(!strcmp(am_json_str(rawitem, "source"), "raw"));
                CHECK(am_json_str(rawitem, "ipk_sha256") != NULL);
                CHECK(!am_json_bool_default(rawitem, "blocked", 1));
                CHECK(!am_json_bool_default(rawitem, "init_scripts", 1));
            }
            if (extitem) {
                CHECK(am_json_bool_default(extitem, "external", 0));
                CHECK(!am_json_bool_default(extitem, "managed", 1));
                CHECK(!strcmp(am_json_str(extitem, "source"), "external"));
                CHECK(!am_json_bool_default(extitem, "blocked", 1));
            }
            if (list) json_decref(list);
            json_decref(listreq);
            listreq = json_pack("{s:s}", "op", "installed.list");
            list = am_api_execute(&g_ctx, listreq, &err);
            pkgs = list ? json_object_get(list, "packages") : NULL;
            extitem = find_pkg(pkgs, "curl");
            CHECK(extitem != NULL);
            if (extitem) {
                CHECK(am_json_bool_default(extitem, "external", 0));
                CHECK(!am_json_bool_default(extitem, "managed", 1));
            }
            if (list) json_decref(list);
            json_decref(listreq);
        }
        req = json_pack("{s:s,s:s,s:{s:b,s:s},s:s}", "op", "external.unmanage",
                        "name", "curl", "consent", "accepted", 1, "typed",
                        "MANAGE", "reauth_token", tok);
        am_error_clear(&err);
        data = am_api_execute(&g_ctx, req, &err);
        CHECK(data != NULL);
        if (data) json_decref(data);
        json_decref(req);
        json_decref(token);
    }
    g_ctx.settings.dry_run = 1;
}

static void test_admin_ops(void)
{
    am_error err;
    json_t *req, *token, *data;
    char keepdir[AM_MAX_PATH], keepfile[AM_MAX_PATH];

    join(keepdir, sizeof(keepdir), g_storage, "data/test.addon");
    am_mkdir_p(keepdir, 0755);
    join(keepfile, sizeof(keepfile), keepdir, "keep.txt");
    write_text(keepfile, "user data");
    req = json_pack("{s:s,s:s}", "op", "reauth", "password", "secret");
    am_error_clear(&err);
    token = am_api_execute(&g_ctx, req, &err);
    json_decref(req);
    CHECK(token != NULL);
    if (!token)
        return;
    {
        const char *tok = am_json_str(token, "reauth_token");
        req = json_pack("{s:s}", "op", "pause_all");
        am_error_clear(&err);
        data = am_api_execute(&g_ctx, req, &err);
        CHECK(data != NULL);
        if (data) json_decref(data);
        json_decref(req);
        req = json_pack("{s:s}", "op", "resume_all");
        am_error_clear(&err);
        data = am_api_execute(&g_ctx, req, &err);
        CHECK(data != NULL);
        if (data) json_decref(data);
        json_decref(req);
        req = json_pack("{s:s,s:{s:b,s:s},s:s}", "op", "state.reset",
                        "consent", "accepted", 1, "typed", "RESET",
                        "reauth_token", tok);
        am_error_clear(&err);
        data = am_api_execute(&g_ctx, req, &err);
        CHECK(data != NULL);
        if (data) json_decref(data);
        json_decref(req);
    }
    json_decref(token);
    CHECK(am_path_exists(keepfile));
    {
        char installed[AM_MAX_PATH];
        join(installed, sizeof(installed), g_ctx.state_root, "installed");
        CHECK(am_is_dir(installed));
    }
}

static void test_http_static_contract(void)
{
    char *web = NULL, *httpd = NULL;
    size_t wlen = 0, hlen = 0;

    CHECK(am_read_file("../httpd/web_addons.c", &web, &wlen, 1024 * 1024) == 0);
    CHECK(am_read_file("../httpd/httpd.c", &httpd, &hlen, 8 * 1024 * 1024) == 0);
    if (web) {
        CHECK(strstr(web, "addons_http_get_preload") != NULL);
        CHECK(strstr(web, "do_addons_icon_input(path, NULL, 0, NULL)") != NULL);
        CHECK(strstr(web, "do_addons_log_input(path, NULL, 0, NULL)") != NULL);
        CHECK(strstr(web, "do_addons_cgi_input(path, NULL, 0, NULL)") != NULL);
        free(web);
    }
    if (httpd) {
        CHECK(strstr(httpd, "addons_http_get_preload(file)") != NULL);
        CHECK(strstr(httpd, "handler->input(file, conn_fp, cl, boundary);") != NULL);
        free(httpd);
    }
}

static void test_rc_contract(void)
{
    am_error err;
    json_t *req;
    json_t *data;
    char dnsdir[AM_MAX_PATH];

    CHECK(!strcmp(g_ctx.socket_path, "/var/run/addon-manager.sock"));
    join(dnsdir, sizeof(dnsdir), g_ctx.state_root, "dnsmasq.d");
    CHECK(am_is_dir(dnsdir));
    req = json_pack("{s:s}", "op", "gate");
    am_error_clear(&err);
    data = am_api_execute(&g_ctx, req, &err);
    CHECK(data != NULL);
    if (data) {
        CHECK(am_json_bool_default(data, "allow", 0));
        json_decref(data);
    }
    json_decref(req);
    req = json_pack("{s:s,s:s}", "op", "gate", "mount", g_storage);
    am_error_clear(&err);
    data = am_api_execute(&g_ctx, req, &err);
    CHECK(data != NULL && am_json_bool_default(data, "allow", 0));
    if (data) json_decref(data);
    json_decref(req);
    req = json_pack("{s:s}", "op", "storage-ready");
    am_error_clear(&err);
    data = am_api_execute(&g_ctx, req, &err);
    CHECK(data != NULL);
    if (data) {
        CHECK(am_json_bool_default(data, "ready", 0));
        json_decref(data);
    }
    json_decref(req);
    req = json_pack("{s:s}", "op", "storage-stop");
    am_error_clear(&err);
    data = am_api_execute(&g_ctx, req, &err);
    CHECK(data != NULL);
    if (data) {
        json_decref(data);
    }
    json_decref(req);
    req = json_pack("{s:s}", "op", "firewall-reapply");
    am_error_clear(&err);
    data = am_api_execute(&g_ctx, req, &err);
    CHECK(data != NULL);
    if (data) json_decref(data);
    json_decref(req);
    /* Real reauth with the host fake verifier; token is HMAC-scoped. */
    req = json_pack("{s:s,s:s}", "op", "reauth", "password", "secret");
    am_error_clear(&err);
    data = am_api_execute(&g_ctx, req, &err);
    CHECK(data != NULL);
    if (data) {
        const char *token = am_json_str(data, "reauth_token");
        CHECK(token && *token);
        if (token) {
            am_error_clear(&err);
            CHECK(am_reauth_verify(&g_ctx, token, "addons", &err) == 0);
        }
        json_decref(data);
    }
    json_decref(req);
    req = json_pack("{s:s,s:s}", "op", "reauth", "password", "wrong");
    am_error_clear(&err);
    data = am_api_execute(&g_ctx, req, &err);
    CHECK(data == NULL && !strcmp(err.code, E_AUTH));
    json_decref(req);
    {
        char errbuf[256] = "";
        int hstatus = 0;
        char secret[AM_MAX_PATH];
        char *state;
        json_t *doc;
        json_error_t jerr;
        snprintf(secret, sizeof(secret), "%s/httpd-csrf.key", g_ctx.state_root);
        state = am_http_state("/nonexistent/addon.sock", "cookie=x", secret, 0,
                              1, &hstatus, errbuf, sizeof(errbuf));
        CHECK(state != NULL);
        if (state) {
            doc = json_loads(state, JSON_REJECT_DUPLICATES, &jerr);
            CHECK(doc && json_is_object(json_object_get(doc, "manager")));
            CHECK(doc && json_is_object(json_object_get(doc, "capabilities")));
            if (doc) json_decref(doc);
            free(state);
        }
    }
}

int main(int argc, char **argv)
{
    (void)argc;
    snprintf(g_prog, sizeof(g_prog), "%s", argv[0]);

    setenv("ADDON_MANAGER_ARCH", "aarch64", 1);
    setenv("ADDON_MANAGER_TEST_PASSWORD", "secret", 1);
    snprintf(g_root, sizeof(g_root), "/tmp/addon-backend-test-%ld", (long)getpid());
    am_rm_rf(g_root);
    CHECK(am_mkdir_p(g_root, 0700) == 0);
    join(g_storage, sizeof(g_storage), g_root, "storage");
    join(g_keys, sizeof(g_keys), g_root, "trusted-keys");
    CHECK(am_ctx_init(&g_ctx, g_root, g_storage, NULL, 1) == 0);
    g_ctx.settings.dry_run = 1;
    snprintf(g_ctx.settings.trusted_key_dir,
             sizeof(g_ctx.settings.trusted_key_dir), "%s", g_keys);
    CHECK(am_state_ensure(&g_ctx) == 0);
    CHECK(setup_keys() == 0);

    test_canonical();
    test_index();
    test_extractor();
    test_manifest();
    test_state_journal();
    test_protocol();
    test_lifecycle();
    test_typed_rejection();
    test_adapters();
    test_net();
    test_entware();
    test_settings_reauth();
    test_raw_external();
    test_icon();
    test_revocation();
    test_key_roles();
    test_admin_ops();
    test_http_static_contract();
    test_rc_contract();
    test_cli_rc_json();

    printf("\n%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
    if (failures == 0)
        am_rm_rf(g_root);
    EVP_PKEY_free(g_key);
    return failures ? 1 : 0;
}
