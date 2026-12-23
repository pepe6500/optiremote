#include "host/tr_host_internal.h"
#include "host/tr_tailscale_proxy_peer.h"
#include "tr_json.h"
#include "tr_settings.h"
#include "wol/tr_wol.h"

#undef NDEBUG
#include <arpa/inet.h>
#include <assert.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static bool g_trusted_proxy = true;
static bool g_index_inlined_status = false;

bool tr_tailscale_is_trusted_loopback_proxy(const char *peer_ip, uint16_t peer_port,
                                            uint16_t server_port) {
    (void)peer_ip;
    (void)peer_port;
    (void)server_port;
    return g_trusted_proxy;
}

/* Minimal stubs for non-/api/peers host symbols referenced by tr_host_http.c */
uint64_t tr_host_now_ms(void) { return 1000; }
int tr_host_generate_direct_token(char *out, size_t cap) {
    snprintf(out, cap, "A3K9M7");
    return 0;
}
bool tr_host_direct_token_matches(const char *candidate, const char *expected) {
    return candidate && expected && strcmp(candidate, expected) == 0;
}
void tr_host_refresh_idle_inhibit_locked(tr_host_t *host) { (void)host; }
void tr_host_sync_sleep_inhibit(tr_host_t *host) { (void)host; }
void tr_host_sync_direct_mdns(tr_host_t *host) { (void)host; }
bool tr_host_detach_session_locked(tr_host_t *host, tr_session_t *s) { (void)host; (void)s; return false; }
void tr_host_wake_reaper(tr_host_t *host) { (void)host; }
bool tr_host_update_idle_state_locked(tr_host_t *host) { (void)host; return false; }
void tr_host_teardown_session_resources(tr_session_t *s) { (void)s; }
void tr_host_handle_status(tr_host_t *h, tailhttp_conn_t *c, const tailhttp_req_t *r, bool d) {
    (void)h; (void)r; (void)d;
    tailhttp_send_json(c, 200, "{}", 2, NULL);
}
void tr_host_handle_update_install(tr_host_t *h, tailhttp_conn_t *c) {
    (void)h;
    tailhttp_send_error(c, 409, "No update.", NULL, false);
}
void tr_host_handle_index_html(tr_host_t *h, tailhttp_conn_t *c, const tailhttp_req_t *r,
                               bool d, bool i, const char *e) {
    (void)h; (void)r; (void)d; (void)e;
    g_index_inlined_status = i;
    tailhttp_send_bytes(c, 200, "text/html", "", 0, NULL);
}
void tr_host_handle_device(tr_host_t *h, tailhttp_conn_t *c, const tailhttp_req_t *r, bool d) {
    (void)h; (void)r; (void)d;
    tailhttp_send_json(c, 200, "{}", 2, NULL);
}
void tr_host_handle_wake(tr_host_t *h, tailhttp_conn_t *c, const tailhttp_req_t *r, bool d, bool l) {
    (void)h; (void)r; (void)d; (void)l;
    tailhttp_send_json(c, 200, "{}", 2, NULL);
}
void tr_host_handle_offer(tr_host_t *h, tailhttp_conn_t *c, const tailhttp_req_t *r, bool d, uint64_t g) {
    (void)h; (void)r; (void)d; (void)g;
    tailhttp_send_error(c, 400, "stub", NULL, false);
}
void tr_host_handle_control_state(tr_host_t *h, tailhttp_conn_t *c, const tailhttp_req_t *r, bool d) {
    (void)h; (void)r; (void)d;
    tailhttp_send_json(c, 200, "{}", 2, NULL);
}
void tr_host_handle_session_routes(tr_host_t *h, tailhttp_conn_t *c, const tailhttp_req_t *r, bool d) {
    (void)h; (void)r; (void)d;
    tailhttp_send_error(c, 404, "stub", NULL, false);
}
void tr_host_handle_displays(tr_host_t *h, tailhttp_conn_t *c, const tailhttp_req_t *r) {
    (void)h; (void)r;
    tailhttp_send_error(c, 404, "stub", NULL, false);
}
void tr_host_handle_drop_target(tr_host_t *h, tailhttp_conn_t *c, const tailhttp_req_t *r) {
    (void)h; (void)r;
    tailhttp_send_error(c, 404, "stub", NULL, false);
}
void tr_host_handle_clipboard(tr_host_t *h, tailhttp_conn_t *c, const tailhttp_req_t *r) {
    (void)h; (void)r;
    tailhttp_send_error(c, 404, "stub", NULL, false);
}
void tr_host_handle_upload(tr_host_t *h, tailhttp_conn_t *c, const tailhttp_req_t *r) {
    (void)h; (void)r;
    tailhttp_send_error(c, 404, "stub", NULL, false);
}

typedef struct {
    int status;
    char cookie[128];
    char body[4096];
} http_reply_t;

static http_reply_t send_http(uint16_t port, const char *raw_req) {
    http_reply_t rep;
    memset(&rep, 0, sizeof(rep));

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(fd >= 0);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    assert(inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr) == 1);
    assert(connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);

    size_t len = strlen(raw_req);
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, raw_req + off, len - off);
        assert(n > 0);
        off += (size_t)n;
    }

    char buf[8192];
    size_t total = 0;
    while (total + 1 < sizeof(buf)) {
        ssize_t n = read(fd, buf + total, sizeof(buf) - 1 - total);
        if (n <= 0) break;
        total += (size_t)n;
    }
    buf[total] = '\0';
    close(fd);

    char *sp = strchr(buf, ' ');
    if (sp) rep.status = atoi(sp + 1);
    char *cookie = strstr(buf, "Set-Cookie: " PWA_COOKIE_NAME "=");
    if (cookie) {
        cookie += strlen("Set-Cookie: ");
        snprintf(rep.cookie, sizeof(rep.cookie), "%.*s", (int)strcspn(cookie, ";\r"), cookie);
        assert(strstr(cookie, "; HttpOnly; Secure; SameSite=Strict; Path=/\r\n") != NULL);
    }
    char *sep = strstr(buf, "\r\n\r\n");
    if (sep) {
        snprintf(rep.body, sizeof(rep.body), "%s", sep + 4);
    }
    return rep;
}

static void assert_peer_row_json(const char *body) {
    tr_jv_t *arr = tr_json_parse(body, strlen(body));
    assert(tr_jv_is_arr(arr));
    assert(tr_jv_len(arr) == 1);
    const tr_jv_t *row = tr_jv_at(arr, 0);
    assert(tr_jv_is_obj(row));
    assert(strcmp(tr_jv_str(tr_jv_get(row, "id"), ""), "peer-1") == 0);
    assert(strcmp(tr_jv_str(tr_jv_get(row, "name"), ""), "Studio") == 0);
    assert(strcmp(tr_jv_str(tr_jv_get(row, "dns"), ""), "studio.ts.net") == 0);
    assert(strcmp(tr_jv_str(tr_jv_get(row, "os"), ""), "macOS") == 0);
    assert(strcmp(tr_jv_str(tr_jv_get(row, "url"), ""), "https://studio.ts.net:7443") == 0);
    assert(strcmp(tr_jv_str(tr_jv_get(row, "deviceType"), ""), "desktop") == 0);
    assert(tr_jv_bool(tr_jv_get(row, "available"), true) == false);
    assert(tr_jv_bool(tr_jv_get(row, "canWake"), false) == true);
    assert(tr_jv_bool(tr_jv_get(row, "viewing"), true) == false);
    tr_json_free(arr);
}

/* A request the way Tailscale Serve hands it to the host. */
static http_reply_t tailnet(uint16_t port, const char *method, const char *path, const char *ip,
                            const char *cookie, const char *body) {
    char req[1024];
    snprintf(req, sizeof(req),
             "%s %s HTTP/1.1\r\n"
             "Host: linux.ts.net:7443\r\n"
             "X-Forwarded-For: %s\r\n"
             "Origin: https://linux.ts.net:7443\r\n"
             "Cookie: %s\r\n"
             "Content-Type: application/json\r\n"
             "Content-Length: %zu\r\n"
             "Connection: close\r\n\r\n%s",
             method, path, ip, cookie ? cookie : "a=b", body ? strlen(body) : 0, body ? body : "");
    return send_http(port, req);
}

static http_reply_t local_post(uint16_t port, const char *key, const char *path, const char *body) {
    char req[1024];
    snprintf(req, sizeof(req),
             "POST %s HTTP/1.1\r\n"
             "Host: 127.0.0.1:%u\r\n"
             "Origin: http://127.0.0.1:%u\r\n"
             "X-TailRemote-Local: %s\r\n"
             "Content-Type: application/json\r\n"
             "Content-Length: %zu\r\n"
             "Connection: close\r\n\r\n%s",
             path, (unsigned)port, (unsigned)port, key, strlen(body), body);
    return send_http(port, req);
}

int main(void) {
    char tmpl[] = "/tmp/tr-peers-auth-XXXXXX";
    char *dir = mkdtemp(tmpl);
    assert(dir != NULL);
    char settings_path[512];
    snprintf(settings_path, sizeof(settings_path), "%s/settings.json", dir);
    assert(setenv("TAILREMOTE_SETTINGS_PATH", settings_path, 1) == 0);

    tr_wol_cached_peer_t cached;
    memset(&cached, 0, sizeof(cached));
    snprintf(cached.id, sizeof(cached.id), "peer-1");
    snprintf(cached.dns, sizeof(cached.dns), "studio.ts.net");
    snprintf(cached.name, sizeof(cached.name), "Studio");
    snprintf(cached.host_name, sizeof(cached.host_name), "Studio");
    snprintf(cached.device_type, sizeof(cached.device_type), "desktop");
    cached.lan_count = 1;
    snprintf(cached.lans[0].mac, sizeof(cached.lans[0].mac), "aa:bb:cc:dd:ee:ff");
    snprintf(cached.lans[0].broadcast, sizeof(cached.lans[0].broadcast), "192.168.1.255");
    snprintf(cached.lans[0].subnet, sizeof(cached.lans[0].subnet), "192.168.1.0/24");
    assert(tr_wol_cache_merge_and_save(&cached, 1));

    tr_host_t *host = (tr_host_t *)calloc(1, sizeof(*host));
    assert(host != NULL);
    pthread_mutex_init(&host->mu, NULL);
    pthread_mutex_init(&host->direct_ctrl_mu, NULL);
    pthread_mutex_init(&host->password_kdf_mu, NULL);
    snprintf(host->local_key, sizeof(host->local_key),
             "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
    snprintf(host->direct_token, sizeof(host->direct_token), "A3K9M7");
    host->ts.running = true;
    snprintf(host->ts.url, sizeof(host->ts.url), "https://linux.ts.net:7443");
    host->ts.peer_count = 1;
    snprintf(host->ts.peers[0].id, sizeof(host->ts.peers[0].id), "peer-1");
    snprintf(host->ts.peers[0].hostname, sizeof(host->ts.peers[0].hostname), "Studio");
    snprintf(host->ts.peers[0].dns, sizeof(host->ts.peers[0].dns), "studio.ts.net");
    snprintf(host->ts.peers[0].os, sizeof(host->ts.peers[0].os), "macOS");
    host->ts.peers[0].online = false;

    assert(tr_host_start_http(host) == 0);
    uint16_t main_port = tailhttp_port(host->http);
    assert(main_port > 0);

    host->direct_http = tr_host_start_direct_listener(host, 0);
    assert(host->direct_http != NULL);
    uint16_t direct_port = tailhttp_port(host->direct_http);
    assert(direct_port > 0);

    char req[1024];

    /* 1. Local panel request -> 200 */
    snprintf(req, sizeof(req),
             "GET /api/peers HTTP/1.1\r\n"
             "Host: 127.0.0.1:%u\r\n"
             "X-TailRemote-Local: %s\r\n"
             "Connection: close\r\n\r\n",
             (unsigned)main_port, host->local_key);
    http_reply_t r = send_http(main_port, req);
    assert(r.status == 200);
    assert_peer_row_json(r.body);

    /* 2. Tailnet device: nothing before a password is set, then only with it */
    const char *phone = "100.64.0.99";
    r = tailnet(main_port, "GET", "/api/peers", phone, NULL, NULL);
    assert(r.status == 401 && strstr(r.body, "password-not-set"));
    r = tailnet(main_port, "POST", "/api/auth/password", phone, NULL, "{\"password\":\"correct horse\"}");
    assert(r.status == 401 && !r.cookie[0]);

    assert(tailnet(main_port, "POST", "/api/password", phone, NULL, "{\"password\":\"correct horse\"}").status == 401);
    assert(local_post(main_port, host->local_key, "/api/password", "{\"password\":\"short\"}").status == 400);
    assert(local_post(main_port, "wrong-key", "/api/password", "{\"password\":\"correct horse\"}").status == 403);
    assert(local_post(main_port, host->local_key, "/api/password", "{\"password\":\"correct horse\"}").status == 200);
    char stored[PWA_VERIFIER_CAP];
    tr_settings_load_password_verifier(stored, sizeof(stored));
    assert(pwa_verify(stored, "correct horse", 13) && !strstr(stored, "correct"));

    const char *closed[][2] = {
        {"GET", "/api/status"}, {"GET", "/api/peers"}, {"POST", "/api/offer"}, {"GET", "/api/clipboard"},
        {"POST", "/api/clipboard"}, {"POST", "/api/files/upload"}, {"POST", "/api/displays"},
        {"DELETE", "/api/sessions/x"}, {"POST", "/api/update/install"}, {"GET", "/%61pi/status"},
    };
    for (size_t i = 0; i < sizeof(closed) / sizeof(closed[0]); ++i) {
        r = tailnet(main_port, closed[i][0], closed[i][1], phone, NULL, closed[i][0][0] == 'P' ? "{}" : NULL);
        assert(r.status == 401 && strstr(r.body, "password-required"));
    }
    assert(tailnet(main_port, "GET", "/api/device", phone, NULL, NULL).status == 200);
    assert(tailnet(main_port, "GET", "/api/control-state", phone, NULL, NULL).status == 200);
    assert(tailnet(main_port, "GET", "/", phone, NULL, NULL).status == 200 && !g_index_inlined_status);

    r = tailnet(main_port, "POST", "/api/auth/password", phone, NULL, "{\"password\":\"correct horsf\"}");
    assert(r.status == 401 && !r.cookie[0]);
    r = tailnet(main_port, "POST", "/api/auth/password", phone, NULL, "{\"password\":\"correct horse\"}");
    assert(r.status == 200 && r.cookie[0]);
    char signed_in[128];
    snprintf(signed_in, sizeof(signed_in), "%s", r.cookie);

    r = tailnet(main_port, "GET", "/api/peers", phone, signed_in, NULL);
    assert(r.status == 200);
    assert_peer_row_json(r.body);
    assert(tailnet(main_port, "GET", "/", phone, signed_in, NULL).status == 200 && g_index_inlined_status);
    /* The same cookie from another device is worth nothing. */
    assert(tailnet(main_port, "GET", "/api/peers", "100.64.0.98", signed_in, NULL).status == 401);
    /* Neither is it a way to change the password. */
    assert(tailnet(main_port, "POST", "/api/password", phone, signed_in, "{\"clear\":true}").status == 403);

    /* Five wrong guesses in a minute lock that device out, and only that one. */
    for (int i = 0; i < 5; ++i) {
        assert(tailnet(main_port, "POST", "/api/auth/password", "100.64.0.66", NULL,
                       "{\"password\":\"guess number\"}").status == 401);
    }
    assert(tailnet(main_port, "POST", "/api/auth/password", "100.64.0.66", NULL,
                   "{\"password\":\"correct horse\"}").status == 429);
    assert(tailnet(main_port, "POST", "/api/auth/password", "100.64.0.67", NULL,
                   "{\"password\":\"correct horse\"}").status == 200);

    /* A new password signs everyone out. */
    assert(local_post(main_port, host->local_key, "/api/password", "{\"password\":\"battery staple\"}").status == 200);
    assert(tailnet(main_port, "GET", "/api/peers", phone, signed_in, NULL).status == 401);
    r = tailnet(main_port, "POST", "/api/auth/password", phone, NULL, "{\"password\":\"battery staple\"}");
    assert(r.status == 200);
    snprintf(signed_in, sizeof(signed_in), "%s", r.cookie);

    /* Other settings keep the password, and the password keeps other settings. */
    assert(tr_settings_save_share_tab_is_direct(true));
    tr_settings_load_password_verifier(stored, sizeof(stored));
    assert(pwa_verify(stored, "battery staple", 14));
    assert(tr_settings_load_share_tab_is_direct());

    /* 3. Direct Network authenticated remote request -> 403 */
    snprintf(req, sizeof(req),
             "GET /api/peers HTTP/1.1\r\n"
             "Host: 127.0.0.1:%u\r\n"
             "Cookie: tr_auth=%s\r\n"
             "Connection: close\r\n\r\n",
             (unsigned)direct_port, host->direct_token);
    r = send_http(direct_port, req);
    assert(r.status == 403);

    /* 4. Direct Network unauthenticated remote request -> 401 */
    snprintf(req, sizeof(req),
             "GET /api/peers HTTP/1.1\r\n"
             "Host: 127.0.0.1:%u\r\n"
             "Connection: close\r\n\r\n",
             (unsigned)direct_port);
    r = send_http(direct_port, req);
    assert(r.status == 401);

    /* 5. Unauthenticated / untrusted remote requests on main listener -> 403 */
    snprintf(req, sizeof(req),
             "GET /api/peers HTTP/1.1\r\n"
             "Host: linux.ts.net:7443\r\n"
             "Connection: close\r\n\r\n");
    assert(send_http(main_port, req).status == 403);

    snprintf(req, sizeof(req),
             "GET /api/peers HTTP/1.1\r\n"
             "Host: other.ts.net:7443\r\n"
             "X-Forwarded-For: 100.64.0.99\r\n"
             "Connection: close\r\n\r\n");
    assert(send_http(main_port, req).status == 403);

    snprintf(req, sizeof(req),
             "GET /api/peers HTTP/1.1\r\n"
             "Host: linux.ts.net:7443\r\n"
             "X-Forwarded-For: 192.168.1.50\r\n"
             "Connection: close\r\n\r\n");
    assert(send_http(main_port, req).status == 403);

    snprintf(req, sizeof(req),
             "GET /api/peers HTTP/1.1\r\n"
             "Host: linux.ts.net:7443\r\n"
             "X-Forwarded-For: 100.64.0.99\r\n"
             "Tailscale-Funnel-Request: ?1\r\n"
             "Connection: close\r\n\r\n");
    assert(send_http(main_port, req).status == 403);

    g_trusted_proxy = false;
    snprintf(req, sizeof(req),
             "GET /api/peers HTTP/1.1\r\n"
             "Host: linux.ts.net:7443\r\n"
             "X-Forwarded-For: 100.64.0.99\r\n"
             "Connection: close\r\n\r\n");
    assert(send_http(main_port, req).status == 403);
    g_trusted_proxy = true;

    /* 6. Local-only admin route remains 403 for Tailscale remote viewer */
    assert(tailnet(main_port, "POST", "/api/direct", phone, signed_in, "{\"enabled\":false}").status == 403);

    /* 7. Removing the password closes remote access again */
    assert(local_post(main_port, host->local_key, "/api/password", "{\"clear\":true}").status == 200);
    r = tailnet(main_port, "GET", "/api/peers", phone, signed_in, NULL);
    assert(r.status == 401 && strstr(r.body, "password-not-set"));

    tailhttp_stop(host->direct_http);
    tailhttp_destroy(host->direct_http);
    tailhttp_stop(host->http);
    tailhttp_destroy(host->http);
    pthread_mutex_destroy(&host->password_kdf_mu);
    pthread_mutex_destroy(&host->direct_ctrl_mu);
    pthread_mutex_destroy(&host->mu);
    free(host);

    char wol_path[512];
    snprintf(wol_path, sizeof(wol_path), "%s/wol-cache.json", dir);
    (void)unlink(wol_path);
    (void)unlink(settings_path);
    (void)rmdir(dir);
    unsetenv("TAILREMOTE_SETTINGS_PATH");

    printf("test_peers_auth: PASS\n");
    return 0;
}
