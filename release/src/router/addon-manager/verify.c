#include "addon_manager.h"

#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/evp.h>

struct sbuf {
    char *data;
    size_t len;
    size_t cap;
    int failed;
};

static int sb_reserve(struct sbuf *sb, size_t extra)
{
    size_t need = sb->len + extra + 1;
    char *tmp;

    if (need <= sb->cap)
        return 0;
    if (sb->cap == 0)
        sb->cap = 256;
    while (sb->cap < need)
        sb->cap *= 2;
    tmp = realloc(sb->data, sb->cap);
    if (!tmp) {
        sb->failed = 1;
        return -1;
    }
    sb->data = tmp;
    return 0;
}

static int sb_putn(struct sbuf *sb, const char *s, size_t n)
{
    if (sb->failed)
        return -1;
    if (sb_reserve(sb, n) != 0)
        return -1;
    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
    return 0;
}

static int sb_puts(struct sbuf *sb, const char *s)
{
    return sb_putn(sb, s, strlen(s));
}

static int sb_putc(struct sbuf *sb, char c)
{
    return sb_putn(sb, &c, 1);
}

/* Decode one UTF-8 code point. Returns bytes consumed, 0 on invalid input. */
static int utf8_decode(const unsigned char *s, size_t len, uint32_t *cp)
{
    if (!len)
        return 0;
    if (s[0] < 0x80) {
        *cp = s[0];
        return 1;
    }
    if ((s[0] & 0xe0) == 0xc0) {
        if (len < 2 || (s[1] & 0xc0) != 0x80)
            return 0;
        *cp = ((uint32_t)(s[0] & 0x1f) << 6) | (s[1] & 0x3f);
        return *cp >= 0x80 ? 2 : 0;
    }
    if ((s[0] & 0xf0) == 0xe0) {
        if (len < 3 || (s[1] & 0xc0) != 0x80 || (s[2] & 0xc0) != 0x80)
            return 0;
        *cp = ((uint32_t)(s[0] & 0x0f) << 12) |
              ((uint32_t)(s[1] & 0x3f) << 6) | (s[2] & 0x3f);
        return (*cp >= 0x800 && !(*cp >= 0xd800 && *cp <= 0xdfff)) ? 3 : 0;
    }
    if ((s[0] & 0xf8) == 0xf0) {
        if (len < 4 || (s[1] & 0xc0) != 0x80 || (s[2] & 0xc0) != 0x80 ||
            (s[3] & 0xc0) != 0x80)
            return 0;
        *cp = ((uint32_t)(s[0] & 0x07) << 18) |
              ((uint32_t)(s[1] & 0x3f) << 12) |
              ((uint32_t)(s[2] & 0x3f) << 6) | (s[3] & 0x3f);
        return (*cp >= 0x10000 && *cp <= 0x10ffff) ? 4 : 0;
    }
    return 0;
}

static int is_noncharacter(uint32_t cp)
{
    return (cp >= 0xfdd0 && cp <= 0xfdef) ||
           (cp & 0xffff) == 0xfffe || (cp & 0xffff) == 0xffff;
}

static int string_is_valid(const char *str)
{
    const unsigned char *s = (const unsigned char *)str;
    size_t len = strlen(str);
    size_t i = 0;

    while (i < len) {
        uint32_t cp;
        int n = utf8_decode(s + i, len - i, &cp);
        if (n == 0)
            return 0;
        if (is_noncharacter(cp))
            return 0;
        i += (size_t)n;
    }
    return 1;
}

static int object_key_ok(const char *key)
{
    const unsigned char *p = (const unsigned char *)key;
    if (!key || !*key)
        return 0;
    for (; *p; p++) {
        if (!(isalnum(*p) || *p == '_' || *p == '.' || *p == '-'))
            return 0;
    }
    return 1;
}

static int cmp_key(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static int canonical_value(json_t *value, struct sbuf *sb, int depth, am_error *err)
{
    if (depth > 16) {
        am_error_set(err, E_INVALID, "JSON nesting exceeds 16");
        return -1;
    }
    if (json_is_object(value)) {
        size_t n = json_object_size(value);
        const char **keys = NULL;
        size_t i = 0;
        json_t *child;

        keys = calloc(n ? n : 1, sizeof(*keys));
        if (!keys) {
            am_error_set(err, E_IO, "Out of memory");
            return -1;
        }
        /* Jansson has no ordered iteration; gather keys and sort by bytes. */
        {
            void *iter = json_object_iter(value);
            const char *key;
            while (iter && (key = json_object_iter_key(iter)) != NULL) {
                if (!object_key_ok(key)) {
                    free(keys);
                    am_error_set(err, E_INVALID, "Invalid signed-object key");
                    return -1;
                }
                if (i >= n) {
                    free(keys);
                    am_error_set(err, E_INVALID, "Object changed while canonicalizing");
                    return -1;
                }
                keys[i++] = key;
                iter = json_object_iter_next(value, iter);
            }
        }
        n = i;
        qsort(keys, n, sizeof(*keys), cmp_key);
        if (sb_putc(sb, '{') != 0)
            goto oom;
        for (i = 0; i < n; i++) {
            child = json_object_get(value, keys[i]);
            if (i && sb_putc(sb, ',') != 0)
                goto oom;
            {
                struct sbuf tmp = {0};
                if (sb_putc(&tmp, '"') != 0 || sb_puts(&tmp, keys[i]) != 0 ||
                    sb_putc(&tmp, '"') != 0 || sb_putc(&tmp, ':') != 0) {
                    free(tmp.data);
                    goto oom;
                }
                if (sb_putn(sb, tmp.data, tmp.len) != 0) {
                    free(tmp.data);
                    goto oom;
                }
                free(tmp.data);
            }
            if (canonical_value(child, sb, depth + 1, err) != 0) {
                free(keys);
                return -1;
            }
        }
        free(keys);
        return sb_putc(sb, '}');
    }
    if (json_is_array(value)) {
        size_t i;
        if (sb_putc(sb, '[') != 0)
            return -1;
        for (i = 0; i < json_array_size(value); i++) {
            if (i && sb_putc(sb, ',') != 0)
                return -1;
            if (canonical_value(json_array_get(value, i), sb, depth + 1, err) != 0)
                return -1;
        }
        return sb_putc(sb, ']');
    }
    if (json_is_string(value)) {
        const char *str = json_string_value(value);
        size_t i, len;
        if (!str || !string_is_valid(str)) {
            am_error_set(err, E_INVALID, "Invalid UTF-8 or non-character in string");
            return -1;
        }
        len = strlen(str);
        if (sb_putc(sb, '"') != 0)
            return -1;
        for (i = 0; i < len; i++) {
            unsigned char c = (unsigned char)str[i];
            if (c == '"' || c == '\\') {
                char esc[2] = {'\\', (char)c};
                if (sb_putn(sb, esc, 2) != 0)
                    return -1;
            } else if (c < 0x20) {
                char esc[7];
                snprintf(esc, sizeof(esc), "\\u%04x", c);
                if (sb_puts(sb, esc) != 0)
                    return -1;
            } else {
                if (sb_putc(sb, (char)c) != 0)
                    return -1;
            }
        }
        return sb_putc(sb, '"');
    }
    if (json_is_integer(value)) {
        char num[32];
        snprintf(num, sizeof(num), "%lld", (long long)json_integer_value(value));
        return sb_puts(sb, num);
    }
    if (json_is_true(value))
        return sb_puts(sb, "true");
    if (json_is_false(value))
        return sb_puts(sb, "false");
    if (json_is_null(value))
        return sb_puts(sb, "null");
    am_error_set(err, E_INVALID, "Floats and non-JSON values are not allowed");
    return -1;

oom:
    am_error_set(err, E_IO, "Out of memory");
    return -1;
}

int am_canonical_json(json_t *value, char **out, size_t *outlen, am_error *err)
{
    struct sbuf sb = {0};
    if (!value || !out) {
        am_error_set(err, E_INVALID, "Missing JSON value");
        return -1;
    }
    if (canonical_value(value, &sb, 0, err) != 0) {
        free(sb.data);
        return -1;
    }
    *out = sb.data ? sb.data : strdup("");
    if (!*out)
        return -1;
    if (outlen)
        *outlen = sb.len;
    return 0;
}

int am_json_sha256_hex(json_t *value, char out[65], am_error *err)
{
    char *canon = NULL;
    size_t len = 0;
    unsigned char digest[32];

    if (am_canonical_json(value, &canon, &len, err) != 0)
        return -1;
    if (am_sha256_buf(canon, len, digest) != 0) {
        free(canon);
        am_error_set(err, E_IO, "SHA-256 failed");
        return -1;
    }
    free(canon);
    am_sha256_hex(digest, out);
    return 0;
}

int am_canonical_remove_checksums(json_t *value)
{
    if (!json_is_object(value))
        return -1;
    json_object_del(value, "checksum");
    json_object_del(value, "_checksum");
    return 0;
}

int am_json_checksum(json_t *value, char out[65], am_error *err)
{
    json_t *copy;
    char *dump;
    unsigned char digest[32];

    if (!json_is_object(value)) {
        am_error_set(err, E_INVALID, "Checksum target is not an object");
        return -1;
    }
    copy = json_deep_copy(value);
    if (!copy) {
        am_error_set(err, E_IO, "Out of memory");
        return -1;
    }
    am_canonical_remove_checksums(copy);
    /*
     * Internal state/journal checksums are not signed-catalog bytes. They use
     * sorted compact JSON so numeric progress values are representable; the
     * restricted canonical profile above remains normative for signatures.
     */
    dump = json_dumps(copy, JSON_COMPACT | JSON_SORT_KEYS);
    json_decref(copy);
    if (!dump) {
        am_error_set(err, E_IO, "Cannot serialize checksum input");
        return -1;
    }
    if (am_sha256_buf(dump, strlen(dump), digest) != 0) {
        free(dump);
        am_error_set(err, E_IO, "SHA-256 failed");
        return -1;
    }
    free(dump);
    am_sha256_hex(digest, out);
    return 0;
}

int am_base64_decode(const char *in, unsigned char **out, size_t *outlen)
{
    size_t len, pad = 0;
    unsigned char *buf;
    int n;

    if (!in || !out || !outlen)
        return -1;
    len = strlen(in);
    if (len == 0 || len > 128 || len % 4 != 0)
        return -1;
    if (in[len - 1] == '=') {
        pad++;
        if (len > 1 && in[len - 2] == '=')
            pad++;
    }
    buf = malloc(len / 4 * 3 + 1);
    if (!buf)
        return -1;
    n = EVP_DecodeBlock(buf, (const unsigned char *)in, (int)len);
    if (n < 0) {
        free(buf);
        return -1;
    }
    n -= (int)pad;
    if (n < 0) {
        free(buf);
        return -1;
    }
    *out = buf;
    *outlen = (size_t)n;
    return 0;
}

char *am_base64_encode(const unsigned char *in, size_t len)
{
    size_t cap = 4 * ((len + 2) / 3) + 1;
    char *out = malloc(cap);
    if (!out)
        return NULL;
    if (EVP_EncodeBlock((unsigned char *)out, in, (int)len) < 0) {
        free(out);
        return NULL;
    }
    return out;
}

int am_ed25519_verify_raw(const unsigned char pub[32],
                          const unsigned char *msg, size_t msglen,
                          const unsigned char *sig, size_t siglen)
{
    EVP_PKEY *pkey;
    EVP_MD_CTX *md;
    int rc = -1;

    if (siglen != 64)
        return -1;
    pkey = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, NULL, pub, 32);
    if (!pkey)
        return -1;
    md = EVP_MD_CTX_new();
    if (!md) {
        EVP_PKEY_free(pkey);
        return -1;
    }
    if (EVP_DigestVerifyInit(md, NULL, NULL, NULL, pkey) == 1 &&
        EVP_DigestVerify(md, sig, siglen, msg, msglen) == 1)
        rc = 0;
    EVP_MD_CTX_free(md);
    EVP_PKEY_free(pkey);
    return rc;
}

/*
 * Generic domain verifier. Index verification has a richer key/role lookup in
 * index.c; this helper exists for callers that already resolved a raw key.
 * It is intentionally not used to skip key trust checks.
 */
int am_signature_domain_ok(json_t *doc, const char *domain, am_error *err)
{
    (void)doc;
    (void)domain;
    am_error_set(err, E_UNSUPPORTED, "Signature needs a resolved trusted key");
    return -1;
}

static uint32_t be32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

int am_icon_validate_buf(const unsigned char *buf, size_t len, am_error *err)
{
    size_t off = 8;
    int saw_ihdr = 0, saw_iend = 0;
    uint32_t width = 0, height = 0;

    if (!buf || len < 8 + 25 + 12 || len > 65536 ||
        memcmp(buf, "\x89PNG\r\n\x1a\n", 8) != 0) {
        am_error_set(err, E_INVALID, "Icon is not a bounded PNG");
        return -1;
    }
    while (off + 12 <= len) {
        uint32_t clen = be32(buf + off);
        const unsigned char *type = buf + off + 4;
        size_t chunk = (size_t)clen + 12;
        if (chunk > len - off || clen > 65536) {
            am_error_set(err, E_INVALID, "PNG chunk length is invalid");
            return -1;
        }
        if (!memcmp(type, "IHDR", 4)) {
            if (saw_ihdr || clen != 13 || off != 8) {
                am_error_set(err, E_INVALID, "PNG IHDR is invalid");
                return -1;
            }
            width = be32(buf + off + 8);
            height = be32(buf + off + 12);
            if (width < 16 || width > 512 || height < 16 || height > 512) {
                am_error_set(err, E_INVALID, "PNG dimensions are out of range");
                return -1;
            }
            saw_ihdr = 1;
        } else if (!memcmp(type, "acTL", 4)) {
            am_error_set(err, E_INVALID, "APNG is not allowed");
            return -1;
        } else if (!memcmp(type, "IEND", 4)) {
            saw_iend = 1;
            off += chunk;
            break;
        }
        off += chunk;
    }
    if (!saw_ihdr || !saw_iend || off != len) {
        am_error_set(err, E_INVALID, "PNG is truncated or has trailing data");
        return -1;
    }
    return 0;
}
