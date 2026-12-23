#ifndef TR_PASSWORD_AUTH_H
#define TR_PASSWORD_AUTH_H

/*
 * Remote password for Tailscale mode, shared by the Windows and Linux hosts.
 *
 * Upstream TailRemote lets every device that can reach the host over the tailnet
 * open the desktop. This fork asks for a password first. Only a salted
 * PBKDF2-HMAC-SHA256 verifier is stored; the password itself never is.
 *
 * Callers do their own locking.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PWA_MIN_CHARS 8
#define PWA_MAX_BYTES 256
#define PWA_ITERATIONS 600000u
#define PWA_VERIFIER_CAP 160
#define PWA_TOKEN_CAP 65
#define PWA_IP_CAP 64
#define PWA_MAX_SESSIONS 32
#define PWA_COOKIE_NAME "tr_pw"

/* A sign-in ends after 12 hours without a request, and after 7 days in any case. */
#define PWA_IDLE_MS (12ull * 60 * 60 * 1000)
#define PWA_MAX_AGE_MS (7ull * 24 * 60 * 60 * 1000)

typedef struct {
    char token[PWA_TOKEN_CAP];
    char ip[PWA_IP_CAP];
    uint64_t created_ms;
    uint64_t seen_ms;
} pwa_session_t;

typedef struct {
    pwa_session_t slots[PWA_MAX_SESSIONS];
} pwa_sessions_t;

/* At least PWA_MIN_CHARS characters (UTF-8 code points), at most PWA_MAX_BYTES bytes. */
bool pwa_password_acceptable(const char *password, size_t len);

bool pwa_make_verifier(const char *password, size_t len, char out[PWA_VERIFIER_CAP]);
bool pwa_verifier_valid(const char *verifier);
bool pwa_verify(const char *verifier, const char *password, size_t len);

/* Sign-ins are bound to the tailnet address that entered the password. */
bool pwa_session_issue(pwa_sessions_t *sessions, const char *ip, uint64_t now_ms, char out[PWA_TOKEN_CAP]);
bool pwa_session_check(pwa_sessions_t *sessions, const char *ip, const char *token, uint64_t now_ms);
void pwa_session_clear(pwa_sessions_t *sessions);

void pwa_wipe(void *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif
