#include "PasswordAuth.h"

#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#include <bcrypt.h>
#else
#include <openssl/evp.h>
#include <openssl/rand.h>
#endif

#define PWA_SALT_BYTES 16
#define PWA_HASH_BYTES 32
#define PWA_PREFIX "pbkdf2-sha256$"
#define PWA_MAX_ITERATIONS 10000000u

void pwa_wipe(void *data, size_t len) {
    volatile unsigned char *p = (volatile unsigned char *)data;
    while (len--) *p++ = 0;
}

static bool random_bytes(uint8_t *out, size_t len) {
#if defined(_WIN32)
    return BCryptGenRandom(NULL, out, (ULONG)len, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#else
    return RAND_bytes(out, (int)len) == 1;
#endif
}

static bool derive(const char *password, size_t len, const uint8_t *salt, uint32_t iterations,
                   uint8_t out[PWA_HASH_BYTES]) {
#if defined(_WIN32)
    BCRYPT_ALG_HANDLE prf = NULL;
    if (BCryptOpenAlgorithmProvider(&prf, BCRYPT_SHA256_ALGORITHM, NULL, BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0) {
        return false;
    }
    const NTSTATUS status = BCryptDeriveKeyPBKDF2(prf, (PUCHAR)password, (ULONG)len, (PUCHAR)salt, PWA_SALT_BYTES,
                                                  iterations, out, PWA_HASH_BYTES, 0);
    BCryptCloseAlgorithmProvider(prf, 0);
    return status == 0;
#else
    return PKCS5_PBKDF2_HMAC(password, (int)len, salt, PWA_SALT_BYTES, (int)iterations, EVP_sha256(),
                             PWA_HASH_BYTES, out) == 1;
#endif
}

static void to_hex(const uint8_t *in, size_t len, char *out) {
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < len; ++i) {
        out[i * 2] = digits[in[i] >> 4];
        out[i * 2 + 1] = digits[in[i] & 15];
    }
    out[len * 2] = '\0';
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static bool from_hex(const char *in, size_t len, uint8_t *out) {
    for (size_t i = 0; i < len; ++i) {
        const int hi = hex_digit(in[i * 2]);
        const int lo = hi < 0 ? -1 : hex_digit(in[i * 2 + 1]);
        if (lo < 0) return false;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}

static bool equal_bytes(const void *a, const void *b, size_t len) {
    const volatile unsigned char *x = (const volatile unsigned char *)a;
    const volatile unsigned char *y = (const volatile unsigned char *)b;
    unsigned char diff = 0;
    for (size_t i = 0; i < len; ++i) diff |= (unsigned char)(x[i] ^ y[i]);
    return diff == 0;
}

/* pbkdf2-sha256$<iterations>$<32 hex salt>$<64 hex hash> */
static bool parse_verifier(const char *verifier, uint32_t *iterations, uint8_t salt[PWA_SALT_BYTES],
                           uint8_t hash[PWA_HASH_BYTES]) {
    const size_t prefix = sizeof(PWA_PREFIX) - 1;
    if (!verifier || strncmp(verifier, PWA_PREFIX, prefix) != 0) return false;
    const char *p = verifier + prefix;
    uint32_t n = 0;
    int digits = 0;
    while (*p >= '0' && *p <= '9' && digits < 8) {
        n = n * 10u + (uint32_t)(*p++ - '0');
        ++digits;
    }
    if (digits == 0 || *p++ != '$' || n < 1000u || n > PWA_MAX_ITERATIONS) return false;
    if (strlen(p) != PWA_SALT_BYTES * 2 + 1 + PWA_HASH_BYTES * 2) return false;
    if (!from_hex(p, PWA_SALT_BYTES, salt)) return false;
    p += PWA_SALT_BYTES * 2;
    if (*p++ != '$') return false;
    if (!from_hex(p, PWA_HASH_BYTES, hash)) return false;
    *iterations = n;
    return true;
}

bool pwa_password_acceptable(const char *password, size_t len) {
    if (!password || len == 0 || len > PWA_MAX_BYTES) return false;
    size_t chars = 0;
    for (size_t i = 0; i < len; ++i) {
        const unsigned char c = (unsigned char)password[i];
        if (c < 0x20 || c == 0x7f) return false;
        if ((c & 0xC0) != 0x80) ++chars;
    }
    return chars >= PWA_MIN_CHARS;
}

bool pwa_make_verifier(const char *password, size_t len, char out[PWA_VERIFIER_CAP]) {
    out[0] = '\0';
    if (!pwa_password_acceptable(password, len)) return false;
    uint8_t salt[PWA_SALT_BYTES];
    uint8_t hash[PWA_HASH_BYTES];
    if (!random_bytes(salt, sizeof(salt)) || !derive(password, len, salt, PWA_ITERATIONS, hash)) return false;
    char salt_hex[PWA_SALT_BYTES * 2 + 1];
    char hash_hex[PWA_HASH_BYTES * 2 + 1];
    to_hex(salt, sizeof(salt), salt_hex);
    to_hex(hash, sizeof(hash), hash_hex);
    snprintf(out, PWA_VERIFIER_CAP, "%s%u$%s$%s", PWA_PREFIX, (unsigned)PWA_ITERATIONS, salt_hex, hash_hex);
    pwa_wipe(hash, sizeof(hash));
    return true;
}

bool pwa_verifier_valid(const char *verifier) {
    uint32_t iterations;
    uint8_t salt[PWA_SALT_BYTES];
    uint8_t hash[PWA_HASH_BYTES];
    return parse_verifier(verifier, &iterations, salt, hash);
}

bool pwa_verify(const char *verifier, const char *password, size_t len) {
    uint32_t iterations;
    uint8_t salt[PWA_SALT_BYTES];
    uint8_t want[PWA_HASH_BYTES];
    uint8_t got[PWA_HASH_BYTES];
    if (!password || len == 0 || len > PWA_MAX_BYTES) return false;
    if (!parse_verifier(verifier, &iterations, salt, want)) return false;
    if (!derive(password, len, salt, iterations, got)) return false;
    const bool ok = equal_bytes(want, got, sizeof(want));
    pwa_wipe(got, sizeof(got));
    return ok;
}

static bool session_live(const pwa_session_t *s, uint64_t now_ms) {
    return s->token[0] && now_ms - s->seen_ms < PWA_IDLE_MS && now_ms - s->created_ms < PWA_MAX_AGE_MS;
}

bool pwa_session_issue(pwa_sessions_t *sessions, const char *ip, uint64_t now_ms, char out[PWA_TOKEN_CAP]) {
    out[0] = '\0';
    if (!ip || !ip[0] || strlen(ip) >= PWA_IP_CAP) return false;
    uint8_t raw[32];
    if (!random_bytes(raw, sizeof(raw))) return false;
    pwa_session_t *slot = NULL;
    for (size_t i = 0; i < PWA_MAX_SESSIONS; ++i) {
        pwa_session_t *s = &sessions->slots[i];
        if (!session_live(s, now_ms)) {
            slot = s;
            break;
        }
        if (!slot || s->seen_ms < slot->seen_ms) slot = s;
    }
    to_hex(raw, sizeof(raw), slot->token);
    snprintf(slot->ip, sizeof(slot->ip), "%s", ip);
    slot->created_ms = now_ms;
    slot->seen_ms = now_ms;
    memcpy(out, slot->token, PWA_TOKEN_CAP);
    pwa_wipe(raw, sizeof(raw));
    return true;
}

bool pwa_session_check(pwa_sessions_t *sessions, const char *ip, const char *token, uint64_t now_ms) {
    if (!ip || !token || strlen(token) != PWA_TOKEN_CAP - 1) return false;
    for (size_t i = 0; i < PWA_MAX_SESSIONS; ++i) {
        pwa_session_t *s = &sessions->slots[i];
        if (!session_live(s, now_ms) || strcmp(s->ip, ip) != 0) continue;
        if (!equal_bytes(s->token, token, PWA_TOKEN_CAP - 1)) continue;
        s->seen_ms = now_ms;
        return true;
    }
    return false;
}

void pwa_session_clear(pwa_sessions_t *sessions) {
    pwa_wipe(sessions, sizeof(*sessions));
}
