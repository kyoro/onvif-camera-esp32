// SPDX-License-Identifier: Apache-2.0
#include "http_server.h"

#include <string.h>

#include "app_config.h"
#include "auth.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "lwip/sockets.h"

static httpd_handle_t s_server;
static uint8_t s_nonce_key[16];
#define NONCE_AGE_S 3600

// One task serves everybody, and the socket timeouts only cover single calls: a client that sends or
// takes a byte every few seconds would block it for hours. So each direction of an exchange has a limit.
#define RECEIVE_LIMIT_S 10
#define SEND_LIMIT_S 20
typedef struct {
    bool sending;
    int64_t until;
} exchange_t;
static exchange_t s_exchange[CONFIG_LWIP_MAX_SOCKETS];

static exchange_t *exchange(int fd)
{
    const int i = fd - LWIP_SOCKET_OFFSET;
    return i >= 0 && i < CONFIG_LWIP_MAX_SOCKETS ? &s_exchange[i] : NULL;
}

static bool in_time(int fd, bool sending)
{
    exchange_t *x = exchange(fd);
    const int64_t now = esp_timer_get_time();
    if (!x) return false;
    if (!x->until || x->sending != sending)
        *x = (exchange_t){sending, now + (sending ? SEND_LIMIT_S : RECEIVE_LIMIT_S) * 1000000LL};
    return now < x->until;
}

static int socket_error(void)
{
    return errno == EAGAIN || errno == EINTR ? HTTPD_SOCK_ERR_TIMEOUT : HTTPD_SOCK_ERR_FAIL;
}

static int limited_recv(httpd_handle_t hd, int fd, char *buf, size_t len, int flags)
{
    if (!in_time(fd, false)) return HTTPD_SOCK_ERR_FAIL;
    const int n = recv(fd, buf, len, flags);
    return n < 0 ? socket_error() : n;
}

static int limited_send(httpd_handle_t hd, int fd, const char *buf, size_t len, int flags)
{
    if (!in_time(fd, true)) return HTTPD_SOCK_ERR_FAIL;
    const int n = send(fd, buf, len, flags);
    return n < 0 ? socket_error() : n;
}

static esp_err_t on_open(httpd_handle_t hd, int fd)
{
    exchange_t *x = exchange(fd);
    if (!x) return ESP_FAIL;
    *x = (exchange_t){0};
    httpd_sess_set_recv_override(hd, fd, limited_recv);
    httpd_sess_set_send_override(hd, fd, limited_send);
    return ESP_OK;
}

void http_server_allow_time(httpd_req_t *req, int seconds)
{
    exchange_t *x = exchange(httpd_req_to_sockfd(req));
    if (x) *x = (exchange_t){false, esp_timer_get_time() + seconds * 1000000LL};
}

esp_err_t http_server_start(void)
{
    // Every malformed request from anywhere in the network would print two lines.
    esp_log_level_set("httpd_parse", ESP_LOG_ERROR);
    esp_log_level_set("httpd_txrx", ESP_LOG_ERROR);
    esp_log_level_set("httpd_uri", ESP_LOG_ERROR);
    esp_fill_random(s_nonce_key, sizeof(s_nonce_key));
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 10240;
    cfg.task_priority = 7; // below video
    cfg.max_open_sockets = 12;
    cfg.max_uri_handlers = 24;
    cfg.lru_purge_enable = true;
    cfg.recv_wait_timeout = 5;
    cfg.send_wait_timeout = 5;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    cfg.keep_alive_enable = true;
    cfg.open_fn = on_open;
    return httpd_start(&s_server, &cfg);
}

httpd_handle_t http_server_handle(void) { return s_server; }

esp_err_t http_server_register(const char *uri, httpd_method_t method, esp_err_t (*handler)(httpd_req_t *), void *ctx)
{
    const httpd_uri_t u = {.uri = uri, .method = method, .handler = handler, .user_ctx = ctx};
    return httpd_register_uri_handler(s_server, &u);
}

uint32_t http_server_client_ip(httpd_req_t *req)
{
    struct sockaddr_storage a;
    socklen_t len = sizeof(a);
    if (getpeername(httpd_req_to_sockfd(req), (struct sockaddr *)&a, &len)) return 0;
#if LWIP_IPV6
    if (a.ss_family == AF_INET6) return ((struct sockaddr_in6 *)&a)->sin6_addr.un.u32_addr[3];
#endif
    return ((struct sockaddr_in *)&a)->sin_addr.s_addr;
}

static auth_result_t check(httpd_req_t *req)
{
    char header[768], nonce[64];
    if (httpd_req_get_hdr_value_str(req, "Authorization", header, sizeof(header)) != ESP_OK) return AUTH_DENIED;
    const app_config_t c = app_config_get();
    if (auth_digest_verify(header, http_method_str(req->method), c.username, c.password, req->uri, NULL, nonce, sizeof(nonce)) != AUTH_OK)
        return AUTH_DENIED;
    return auth_nonce_check(s_nonce_key, http_server_client_ip(req), esp_timer_get_time() / 1000000, NONCE_AGE_S, nonce);
}

bool http_server_is_authorized(httpd_req_t *req) { return check(req) == AUTH_OK; }

void http_server_add_challenge(httpd_req_t *req, char *buf, size_t size)
{
    char nonce[AUTH_NONCE_SIZE];
    auth_nonce_make(s_nonce_key, http_server_client_ip(req), esp_timer_get_time() / 1000000, nonce);
    snprintf(buf, size, "Digest realm=\"" AUTH_REALM "\", qop=\"auth\", algorithm=MD5, nonce=\"%s\"%s", nonce,
             check(req) == AUTH_STALE ? ", stale=true" : "");
    httpd_resp_set_status(req, "401 Unauthorized");
    httpd_resp_set_hdr(req, "WWW-Authenticate", buf);
}

bool http_server_require_auth(httpd_req_t *req)
{
    if (check(req) == AUTH_OK) return true;
    char challenge[192];
    http_server_add_challenge(req, challenge, sizeof(challenge));
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_sendstr(req, "Sign in with the camera's user name and password.\n");
    return false;
}

char *http_server_read_body(httpd_req_t *req, size_t max)
{
    if (req->content_len > max) {
        httpd_resp_send_err(req, HTTPD_413_CONTENT_TOO_LARGE, "too large");
        return NULL;
    }
    char *buf = heap_caps_malloc(req->content_len + 1, MALLOC_CAP_SPIRAM);
    if (!buf) {
        httpd_resp_send_500(req);
        return NULL;
    }
    size_t n = 0;
    while (n < req->content_len) {
        const int r = httpd_req_recv(req, buf + n, req->content_len - n);
        if (r <= 0) { // the server closes the connection when the handler fails
            if (r == HTTPD_SOCK_ERR_TIMEOUT) httpd_resp_send_408(req);
            free(buf);
            return NULL;
        }
        n += r;
    }
    buf[n] = 0;
    return buf;
}

void http_server_local_ip(httpd_req_t *req, char out[16])
{
    struct sockaddr_storage a;
    socklen_t len = sizeof(a);
    strcpy(out, "0.0.0.0");
    if (getsockname(httpd_req_to_sockfd(req), (struct sockaddr *)&a, &len)) return;
    if (a.ss_family == AF_INET) inet_ntoa_r(((struct sockaddr_in *)&a)->sin_addr, out, 16);
#if LWIP_IPV6
    else if (a.ss_family == AF_INET6) // IPv4 clients of the dual-stack socket show up as ::ffff:a.b.c.d
        inet_ntoa_r(((struct sockaddr_in6 *)&a)->sin6_addr.un.u32_addr[3], out, 16);
#endif
}
