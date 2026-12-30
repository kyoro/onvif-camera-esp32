// SPDX-License-Identifier: Apache-2.0
// The one HTTP server that the web page, the API, snapshots and ONVIF share.
#pragma once
#include "esp_err.h"
#include "esp_http_server.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t http_server_start(void);
httpd_handle_t http_server_handle(void);
esp_err_t http_server_register(const char *uri, httpd_method_t method, esp_err_t (*handler)(httpd_req_t *), void *ctx);

// True if the request carries valid digest credentials.
bool http_server_is_authorized(httpd_req_t *req);
// Adds the challenge headers for a 401 response. buf must live until the response is sent.
void http_server_add_challenge(httpd_req_t *req, char *buf, size_t size);
// Checks, and answers 401 itself. Always refuses while no password is set.
bool http_server_require_auth(httpd_req_t *req);
// Reads the body into a zero-terminated PSRAM buffer for free(). NULL after answering with an error.
char *http_server_read_body(httpd_req_t *req, size_t max);
// The address the client used to reach this device.
uint32_t http_server_client_ip(httpd_req_t *req);
// For a long upload, after the login: a request must normally be complete within 10 s.
void http_server_allow_time(httpd_req_t *req, int seconds);
void http_server_local_ip(httpd_req_t *req, char out[16]);

#ifdef __cplusplus
}
#endif
