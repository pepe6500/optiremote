#include "tr_host_internal.h"
#include "tr_settings.h"
#include "tr_tailscale_proxy_peer.h"

#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TR_AUTH_MAX_FAILS            5
#define TR_AUTH_WINDOW_MS            60000ULL

static bool is_loopback_ip(const char *ip) {
    return ip && (strcmp(ip, "127.0.0.1") == 0 || strcmp(ip, "::1") == 0);
}

static bool extract_xff_last_ip(const tailhttp_req_t *req, char *out, size_t cap) {
    if (!req || !out || cap == 0) return false;
    const char *xff = tailhttp_header(req, "X-Forwarded-For");
    if (!xff || !xff[0]) return false;
    const char *last = strrchr(xff, ',');
    const char *p = last ? last + 1 : xff;
    while (*p == ' ' || *p == '\t') p++;
    snprintf(out, cap, "%s", p);
    size_t l = strlen(out);
    while (l > 0 && (out[l - 1] == ' ' || out[l - 1] == '\t')) out[--l] = '\0';
    return out[0] != '\0';
}

void tr_host_get_caller_ip(const tr_host_t *host, const tailhttp_req_t *req, bool is_direct_req,
                           char *out, size_t cap) {
    if (!is_direct_req && !host->cfg.direct_mode) {
        if (extract_xff_last_ip(req, out, cap)) {
            return;
        }
    }
    snprintf(out, cap, "%s", req->peer_ip);
}

bool tr_host_is_local_request(const tr_host_t *host, const tailhttp_req_t *req, bool is_direct_req) {
    if (!host || !req || is_direct_req || host->cfg.direct_mode) return false;
    if (!is_loopback_ip(req->peer_ip)) return false;
    if (tailhttp_header(req, "X-Forwarded-For") != NULL) return false;
    const char *host_hdr = tailhttp_header(req, "Host");
    if (!host_hdr || !host_hdr[0]) return false;
    uint16_t bound_port = host->http ? tailhttp_port(host->http) : host->cfg.port;
    char expected_host[64];
    snprintf(expected_host, sizeof(expected_host), "127.0.0.1:%u", (unsigned)bound_port);
    if (strcmp(host_hdr, expected_host) != 0) return false;
    const char *local_hdr = tailhttp_header(req, TR_LOCAL_KEY_HEADER);
    if (!local_hdr || !local_hdr[0] || !host->local_key[0]) return false;
    return tailhttp_const_time_eq(local_hdr, host->local_key);
}

static bool is_tailnet_ip(const char *ip) {
    if (!ip || !ip[0]) return false;
    struct in_addr v4;
    if (inet_pton(AF_INET, ip, &v4) == 1) {
        uint32_t addr = ntohl(v4.s_addr);
        return (addr & 0xFFC00000u) == 0x64400000u;
    }
    struct in6_addr v6;
    if (inet_pton(AF_INET6, ip, &v6) == 1) {
        return v6.s6_addr[0] == 0xfd && v6.s6_addr[1] == 0x7a &&
               v6.s6_addr[2] == 0x11 && v6.s6_addr[3] == 0x5c &&
               v6.s6_addr[4] == 0xa1 && v6.s6_addr[5] == 0xe0;
    }
    return false;
}

static int fails_retry_after(tr_host_t *host, auth_fail_entry_t *fails, const char *ip) {
    uint64_t now = tr_host_now_ms();
    int retry_after = 0;
    pthread_mutex_lock(&host->mu);
    for (int i = 0; i < TR_MAX_AUTH_TRACK; ++i) {
        if (fails[i].ip[0] && strcmp(fails[i].ip, ip) == 0) {
            if (now - fails[i].window_start_ms >= TR_AUTH_WINDOW_MS) {
                fails[i].ip[0] = '\0';
                fails[i].fails = 0;
            } else if (fails[i].fails >= TR_AUTH_MAX_FAILS) {
                uint64_t elapsed = now - fails[i].window_start_ms;
                uint64_t rem = (elapsed < TR_AUTH_WINDOW_MS) ? (TR_AUTH_WINDOW_MS - elapsed) : 1000ULL;
                retry_after = (int)((rem + 999ULL) / 1000ULL);
            }
            break;
        }
    }
    pthread_mutex_unlock(&host->mu);
    if (retry_after > 60) retry_after = 60;
    return retry_after;
}

#define TR_CLEAR_AUTH_COOKIE_HDR "Set-Cookie: tr_auth=; HttpOnly; SameSite=Lax; Path=/; Max-Age=0\r\n"

static void auth_send_rate_limited(tailhttp_conn_t *conn, int retry_after, bool clear_cookie) {
    if (retry_after < 1) retry_after = 1;
    char extra[160];
    snprintf(extra, sizeof(extra), "Retry-After: %d\r\n%s",
             retry_after, clear_cookie ? TR_CLEAR_AUTH_COOKIE_HDR : "");
    static const char body[] =
        "{\"error\":\"Too many failed attempts. Try again in a minute.\",\"authRequired\":true}";
    tailhttp_send_json(conn, 429, body, sizeof(body) - 1, extra);
}

static void fails_record(tr_host_t *host, auth_fail_entry_t *fails, const char *ip) {
    uint64_t now = tr_host_now_ms();
    pthread_mutex_lock(&host->mu);
    int slot = -1;
    int oldest_slot = 0;
    uint64_t oldest_ms = UINT64_MAX;
    for (int i = 0; i < TR_MAX_AUTH_TRACK; ++i) {
        auth_fail_entry_t *cur = &fails[i];
        if (cur->ip[0] && strcmp(cur->ip, ip) == 0) {
            slot = i;
            break;
        }
        if (!cur->ip[0] || now - cur->window_start_ms >= TR_AUTH_WINDOW_MS) {
            if (slot < 0) slot = i;
        } else if (cur->window_start_ms < oldest_ms) {
            oldest_ms = cur->window_start_ms;
            oldest_slot = i;
        }
    }
    if (slot < 0) slot = oldest_slot;
    auth_fail_entry_t *e = &fails[slot];
    if (strcmp(e->ip, ip) != 0 || now - e->window_start_ms >= TR_AUTH_WINDOW_MS) {
        snprintf(e->ip, sizeof(e->ip), "%s", ip);
        e->fails = 1;
        e->window_start_ms = now;
    } else {
        e->fails++;
    }
    pthread_mutex_unlock(&host->mu);
}

static void fails_clear(tr_host_t *host, auth_fail_entry_t *fails, const char *ip) {
    pthread_mutex_lock(&host->mu);
    for (int i = 0; i < TR_MAX_AUTH_TRACK; ++i) {
        if (fails[i].ip[0] && strcmp(fails[i].ip, ip) == 0) {
            fails[i].ip[0] = '\0';
            fails[i].fails = 0;
            break;
        }
    }
    pthread_mutex_unlock(&host->mu);
}

static int auth_rate_limit_retry_after(tr_host_t *host, const char *ip) {
    return fails_retry_after(host, host->auth_fails, ip);
}

static void auth_record_failure(tr_host_t *host, const char *ip) {
    fails_record(host, host->auth_fails, ip);
}

static void auth_clear_failures(tr_host_t *host, const char *ip) {
    fails_clear(host, host->auth_fails, ip);
}

static void auth_clear_all_failures_locked(tr_host_t *host) {
    memset(host->auth_fails, 0, sizeof(host->auth_fails));
}

static bool host_is_streaming(const tailhttp_req_t *req, void *userdata) {
    (void)userdata;
    return strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/files/upload") == 0;
}

static void host_on_direct_request(tailhttp_conn_t *conn, const tailhttp_req_t *req, void *userdata);

tailhttp_server_t *tr_host_start_direct_listener(tr_host_t *host, uint16_t port) {
    tailhttp_config_t dcfg;
    memset(&dcfg, 0, sizeof(dcfg));
    dcfg.bind_addr = "0.0.0.0";
    dcfg.port = port;
    dcfg.on_request = host_on_direct_request;
    dcfg.is_streaming = host_is_streaming;
    dcfg.userdata = host;
    tailhttp_server_t *srv = tailhttp_create(&dcfg);
    if (srv && tailhttp_start(srv) == 0) {
        return srv;
    }
    if (srv) tailhttp_destroy(srv);
    return NULL;
}

static void handle_direct_control(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req) {
    tr_jv_t *body = tr_json_parse(req->body ? req->body : "", req->body_len);
    const tr_jv_t *en_val = tr_jv_get(body, "enabled");
    const tr_jv_t *port_val = tr_jv_get(body, "port");
    bool want_rotate = tr_jv_bool(tr_jv_get(body, "rotate"), false) ||
                       tr_jv_bool(tr_jv_get(body, "rotateToken"), false);
    bool has_enabled = (en_val != NULL);
    bool want_enabled = has_enabled ? tr_jv_bool(en_val, false) : false;
    bool has_port = (port_val != NULL);
    uint16_t main_port = host->http ? tailhttp_port(host->http) : host->cfg.port;
    uint16_t parsed_port = 0;
    bool port_ok = !has_port || tr_settings_parse_direct_port_jv(port_val, main_port, &parsed_port);
    tr_json_free(body);

    if (!port_ok) {
        tailhttp_send_error(conn, 400,
                            "Port must be between 1024 and 65535 (excluding 7443 and 17581).",
                            NULL, false);
        return;
    }

    pthread_mutex_lock(&host->direct_ctrl_mu);

    pthread_mutex_lock(&host->mu);
    bool direct_mode = host->cfg.direct_mode;
    bool was_enabled = (host->direct_http != NULL);
    uint16_t prev_port = host->direct_port ? host->direct_port : TR_DIRECT_DEFAULT_PORT;
    char cand_tok[65];
    snprintf(cand_tok, sizeof(cand_tok), "%s", host->direct_token);
    pthread_mutex_unlock(&host->mu);

    if (want_rotate) {
        if (tr_host_generate_direct_token(cand_tok, sizeof(cand_tok)) != 0) {
            pthread_mutex_unlock(&host->direct_ctrl_mu);
            tailhttp_send_error(conn, 500, "Failed to generate Direct Network token.", NULL, false);
            return;
        }
    }

    uint16_t target_port = has_port ? parsed_port : prev_port;
    bool port_changed = has_port && (target_port != prev_port);
    bool next_enabled = direct_mode ? true : (has_enabled ? want_enabled : was_enabled);
    bool need_start = !direct_mode && next_enabled && (!was_enabled || port_changed);

    tailhttp_server_t *new_srv = NULL;
    if (need_start) {
        new_srv = tr_host_start_direct_listener(host, target_port);
        if (!new_srv) {
            pthread_mutex_lock(&host->mu);
            snprintf(host->direct_error, sizeof(host->direct_error),
                     "Failed to bind Direct Network port %u.", (unsigned)target_port);
            pthread_mutex_unlock(&host->mu);
            pthread_mutex_unlock(&host->direct_ctrl_mu);
            char emsg[128];
            snprintf(emsg, sizeof(emsg), "Failed to bind Direct Network port %u.", (unsigned)target_port);
            tailhttp_send_error(conn, 500, emsg, NULL, false);
            return;
        }
        target_port = tailhttp_port(new_srv);
    }

    if (!direct_mode) {
        tr_direct_settings_t ds;
        memset(&ds, 0, sizeof(ds));
        ds.enabled = next_enabled;
        ds.port = target_port;
        snprintf(ds.token, sizeof(ds.token), "%s", cand_tok);
        if (!tr_settings_save_direct(&ds)) {
            if (new_srv) {
                tailhttp_stop(new_srv);
                tailhttp_destroy(new_srv);
            }
            pthread_mutex_unlock(&host->direct_ctrl_mu);
            tailhttp_send_error(conn, 500, "Failed to persist Direct Network settings.", NULL, false);
            return;
        }
    }

    tailhttp_server_t *to_stop = NULL;
    tr_session_t *to_close[TR_MAX_SESSIONS];
    int close_count = 0;
    bool need_wake = false;

    pthread_mutex_lock(&host->mu);
    snprintf(host->direct_token, sizeof(host->direct_token), "%s", cand_tok);
    if (!direct_mode) {
        if (new_srv) {
            to_stop = host->direct_http;
            host->direct_http = new_srv;
        } else if (!next_enabled && host->direct_http) {
            to_stop = host->direct_http;
            host->direct_http = NULL;
        }
        host->direct_port = target_port;
        host->direct_want_enabled = next_enabled;
        host->direct_error[0] = '\0';
    }
    if (want_rotate || port_changed || (has_enabled && !want_enabled)) {
        auth_clear_all_failures_locked(host);
        host->direct_auth_gen++;
        for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
            tr_session_t *s = host->sessions[i];
            if (s && s->direct) {
                tr_host_detach_session_locked(host, s);
                to_close[close_count++] = s;
            }
        }
        if (close_count > 0) {
            tr_host_refresh_idle_inhibit_locked(host);
            need_wake = tr_host_update_idle_state_locked(host);
        }
    }
    bool enabled = direct_mode || (host->direct_http != NULL);
    uint16_t port = direct_mode
                        ? (host->http ? tailhttp_port(host->http) : host->cfg.port)
                        : (host->direct_port ? host->direct_port : TR_DIRECT_DEFAULT_PORT);
    pthread_mutex_unlock(&host->mu);

    pthread_mutex_unlock(&host->direct_ctrl_mu);

    tr_host_sync_direct_mdns(host);

    if (close_count > 0) {
        tr_host_sync_sleep_inhibit(host);
    }
    for (int i = 0; i < close_count; ++i) {
        tr_host_teardown_session_resources(to_close[i]);
    }
    if (need_wake) tr_host_wake_reaper(host);
    if (to_stop) {
        tailhttp_stop(to_stop);
        tailhttp_destroy(to_stop);
    }

    tr_jb_t jb;
    tr_jb_init(&jb, 192);
    tr_jb_obj_begin(&jb);
    tr_jb_kv_bool(&jb, "enabled", enabled);
    tr_jb_kv_uint(&jb, "port", port);
    tr_jb_kv_str(&jb, "token", cand_tok);
    tr_jb_obj_end(&jb);
    size_t jlen = 0;
    char *json = tr_jb_take(&jb, &jlen);
    tailhttp_send_json(conn, 200, json, jlen, NULL);
    free(json);
}

/* ---- Remote password (Tailscale mode) ---- */

/* Calls other hosts on the tailnet make without a person at the keyboard: finding this
 * computer, asking who controls whom, and relaying a Wake-on-LAN packet. None of them
 * shows the screen, sends input or touches files. */
static bool reachable_without_password(const tailhttp_req_t *req) {
    bool get = strcmp(req->method, "GET") == 0 || strcmp(req->method, "HEAD") == 0;
    bool post = strcmp(req->method, "POST") == 0;
    if (strcmp(req->path, "/api/device") == 0) return get;
    if (strcmp(req->path, "/api/control-state") == 0) return true;
    return post && (strcmp(req->path, "/api/wake") == 0 ||
                    strcmp(req->path, "/api/auth/password") == 0);
}

static bool password_session_ok(tr_host_t *host, const tailhttp_req_t *req, const char *caller_ip,
                                uint64_t *gen_out) {
    char token[PWA_TOKEN_CAP + 8] = {0};
    if (!tailhttp_cookie(req, PWA_COOKIE_NAME, token, sizeof(token))) return false;
    pthread_mutex_lock(&host->mu);
    bool ok = host->password_verifier[0] &&
              pwa_session_check(&host->password_sessions, caller_ip, token, tr_host_now_ms());
    *gen_out = host->password_gen;
    pthread_mutex_unlock(&host->mu);
    return ok;
}

static void send_password_needed(tr_host_t *host, tailhttp_conn_t *conn) {
    pthread_mutex_lock(&host->mu);
    bool is_set = host->password_verifier[0] != '\0';
    pthread_mutex_unlock(&host->mu);
    if (is_set) {
        tailhttp_send_error(conn, 401, "Password required.", "password-required", true);
    } else {
        tailhttp_send_error(conn, 401, "No remote password has been set on this computer yet.",
                            "password-not-set", true);
    }
}

static void handle_password_sign_in(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req,
                                    const char *caller_ip) {
    tr_jv_t *body = tr_json_parse(req->body ? req->body : "", req->body_len);
    const char *given = tr_jv_str(tr_jv_get(body, "password"), "");
    char password[PWA_MAX_BYTES + 1];
    size_t len = strlen(given);
    bool usable = len > 0 && len <= PWA_MAX_BYTES;
    if (usable) memcpy(password, given, len + 1);
    tr_json_free(body);
    if (!usable) {
        tailhttp_send_error(conn, 400, "Enter the password to connect.", NULL, true);
        return;
    }

    /* One derivation at a time, with the limit checked inside: a burst of parallel
     * guesses gets no more tries than a queue of them would. */
    pthread_mutex_lock(&host->password_kdf_mu);
    int retry_after = fails_retry_after(host, host->password_fails, caller_ip);
    char verifier[PWA_VERIFIER_CAP];
    pthread_mutex_lock(&host->mu);
    memcpy(verifier, host->password_verifier, sizeof(verifier));
    pthread_mutex_unlock(&host->mu);
    bool ok = retry_after == 0 && verifier[0] && pwa_verify(verifier, password, len);
    pwa_wipe(password, sizeof(password));

    char token[PWA_TOKEN_CAP] = {0};
    if (ok) {
        fails_clear(host, host->password_fails, caller_ip);
        pthread_mutex_lock(&host->mu);
        if (strcmp(verifier, host->password_verifier) == 0) {
            (void)pwa_session_issue(&host->password_sessions, caller_ip, tr_host_now_ms(), token);
        }
        pthread_mutex_unlock(&host->mu);
    } else if (retry_after == 0) {
        fails_record(host, host->password_fails, caller_ip);
    }
    pthread_mutex_unlock(&host->password_kdf_mu);

    if (retry_after > 0) {
        auth_send_rate_limited(conn, retry_after, false);
        return;
    }
    if (!token[0]) {
        tailhttp_send_error(conn, 401, "Incorrect password.", NULL, true);
        return;
    }
    char cookie[192];
    snprintf(cookie, sizeof(cookie),
             "Set-Cookie: " PWA_COOKIE_NAME "=%s; HttpOnly; Secure; SameSite=Strict; Path=/\r\n", token);
    tailhttp_send_json(conn, 200, "{\"ok\":true}", 11, cookie);
}

/* Set, change or remove the password. Only from this computer. */
static void handle_password_control(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req) {
    tr_jv_t *body = tr_json_parse(req->body ? req->body : "", req->body_len);
    bool clear = tr_jv_bool(tr_jv_get(body, "clear"), false);
    const char *password = tr_jv_str(tr_jv_get(body, "password"), "");
    char verifier[PWA_VERIFIER_CAP] = {0};
    bool acceptable = clear || pwa_password_acceptable(password, strlen(password));
    bool made = acceptable && (clear || pwa_make_verifier(password, strlen(password), verifier));
    tr_json_free(body);
    if (!acceptable) {
        tailhttp_send_error(conn, 400, "Use at least 8 characters.", NULL, false);
        return;
    }
    if (!made || !tr_settings_save_password_verifier(verifier)) {
        tailhttp_send_error(conn, 500, "Could not save the password.", NULL, false);
        return;
    }

    /* Everyone signed in with the old password has to sign in again. */
    tr_session_t *to_close[TR_MAX_SESSIONS];
    int close_count = 0;
    bool need_wake = false;
    pthread_mutex_lock(&host->mu);
    memcpy(host->password_verifier, verifier, sizeof(host->password_verifier));
    host->password_gen++;
    pwa_session_clear(&host->password_sessions);
    memset(host->password_fails, 0, sizeof(host->password_fails));
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        tr_session_t *s = host->sessions[i];
        if (s && !s->direct) {
            tr_host_detach_session_locked(host, s);
            to_close[close_count++] = s;
        }
    }
    if (close_count > 0) {
        tr_host_refresh_idle_inhibit_locked(host);
        need_wake = tr_host_update_idle_state_locked(host);
    }
    pthread_mutex_unlock(&host->mu);
    if (close_count > 0) tr_host_sync_sleep_inhibit(host);
    for (int i = 0; i < close_count; ++i) tr_host_teardown_session_resources(to_close[i]);
    if (need_wake) tr_host_wake_reaper(host);

    const char *reply = clear ? "{\"ok\":true,\"passwordSet\":false}" : "{\"ok\":true,\"passwordSet\":true}";
    tailhttp_send_json(conn, 200, reply, strlen(reply), NULL);
}

static void host_handle_request(tr_host_t *host, tailhttp_conn_t *conn,
                                const tailhttp_req_t *req, bool is_direct_req) {
    /* Reject public Tailscale Funnel requests */
    if (tailhttp_header(req, "Tailscale-Funnel-Request") != NULL) {
        tailhttp_send_error(conn, 403, "Private connection required.", NULL, false);
        return;
    }

    const char *host_hdr = tailhttp_header(req, "Host");
    if (!host_hdr || !host_hdr[0]) {
        tailhttp_send_error(conn, 403, "Host header required.", NULL, false);
        return;
    }

    bool local = tr_host_is_local_request(host, req, is_direct_req);
    char expected_origin[320];
    expected_origin[0] = '\0';

    if (is_direct_req) {
        snprintf(expected_origin, sizeof(expected_origin), "http://%s", host_hdr);
    } else if (local) {
        uint16_t bound_port = host->http ? tailhttp_port(host->http) : host->cfg.port;
        snprintf(expected_origin, sizeof(expected_origin), "http://127.0.0.1:%u",
                 (unsigned)bound_port);
    } else {
        char caller_ip[64] = {0};
        uint16_t bound_port = host->http ? tailhttp_port(host->http) : host->cfg.port;
        if (!is_loopback_ip(req->peer_ip) ||
            !tr_tailscale_is_trusted_loopback_proxy(req->peer_ip, req->peer_port, bound_port) ||
            !extract_xff_last_ip(req, caller_ip, sizeof(caller_ip))) {
            tailhttp_send_error(conn, 403, "Private connection required.", NULL, false);
            return;
        }
        bool allowed = false;
        pthread_mutex_lock(&host->mu);
        if (strncmp(host->ts.url, "https://", 8) == 0 && host->ts.url[8] != '\0') {
            const char *ts_authority = host->ts.url + 8;
            if (strcmp(host_hdr, ts_authority) == 0 && is_tailnet_ip(caller_ip)) {
                snprintf(expected_origin, sizeof(expected_origin), "%s", host->ts.url);
                allowed = true;
            }
        }
        pthread_mutex_unlock(&host->mu);
        if (!allowed) {
            tailhttp_send_error(conn, 403, "Unknown host.", NULL, false);
            return;
        }
    }

    /* Enforce Origin match on state-changing API requests */
    if (strcmp(req->method, "POST") == 0 || strcmp(req->method, "DELETE") == 0 ||
        strcmp(req->method, "PUT") == 0 || strcmp(req->method, "PATCH") == 0) {
        const char *origin = tailhttp_header(req, "Origin");
        if (!tailhttp_origin_matches(origin, expected_origin)) {
            tailhttp_send_error(conn, 403, "Open this action from TailRemote.", NULL, false);
            return;
        }
    }

    /* Direct Network authentication */
    uint64_t direct_auth_gen = 0;
    bool direct_cookie_auth = false;
    bool clear_stale_cookie = false;
    if (is_direct_req) {
        if (strcmp(req->method, "GET") == 0 &&
            (strncmp(req->path, "/T/", 3) == 0 || strncmp(req->path, "/t/", 3) == 0)) {
            const char *ptok = req->path + 3;
            if (ptok[0] && strchr(ptok, '/') == NULL) {
                int retry_after = auth_rate_limit_retry_after(host, req->peer_ip);
                if (retry_after > 0) {
                    auth_send_rate_limited(conn, retry_after, false);
                    return;
                }
                char cur_tok[65] = {0};
                pthread_mutex_lock(&host->mu);
                snprintf(cur_tok, sizeof(cur_tok), "%s", host->direct_token);
                pthread_mutex_unlock(&host->mu);
                if (tr_host_direct_token_matches(ptok, cur_tok)) {
                    auth_clear_failures(host, req->peer_ip);
                    char hdr[320];
                    snprintf(hdr, sizeof(hdr),
                             "Location: /\r\n"
                             "Cache-Control: no-store\r\n"
                             "Referrer-Policy: no-referrer\r\n"
                             "X-Frame-Options: DENY\r\n"
                             "Set-Cookie: tr_auth=%s; HttpOnly; SameSite=Lax; Path=/; Max-Age=31536000\r\n",
                             cur_tok);
                    tailhttp_send_bytes(conn, 302, "text/plain", "", 0, hdr);
                    return;
                }
                auth_record_failure(host, req->peer_ip);
                tailhttp_send_bytes(conn, 302, "text/plain", "", 0,
                                    "Location: /\r\nCache-Control: no-store\r\nX-Frame-Options: DENY\r\n");
                return;
            }
        }

        char qtok[128] = {0};
        if (strcmp(req->method, "GET") == 0 && strncmp(req->path, "/api/", 5) != 0 &&
            tailhttp_query_param(req, "token", qtok, sizeof(qtok)) && qtok[0]) {
            int retry_after = auth_rate_limit_retry_after(host, req->peer_ip);
            if (retry_after > 0) {
                auth_send_rate_limited(conn, retry_after, false);
                return;
            }
            char cur_tok[65] = {0};
            pthread_mutex_lock(&host->mu);
            snprintf(cur_tok, sizeof(cur_tok), "%s", host->direct_token);
            pthread_mutex_unlock(&host->mu);
            if (tr_host_direct_token_matches(qtok, cur_tok)) {
                auth_clear_failures(host, req->peer_ip);
                char cookie_hdr[256];
                snprintf(cookie_hdr, sizeof(cookie_hdr),
                         "Cache-Control: no-store\r\n"
                         "Referrer-Policy: no-referrer\r\n"
                         "Set-Cookie: tr_auth=%s; HttpOnly; SameSite=Strict; Path=/; Max-Age=31536000\r\n",
                         cur_tok);
                tr_host_handle_index_html(host, conn, req, is_direct_req, true, cookie_hdr);
                return;
            }
            auth_record_failure(host, req->peer_ip);
        }

        if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/auth") == 0) {
            int retry_after = auth_rate_limit_retry_after(host, req->peer_ip);
            if (retry_after > 0) {
                auth_send_rate_limited(conn, retry_after, false);
                return;
            }
            tr_jv_t *body = tr_json_parse(req->body ? req->body : "", req->body_len);
            const char *tok = tr_jv_str(tr_jv_get(body, "token"), "");
            char cur_tok[65] = {0};
            pthread_mutex_lock(&host->mu);
            snprintf(cur_tok, sizeof(cur_tok), "%s", host->direct_token);
            pthread_mutex_unlock(&host->mu);
            bool valid = tr_host_direct_token_matches(tok, cur_tok);
            tr_json_free(body);
            if (!valid) {
                auth_record_failure(host, req->peer_ip);
                tailhttp_send_error(conn, 401, "Invalid access token.", NULL, true);
                return;
            }
            auth_clear_failures(host, req->peer_ip);
            char cookie_hdr[256];
            snprintf(cookie_hdr, sizeof(cookie_hdr),
                     "Set-Cookie: tr_auth=%s; HttpOnly; SameSite=Strict; Path=/; Max-Age=31536000\r\n",
                     cur_tok);
            tailhttp_send_json(conn, 200, "{}", 2, cookie_hdr);
            return;
        }

        char cookie_val[128] = {0};
        if (tailhttp_cookie(req, "tr_auth", cookie_val, sizeof(cookie_val))) {
            int retry_after = auth_rate_limit_retry_after(host, req->peer_ip);
            if (retry_after > 0) {
                auth_send_rate_limited(conn, retry_after, false);
                return;
            }
            char cur_tok[65] = {0};
            uint64_t gen = 0;
            pthread_mutex_lock(&host->mu);
            snprintf(cur_tok, sizeof(cur_tok), "%s", host->direct_token);
            gen = host->direct_auth_gen;
            pthread_mutex_unlock(&host->mu);
            if (cur_tok[0] && tailhttp_const_time_eq(cookie_val, cur_tok)) {
                direct_cookie_auth = true;
                direct_auth_gen = gen;
            } else {
                auth_record_failure(host, req->peer_ip);
                retry_after = auth_rate_limit_retry_after(host, req->peer_ip);
                if (retry_after > 0) {
                    auth_send_rate_limited(conn, retry_after, true);
                    return;
                }
                clear_stale_cookie = true;
            }
        }

        if (strncmp(req->path, "/api/", 5) == 0 && !direct_cookie_auth) {
            if (clear_stale_cookie) {
                static const char unauth[] = "{\"error\":\"Authentication required.\",\"authRequired\":true}";
                tailhttp_send_json(conn, 401, unauth, sizeof(unauth) - 1, TR_CLEAR_AUTH_COOKIE_HDR);
            } else {
                tailhttp_send_error(conn, 401, "Authentication required.", NULL, true);
            }
            return;
        }
    }

    /* Remote password for everyone who comes in over the tailnet */
    bool password_ok = local;
    uint64_t offer_auth_gen = direct_auth_gen;
    if (!is_direct_req) {
        uint64_t gen = 0;
        char caller_ip[64] = {0};
        tr_host_get_caller_ip(host, req, is_direct_req, caller_ip, sizeof(caller_ip));
        if (local) {
            pthread_mutex_lock(&host->mu);
            gen = host->password_gen;
            pthread_mutex_unlock(&host->mu);
        } else {
            password_ok = password_session_ok(host, req, caller_ip, &gen);
        }
        offer_auth_gen = gen;
        if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/auth/password") == 0) {
            handle_password_sign_in(host, conn, req, caller_ip);
            return;
        }
        if (strncmp(req->path, "/api/", 5) == 0 && !password_ok && !reachable_without_password(req)) {
            send_password_needed(host, conn);
            return;
        }
    }

    /* API Routes */
    if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/password") == 0) {
        if (!local) {
            tailhttp_send_error(conn, 403, "Local access required.", NULL, false);
            return;
        }
        handle_password_control(host, conn, req);
        return;
    }

    if (strcmp(req->method, "GET") == 0 && strcmp(req->path, "/api/device") == 0) {
        tr_host_handle_device(host, conn, req, is_direct_req);
        return;
    }

    if (strcmp(req->method, "GET") == 0 && strcmp(req->path, "/api/status") == 0) {
        tr_host_handle_status(host, conn, req, is_direct_req);
        return;
    }

    if (strcmp(req->method, "GET") == 0 && strcmp(req->path, "/api/peers") == 0) {
        if (is_direct_req) {
            tailhttp_send_error(conn, 403, "Tailnet access required.", NULL, false);
            return;
        }
        tr_host_handle_peers(host, conn, req);
        return;
    }

    if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/update/install") == 0) {
        tr_host_handle_update_install(host, conn);
        return;
    }

    if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/wake") == 0) {
        tr_host_handle_wake(host, conn, req, is_direct_req, local);
        return;
    }

    if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/direct") == 0) {
        if (!local || is_direct_req) {
            tailhttp_send_error(conn, 403, "Local access required.", NULL, false);
            return;
        }
        handle_direct_control(host, conn, req);
        return;
    }

    if ((strcmp(req->method, "GET") == 0 || strcmp(req->method, "POST") == 0) &&
        strcmp(req->path, "/api/control-state") == 0) {
        tr_host_handle_control_state(host, conn, req, is_direct_req);
        return;
    }

    if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/offer") == 0) {
        tr_host_handle_offer(host, conn, req, is_direct_req, offer_auth_gen);
        return;
    }

    if (strncmp(req->path, "/api/sessions/", 14) == 0) {
        tr_host_handle_session_routes(host, conn, req, is_direct_req);
        return;
    }

    if (strcmp(req->path, "/api/displays") == 0 || strncmp(req->path, "/api/displays/", 14) == 0) {
        tr_host_handle_displays(host, conn, req);
        return;
    }

    if (strcmp(req->path, "/api/drop-target") == 0) {
        tr_host_handle_drop_target(host, conn, req);
        return;
    }

    if (strcmp(req->path, "/api/clipboard") == 0) {
        tr_host_handle_clipboard(host, conn, req);
        return;
    }

    if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/files/upload") == 0) {
        tr_host_handle_upload(host, conn, req);
        return;
    }

    if (strcmp(req->method, "GET") == 0 && strcmp(req->path, "/api/files/download") == 0) {
        tailhttp_send_error(conn, 404, "File is no longer available.", NULL, false);
        return;
    }

    if (strncmp(req->path, "/api/", 5) == 0) {
        tailhttp_send_error(conn, 404, "Endpoint not implemented", NULL, false);
        return;
    }

    /* SPA entry points & static web/ assets */
    if (strcmp(req->path, "/") == 0 || strcmp(req->path, "/index.html") == 0 ||
        strncmp(req->path, "/display/", 9) == 0) {
        /* The start page carries the host status inline, so it needs the password too. */
        bool allow_inline = is_direct_req ? direct_cookie_auth : password_ok;
        const char *extra = clear_stale_cookie
            ? "Cache-Control: no-store\r\n" TR_CLEAR_AUTH_COOKIE_HDR
            : NULL;
        tr_host_handle_index_html(host, conn, req, is_direct_req, allow_inline, extra);
        return;
    }

    tailhttp_serve_static(conn, host->web_dir, req->path);
}

static void host_on_request(tailhttp_conn_t *conn, const tailhttp_req_t *req, void *userdata) {
    tr_host_t *host = (tr_host_t *)userdata;
    host_handle_request(host, conn, req, host->cfg.direct_mode);
}

static void host_on_direct_request(tailhttp_conn_t *conn, const tailhttp_req_t *req, void *userdata) {
    tr_host_t *host = (tr_host_t *)userdata;
    host_handle_request(host, conn, req, true);
}

int tr_host_start_http(tr_host_t *host) {
    tailhttp_config_t hcfg;
    memset(&hcfg, 0, sizeof(hcfg));
    hcfg.bind_addr = host->cfg.direct_mode ? "0.0.0.0" : "127.0.0.1";
    hcfg.port = host->cfg.port;
    hcfg.on_request = host_on_request;
    hcfg.is_streaming = host_is_streaming;
    hcfg.userdata = host;

    host->http = tailhttp_create(&hcfg);
    if (!host->http || tailhttp_start(host->http) != 0) {
        return -1;
    }
    return 0;
}
