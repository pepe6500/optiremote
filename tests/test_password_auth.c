/* Unit test for shared/PasswordAuth.c. Builds on Linux (OpenSSL) and Windows (CNG). */
#include "../shared/PasswordAuth.h"

#include <stdio.h>
#include <string.h>

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL: %s (%s:%d)\n", #cond, __FILE__, __LINE__); \
            return 1;                                                        \
        }                                                                    \
    } while (0)

int main(void) {
    /* What counts as a password. "비밀번호는여덟글자" is 9 characters, 27 bytes. */
    CHECK(!pwa_password_acceptable("", 0));
    CHECK(!pwa_password_acceptable("short7!", 7));
    CHECK(pwa_password_acceptable("eight888", 8));
    const char *korean = "\xEB\xB9\x84\xEB\xB0\x80\xEB\xB2\x88\xED\x98\xB8\xEB\x8A\x94"
                         "\xEC\x97\xAC\xEB\x8D\x9F\xEA\xB8\x80\xEC\x9E\x90";
    CHECK(pwa_password_acceptable(korean, strlen(korean)));
    CHECK(!pwa_password_acceptable(korean, 21)); /* 7 characters, 21 bytes */
    CHECK(!pwa_password_acceptable("tab\tinside", 10));
    char longest[PWA_MAX_BYTES + 1];
    memset(longest, 'a', sizeof(longest));
    CHECK(pwa_password_acceptable(longest, PWA_MAX_BYTES));
    CHECK(!pwa_password_acceptable(longest, PWA_MAX_BYTES + 1));

    /* The verifier is salted and never contains the password. */
    char one[PWA_VERIFIER_CAP], two[PWA_VERIFIER_CAP];
    CHECK(pwa_make_verifier("correct horse", 13, one));
    CHECK(pwa_make_verifier("correct horse", 13, two));
    CHECK(strcmp(one, two) != 0);
    CHECK(strstr(one, "correct") == NULL);
    CHECK(strncmp(one, "pbkdf2-sha256$600000$", 21) == 0);
    CHECK(pwa_verifier_valid(one));
    CHECK(pwa_verify(one, "correct horse", 13));
    CHECK(pwa_verify(two, "correct horse", 13));
    CHECK(!pwa_verify(one, "correct horsf", 13));
    CHECK(!pwa_verify(one, "correct hors", 12));
    CHECK(!pwa_verify(one, "", 0));
    CHECK(!pwa_make_verifier("short", 5, two) && two[0] == '\0');

    /* Known answer, so both crypto backends agree (Python: hashlib.pbkdf2_hmac). */
    CHECK(pwa_verify("pbkdf2-sha256$1000$000102030405060708090a0b0c0d0e0f$"
                     "bb35b42e4119f912c5db3ac1688cd7a8d1dcffae3970f3c0292f22ca455dacf9",
                     "known-answer", 12));

    /* Damaged settings must fail closed. */
    CHECK(!pwa_verifier_valid(""));
    CHECK(!pwa_verifier_valid("plain text"));
    CHECK(!pwa_verify("", "correct horse", 13));
    one[strlen(one) - 1] = '\0';
    CHECK(!pwa_verifier_valid(one));
    CHECK(!pwa_verify(one, "correct horse", 13));

    /* Sign-ins: bound to one address, end when idle or too old, and can all be revoked. */
    static pwa_sessions_t s;
    char token[PWA_TOKEN_CAP], other[PWA_TOKEN_CAP];
    const uint64_t t0 = 1000;
    CHECK(pwa_session_issue(&s, "100.64.0.7", t0, token));
    CHECK(strlen(token) == 64);
    CHECK(pwa_session_check(&s, "100.64.0.7", token, t0 + 1));
    CHECK(!pwa_session_check(&s, "100.64.0.8", token, t0 + 1));
    token[0] ^= 1;
    CHECK(!pwa_session_check(&s, "100.64.0.7", token, t0 + 1));
    token[0] ^= 1;
    CHECK(!pwa_session_check(&s, "100.64.0.7", "", t0 + 1));
    CHECK(!pwa_session_check(&s, "100.64.0.7", token, t0 + 1 + PWA_IDLE_MS));
    uint64_t now = t0;
    while (now + PWA_IDLE_MS / 2 < t0 + PWA_MAX_AGE_MS) {
        now += PWA_IDLE_MS / 2;
        CHECK(pwa_session_check(&s, "100.64.0.7", token, now));
    }
    CHECK(!pwa_session_check(&s, "100.64.0.7", token, t0 + PWA_MAX_AGE_MS));

    pwa_session_clear(&s);
    CHECK(pwa_session_issue(&s, "100.64.0.7", t0, token));
    for (int i = 0; i < PWA_MAX_SESSIONS; ++i) {
        CHECK(pwa_session_issue(&s, "100.64.0.9", t0 + 10 + (uint64_t)i, other));
    }
    CHECK(!pwa_session_check(&s, "100.64.0.7", token, t0 + 50)); /* the oldest one made room */
    CHECK(pwa_session_check(&s, "100.64.0.9", other, t0 + 50));
    pwa_session_clear(&s);
    CHECK(!pwa_session_check(&s, "100.64.0.9", other, t0 + 50));

    puts("test_password_auth: PASS");
    return 0;
}
