// SPDX-License-Identifier: Apache-2.0
//
// One listener task accepts; each client has a task that waits on its socket and on its picture
// queue. The encoder only drops a reference into that queue, so a slow client delays nobody.
// If a queue fills up, everything until the next key frame is skipped, never single pieces, so
// the decoder on the other side always sees a decodable stream.
#include "rtsp_server.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/time.h>

#include "app_config.h"
#include "auth.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "mbedtls/base64.h"
#include "rtp_h264.h"
#include "rtsp_parser.h"
#include "video_pipeline.h"

static const char *TAG = "rtsp";

#define QUEUE_LEN 16 // about 550 ms at 30 fps: Wi-Fi often stalls for 300 to 500 ms
#define REQUEST_SIZE 2048
#define UDP_PACKET 1400
#define UDP_BURST 4 // packets per millisecond: 45 Mbit/s
// Interleaved packets are sent back to back, so they do not need to fit an Ethernet frame.
#define TCP_PACKET 1428
#define SESSION_TIMEOUT_S 60
#define IOV_PACKETS 8

typedef enum { ST_IDLE, ST_READY, ST_PLAYING, ST_PAUSED } state_t;

#define LOGIN_TIMEOUT_US 30000000
#define SEND_STEP_MS 300
#define SEND_TIMEOUT_US 5000000
#define HURRY_TIMEOUT_US 700000

typedef struct {
    bool used, authenticated;
    int64_t accepted_us;
    int fd;
    struct sockaddr_in peer;
    TaskHandle_t task;
    state_t state;
    video_stream_t stream;
    video_subscriber_handle_t sub;
    QueueHandle_t queue;
    bool tcp;
    uint8_t ch_rtp, ch_rtcp;
    int rtp_fd, rtcp_fd;
    struct sockaddr_in rtp_to, rtcp_to;
    uint32_t session;
    char nonce[33], agent[48];
    rtp_h264_t rtp;
    uint32_t rtp_base;
    int64_t started_us, last_seen_us, last_sr_us;
    atomic_bool need_key, hurry;
    uint32_t frames;
    char rx[REQUEST_SIZE];
    size_t rx_len;
    // TCP gathering: headers here, payload straight from the encoder's buffer
    uint8_t hdr[IOV_PACKETS][4 + RTP_H264_MAX_HEADER];
    struct iovec iov[IOV_PACKETS * 2];
    int packets;
} client_t;

static client_t *s_clients[RTSP_MAX_CLIENTS];
static SemaphoreHandle_t s_lock;
static rtsp_server_stats_t s_stats;
static uint64_t s_send_sum;
static uint32_t s_send_count;

// ---- sending ----

// Sockets time out after SEND_STEP_MS so that a client that stopped reading can be dropped early when
// everybody else is waiting for the picture it holds.
static bool send_all(client_t *c, struct iovec *iov, int n)
{
    int64_t progress = esp_timer_get_time();
    while (n) {
        ssize_t r = lwip_writev(c->fd, iov, n);
        if (r < 0) {
            if (errno == EINTR) continue;
            if (errno != EAGAIN && errno != EWOULDBLOCK) return false;
            const int64_t stalled = esp_timer_get_time() - progress;
            if (stalled > (atomic_load(&c->hurry) ? HURRY_TIMEOUT_US : SEND_TIMEOUT_US)) return false;
            continue;
        }
        if (r) progress = esp_timer_get_time();
        while (n && r >= (ssize_t)iov->iov_len) {
            r -= iov->iov_len;
            iov++;
            n--;
        }
        if (n) {
            iov->iov_base = (uint8_t *)iov->iov_base + r;
            iov->iov_len -= r;
        }
    }
    return true;
}

static bool flush_tcp(client_t *c)
{
    const int n = c->packets * 2;
    c->packets = 0;
    return !n || send_all(c, c->iov, n);
}

static bool emit_tcp(void *ctx, const uint8_t *h, size_t hlen, const uint8_t *p, size_t plen)
{
    client_t *c = ctx;
    uint8_t *b = c->hdr[c->packets];
    const size_t n = hlen + plen;
    b[0] = '$';
    b[1] = c->ch_rtp;
    b[2] = n >> 8;
    b[3] = n;
    memcpy(b + 4, h, hlen);
    c->iov[c->packets * 2] = (struct iovec){b, 4 + hlen};
    c->iov[c->packets * 2 + 1] = (struct iovec){(void *)p, plen};
    return ++c->packets < IOV_PACKETS || flush_tcp(c);
}

static bool send_udp(int fd, const struct sockaddr_in *to, struct iovec *iov, int n)
{
    const struct msghdr m = {.msg_name = (void *)to, .msg_namelen = sizeof(*to), .msg_iov = iov, .msg_iovlen = n};
    // A key frame is a burst of a hundred packets; when the link's queue is full, wait for it to move.
    for (int i = 0; i < 40; i++) {
        if (sendmsg(fd, &m, 0) >= 0) return true;
        if (errno != ENOMEM && errno != EAGAIN && errno != ENOBUFS) return errno == EHOSTUNREACH || errno == ECONNREFUSED;
        s_stats.udp_retries++;
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    return true; // lost, as UDP packets may be
}

static bool emit_udp(void *ctx, const uint8_t *h, size_t hlen, const uint8_t *p, size_t plen)
{
    client_t *c = ctx;
    struct iovec iov[2] = {{(void *)h, hlen}, {(void *)p, plen}};
    // Wi-Fi silently loses packets from the end of an unpaced key frame.
    if (++c->packets % UDP_BURST == 0) vTaskDelay(1);
    return send_udp(c->rtp_fd, &c->rtp_to, iov, 2);
}

static uint32_t rtp_time(const client_t *c, int64_t pts_us) { return c->rtp_base + (uint32_t)(pts_us * 9 / 100); }

static bool send_rtcp(client_t *c, bool bye)
{
    uint8_t b[4 + 128];
    size_t n;
    if (bye) {
        n = rtcp_write_bye(&c->rtp, b + 4, sizeof(b) - 4);
    } else {
        struct timeval tv;
        gettimeofday(&tv, NULL);
        const int64_t now = esp_timer_get_time();
        c->last_sr_us = now;
        n = rtcp_write_sr(&c->rtp, b + 4, sizeof(b) - 4, (uint32_t)tv.tv_sec + 2208988800u,
                          (uint32_t)(((uint64_t)tv.tv_usec << 32) / 1000000), rtp_time(c, now), app_config_hostname());
    }
    if (c->tcp) {
        b[0] = '$';
        b[1] = c->ch_rtcp;
        b[2] = n >> 8;
        b[3] = n;
        struct iovec iov = {b, n + 4};
        return send_all(c, &iov, 1);
    }
    struct iovec iov = {b + 4, n};
    return send_udp(c->rtcp_fd, &c->rtcp_to, &iov, 1);
}

static bool send_picture(client_t *c, const media_frame_t *au)
{
    const int64_t t = esp_timer_get_time();
    if (t - c->last_sr_us > 5000000 && !send_rtcp(c, false)) return false;
    const uint32_t time = rtp_time(c, au->pts_us);
    bool ok = true;
    for (int i = 0; ok && i < au->nal_count; i++)
        ok = rtp_h264_send_nal(&c->rtp, au->nals[i].data, au->nals[i].len, i == au->nal_count - 1, time,
                               c->tcp ? TCP_PACKET : UDP_PACKET, c->tcp ? emit_tcp : emit_udp, c);
    if (c->tcp) ok = ok && flush_tcp(c);
    else c->packets = 0;
    const uint32_t us = esp_timer_get_time() - t;
    s_send_sum += us;
    s_send_count++;
    if (us > s_stats.send_max_us) s_stats.send_max_us = us;
    s_stats.sent_frames++;
    s_stats.sent_bytes += au->len;
    c->frames++;
    return ok;
}

// ---- pictures from the encoder ----

static void drop_queue(client_t *c)
{
    media_frame_t *au;
    while (xQueueReceive(c->queue, &au, 0) == pdPASS) media_frame_unref(au);
}

static void on_picture(media_frame_t *au, void *ctx)
{
    client_t *c = ctx;
    atomic_store(&c->hurry, !au);
    if (!au) { // the encoder is about to be rebuilt and wants its buffers back
        atomic_store(&c->need_key, true);
        drop_queue(c);
        return;
    }
    if (atomic_load(&c->need_key)) {
        if (!au->keyframe) {
            s_stats.skipped_frames++;
            return;
        }
        atomic_store(&c->need_key, false);
    }
    media_frame_ref(au);
    if (xQueueSend(c->queue, &au, 0) != pdPASS) {
        media_frame_unref(au);
        atomic_store(&c->need_key, true);
        s_stats.skipped_frames += 1 + uxQueueMessagesWaiting(c->queue);
        s_stats.resyncs++;
        // Slow clients must not hold on to old pictures: the encoder would run out of buffers and
        // everyone would suffer. Together, all clients keep at most the newest QUEUE_LEN and the one
        // each is sending.
        drop_queue(c);
        // Key frames are large, so a congested link gets no more than one extra per second.
        static int64_t requested[VIDEO_STREAM_COUNT];
        if (esp_timer_get_time() - requested[c->stream] > 1000000) {
            requested[c->stream] = esp_timer_get_time();
            video_pipeline_request_keyframe(c->stream);
        }
        return;
    }
    xTaskNotifyGive(c->task);
}

static void stop_playing(client_t *c)
{
    if (c->sub) {
        video_pipeline_unsubscribe(c->sub);
        c->sub = NULL;
    }
    drop_queue(c);
}

static void close_udp(client_t *c)
{
    if (c->rtp_fd >= 0) close(c->rtp_fd);
    if (c->rtcp_fd >= 0) close(c->rtcp_fd);
    c->rtp_fd = c->rtcp_fd = -1;
}

// ---- requests ----

static bool reply(client_t *c, const rtsp_request_t *q, const char *status, const char *headers, const char *body)
{
    char b[1400];
    int n = snprintf(b, sizeof(b), "RTSP/1.0 %s\r\nCSeq: %s\r\nServer: onvif-camera-esp32\r\n%s", status, q->cseq, headers ? headers : "");
    if (n < (int)sizeof(b))
        n += body ? snprintf(b + n, sizeof(b) - n, "Content-Length: %u\r\n\r\n%s", (unsigned)strlen(body), body)
                  : snprintf(b + n, sizeof(b) - n, "\r\n");
    if (n >= (int)sizeof(b)) return false;
    struct iovec iov = {b, n};
    return send_all(c, &iov, 1);
}

static bool authorized(client_t *c, const rtsp_request_t *q)
{
    const app_config_t cfg = app_config_get();
    return auth_digest_verify(q->authorization, q->method, cfg.username, cfg.password, NULL, c->nonce, NULL, 0) == AUTH_OK;
}

static bool find_stream(const char *url, video_stream_t *out)
{
    const char *p = strstr(url, "://");
    p = p ? strchr(p + 3, '/') : url;
    if (!p) return false;
    if (!strncmp(p, "/stream/main", 12) && (!p[12] || p[12] == '/' || p[12] == '?')) *out = VIDEO_STREAM_MAIN;
    else if (!strncmp(p, "/stream/sub", 11) && (!p[11] || p[11] == '/' || p[11] == '?')) {
        video_pipeline_stats_t s;
        video_pipeline_get_stats(&s, false);
        if (!s.sub_width) return false;
        *out = VIDEO_STREAM_SUB;
    } else return false;
    return true;
}

typedef struct {
    SemaphoreHandle_t done;
    uint8_t sps[64], pps[64];
    size_t sps_len, pps_len;
} param_sets_t;

static void on_param_sets(media_frame_t *au, void *ctx)
{
    param_sets_t *p = ctx;
    if (!au || p->pps_len || !au->keyframe) return;
    for (int i = 0; i < au->nal_count; i++) {
        const media_nal_t *n = &au->nals[i];
        const int type = n->data[0] & 0x1F;
        if (n->len > sizeof(p->sps)) continue;
        if (type == 7) memcpy(p->sps, n->data, p->sps_len = n->len);
        if (type == 8) memcpy(p->pps, n->data, p->pps_len = n->len);
    }
    xSemaphoreGive(p->done);
}

static bool describe(client_t *c, const rtsp_request_t *q, video_stream_t stream)
{
    param_sets_t ps = {.done = xSemaphoreCreateBinary()};
    video_subscriber_handle_t sub;
    if (!ps.done || video_pipeline_subscribe(stream, on_param_sets, &ps, &sub) != ESP_OK) {
        if (ps.done) vSemaphoreDelete(ps.done);
        return reply(c, q, "503 Service Unavailable", NULL, NULL);
    }
    const bool got = xSemaphoreTake(ps.done, pdMS_TO_TICKS(3000)) == pdTRUE;
    video_pipeline_unsubscribe(sub);
    vSemaphoreDelete(ps.done);
    if (!got || !ps.sps_len || !ps.pps_len) return reply(c, q, "503 Service Unavailable", "Retry-After: 2\r\n", NULL); // no camera

    char b64s[96], b64p[96], ip[16], sdp[700], headers[320];
    size_t n;
    mbedtls_base64_encode((uint8_t *)b64s, sizeof(b64s), &n, ps.sps, ps.sps_len);
    mbedtls_base64_encode((uint8_t *)b64p, sizeof(b64p), &n, ps.pps, ps.pps_len);
    struct sockaddr_in me;
    socklen_t len = sizeof(me);
    getsockname(c->fd, (struct sockaddr *)&me, &len);
    inet_ntoa_r(me.sin_addr, ip, sizeof(ip));
    const app_config_t cfg = app_config_get();
    video_pipeline_stats_t st;
    video_pipeline_get_stats(&st, false);
    snprintf(sdp, sizeof(sdp),
             "v=0\r\no=- %lu 1 IN IP4 %s\r\ns=%s\r\nc=IN IP4 0.0.0.0\r\nt=0 0\r\na=control:*\r\na=range:npt=now-\r\n"
             "m=video 0 RTP/AVP 96\r\nb=AS:%ld\r\na=rtpmap:96 H264/90000\r\n"
             "a=fmtp:96 packetization-mode=1;profile-level-id=%02X%02X%02X;sprop-parameter-sets=%s,%s\r\n"
             "a=framerate:%ld\r\na=framesize:96 %u-%u\r\na=control:track1\r\n",
             (unsigned long)c->session, ip, cfg.camera_name, stream ? cfg.sub_bitrate_kbps : cfg.bitrate_kbps, ps.sps[1], ps.sps[2],
             ps.sps[3], b64s, b64p, cfg.fps, stream ? st.sub_width : st.width, stream ? st.sub_height : st.height);
    char base[200];
    strlcpy(base, q->url, sizeof(base));
    n = strlen(base);
    snprintf(headers, sizeof(headers), "Content-Type: application/sdp\r\nContent-Base: %s%s\r\nCache-Control: no-cache\r\n", base,
             n && base[n - 1] == '/' ? "" : "/");
    return reply(c, q, "200 OK", headers, sdp);
}

static bool setup(client_t *c, const rtsp_request_t *q, video_stream_t stream)
{
    if (c->state == ST_PLAYING) return reply(c, q, "455 Method Not Valid in This State", NULL, NULL);
    rtsp_transport_t t;
    if (!rtsp_parse_transport(q->transport, &t)) return reply(c, q, "461 Unsupported Transport", NULL, NULL);
    char headers[320], ip[16];
    close_udp(c);
    c->stream = stream;
    c->tcp = t.tcp;
    if (t.tcp) {
        c->ch_rtp = t.first;
        c->ch_rtcp = t.second;
        snprintf(headers, sizeof(headers), "Transport: RTP/AVP/TCP;unicast;interleaved=%d-%d;ssrc=%08lX\r\nSession: %08lX;timeout=%d\r\n",
                 t.first, t.second, (unsigned long)c->rtp.ssrc, (unsigned long)c->session, SESSION_TIMEOUT_S);
    } else {
        uint16_t port = 0;
        struct sockaddr_in me;
        socklen_t len = sizeof(me);
        getsockname(c->fd, (struct sockaddr *)&me, &len);
        for (int i = 0; i < 20 && c->rtcp_fd < 0; i++) { // an even port and the next one
            port = 20000 + (esp_random() % 10000) * 2;
            close_udp(c);
            c->rtp_fd = socket(AF_INET, SOCK_DGRAM, 0);
            c->rtcp_fd = socket(AF_INET, SOCK_DGRAM, 0);
            // Without the address, packets could leave through Wi-Fi while the client is connected to Ethernet.
            struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port), .sin_addr = me.sin_addr}, b = a;
            b.sin_port = htons(port + 1);
            if (c->rtp_fd < 0 || c->rtcp_fd < 0 || bind(c->rtp_fd, (struct sockaddr *)&a, sizeof(a)) ||
                bind(c->rtcp_fd, (struct sockaddr *)&b, sizeof(b)))
                close_udp(c);
        }
        if (c->rtcp_fd < 0) return reply(c, q, "503 Service Unavailable", NULL, NULL);
        // Only ever send to the address that authenticated, whatever "destination" says.
        c->rtp_to = c->rtcp_to = c->peer;
        c->rtp_to.sin_port = htons(t.first);
        c->rtcp_to.sin_port = htons(t.second);
        inet_ntoa_r(me.sin_addr, ip, sizeof(ip));
        snprintf(headers, sizeof(headers),
                 "Transport: RTP/AVP;unicast;client_port=%d-%d;server_port=%u-%u;source=%s;ssrc=%08lX\r\nSession: %08lX;timeout=%d\r\n",
                 t.first, t.second, port, port + 1, ip, (unsigned long)c->rtp.ssrc, (unsigned long)c->session, SESSION_TIMEOUT_S);
    }
    c->state = ST_READY;
    return reply(c, q, "200 OK", headers, NULL);
}

static bool play(client_t *c, const rtsp_request_t *q)
{
    if (c->state == ST_IDLE) return reply(c, q, "455 Method Not Valid in This State", NULL, NULL);
    char h[320];
    const uint32_t time = rtp_time(c, esp_timer_get_time());
    const size_t ulen = strlen(q->url);
    snprintf(h, sizeof(h), "Session: %08lX;timeout=%d\r\nRange: npt=now-\r\nRTP-Info: url=%.180s%strack1;seq=%u;rtptime=%lu\r\n",
             (unsigned long)c->session, SESSION_TIMEOUT_S, q->url, ulen && q->url[ulen - 1] == '/' ? "" : "/", c->rtp.seq,
             (unsigned long)time);
    if (!reply(c, q, "200 OK", h, NULL)) return false; // before the first packet, as TCP clients expect
    if (c->state != ST_PLAYING) {
        atomic_store(&c->need_key, true);
        c->last_sr_us = 0;
        if (video_pipeline_subscribe(c->stream, on_picture, c, &c->sub) != ESP_OK) return false;
        c->state = ST_PLAYING;
        c->started_us = esp_timer_get_time();
        s_stats.sessions++;
        char ip[16];
        inet_ntoa_r(c->peer.sin_addr, ip, sizeof(ip));
        ESP_LOGI(TAG, "%s plays %s over %s (%s)", ip, c->stream ? "sub" : "main", c->tcp ? "TCP" : "UDP", c->agent);
    }
    return true;
}

// Returns false to close the connection.
static bool handle(client_t *c, const rtsp_request_t *q)
{
    ESP_LOGD(TAG, "%s %s", q->method, q->url);
    if (q->user_agent[0]) strlcpy(c->agent, q->user_agent, sizeof(c->agent));
    char h[200];
    if (!strcmp(q->method, "OPTIONS"))
        return reply(c, q, "200 OK", "Public: OPTIONS, DESCRIBE, SETUP, PLAY, PAUSE, TEARDOWN, GET_PARAMETER, SET_PARAMETER\r\n", NULL);
    if (!authorized(c, q)) {
        if (q->authorization[0]) s_stats.auth_failures++;
        snprintf(h, sizeof(h), "WWW-Authenticate: Digest realm=\"" AUTH_REALM "\", nonce=\"%s\", algorithm=MD5\r\n", c->nonce);
        if (q->authorization[0]) vTaskDelay(pdMS_TO_TICKS(300)); // slows guessing down
        return reply(c, q, "401 Unauthorized", h, NULL);
    }
    c->authenticated = true;
    if (q->require[0]) {
        snprintf(h, sizeof(h), "Unsupported: %.100s\r\n", q->require);
        return reply(c, q, "551 Option not supported", h, NULL);
    }
    if (q->session[0] && strtoul(q->session, NULL, 16) != c->session) return reply(c, q, "454 Session Not Found", NULL, NULL);
    snprintf(h, sizeof(h), "Session: %08lX;timeout=%d\r\n", (unsigned long)c->session, SESSION_TIMEOUT_S);
    if (!strcmp(q->method, "GET_PARAMETER") || !strcmp(q->method, "SET_PARAMETER"))
        return reply(c, q, "200 OK", q->session[0] ? h : NULL, NULL); // keepalive

    if (!strcmp(q->method, "DESCRIBE") || !strcmp(q->method, "SETUP")) {
        video_stream_t stream;
        if (!find_stream(q->url, &stream)) return reply(c, q, "404 Not Found", NULL, NULL);
        return q->method[0] == 'D' ? describe(c, q, stream) : setup(c, q, stream);
    }
    if (!strcmp(q->method, "PLAY")) return play(c, q);
    if (!strcmp(q->method, "PAUSE")) {
        if (c->state != ST_PLAYING) return reply(c, q, "455 Method Not Valid in This State", NULL, NULL);
        stop_playing(c);
        c->state = ST_PAUSED;
        return reply(c, q, "200 OK", h, NULL);
    }
    if (!strcmp(q->method, "TEARDOWN")) {
        if (c->state == ST_PLAYING) send_rtcp(c, true);
        stop_playing(c);
        close_udp(c);
        c->state = ST_IDLE;
        reply(c, q, "200 OK", h, NULL);
        return false;
    }
    return reply(c, q, "501 Not Implemented", NULL, NULL);
}

// Handles everything complete in the buffer. False closes the connection.
static bool process_input(client_t *c)
{
    for (;;) {
        if (!c->rx_len) return true;
        size_t used;
        if (c->rx[0] == '$') { // the client's RTCP on the interleaved channel
            if (c->rx_len < 4) return true;
            used = 4 + ((uint8_t)c->rx[2] << 8 | (uint8_t)c->rx[3]);
            if (used > sizeof(c->rx)) return false;
            if (c->rx_len < used) return true;
        } else {
            rtsp_request_t *req = malloc(sizeof(*req));
            if (!req) return false;
            const int r = rtsp_parse_request(c->rx, c->rx_len, req);
            const bool ok = r > 0 ? handle(c, req) : r == 0 && c->rx_len < sizeof(c->rx) - 1;
            free(req);
            if (!ok) return false;
            if (r <= 0) return true;
            used = r;
        }
        c->rx_len -= used;
        memmove(c->rx, c->rx + used, c->rx_len);
    }
}

static void client_task(void *arg)
{
    client_t *c = arg;
    bool alive = true;
    while (alive) {
        // While playing, pictures wake the task and the socket is polled in between.
        if (c->state == ST_PLAYING) {
            const bool idle = !ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
            if (idle && c->stream == VIDEO_STREAM_SUB) { // switched off in the settings?
                video_pipeline_stats_t s;
                video_pipeline_get_stats(&s, false);
                if (s.running && !s.sub_width) break;
            }
            media_frame_t *au;
            while (alive && xQueueReceive(c->queue, &au, 0) == pdPASS) {
                alive = send_picture(c, au);
                media_frame_unref(au);
            }
            // Receiver reports prove that a UDP client is still there.
            uint8_t junk[64];
            if (!c->tcp && c->rtcp_fd >= 0 && recv(c->rtcp_fd, junk, sizeof(junk), MSG_DONTWAIT) > 0)
                c->last_seen_us = esp_timer_get_time();
        }
        if (!alive) break;
        const ssize_t n = recv(c->fd, c->rx + c->rx_len, sizeof(c->rx) - 1 - c->rx_len, c->state == ST_PLAYING ? MSG_DONTWAIT : 0);
        if (n > 0) {
            c->rx_len += n;
            c->last_seen_us = esp_timer_get_time();
            alive = process_input(c);
        } else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
            break;
        }
        if (!c->authenticated && esp_timer_get_time() - c->accepted_us > LOGIN_TIMEOUT_US) break;
        // For TCP the connection itself shows whether the client lives.
        if ((!c->tcp || c->state != ST_PLAYING) && esp_timer_get_time() - c->last_seen_us > (SESSION_TIMEOUT_S + 30) * 1000000LL) break;
    }
    const bool played = c->frames;
    if (played) {
        char ip[16];
        inet_ntoa_r(c->peer.sin_addr, ip, sizeof(ip));
        ESP_LOGI(TAG, "%s left after %lu pictures", ip, (unsigned long)c->frames);
    }
    stop_playing(c);
    close_udp(c);
    xSemaphoreTake(s_lock, portMAX_DELAY); // make_room() uses the socket
    for (int i = 0; i < RTSP_MAX_CLIENTS; i++)
        if (s_clients[i] == c) s_clients[i] = NULL;
    xSemaphoreGive(s_lock);
    close(c->fd);
    vQueueDelete(c->queue);
    free(c);
    vTaskDelete(NULL);
}

// Connections that have not logged in must not keep others out: the oldest one has to go.
static void make_room(void)
{
    for (int tries = 0; tries < 20; tries++) {
        client_t *oldest = NULL;
        bool room = false;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        for (int i = 0; i < RTSP_MAX_CLIENTS; i++) {
            client_t *o = s_clients[i];
            if (!o) room = true;
            else if (!o->authenticated && (!oldest || o->accepted_us < oldest->accepted_us)) oldest = o;
        }
        if (!room && oldest) shutdown(oldest->fd, SHUT_RDWR);
        xSemaphoreGive(s_lock);
        if (room || !oldest) return;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

static void accept_client(int fd, const struct sockaddr_in *peer)
{
    const int one = 1, idle = 20, interval = 5, count = 3;
    const struct timeval tx = {.tv_usec = SEND_STEP_MS * 1000}, rx = {.tv_sec = 5};
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &interval, sizeof(interval));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &count, sizeof(count));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tx, sizeof(tx));
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rx, sizeof(rx));

    client_t *c = calloc(1, sizeof(*c));
    if (!c) {
        close(fd);
        return;
    }
    c->used = true;
    c->fd = fd;
    c->peer = *peer;
    c->rtp_fd = c->rtcp_fd = -1;
    c->last_seen_us = c->accepted_us = esp_timer_get_time();
    c->session = esp_random() | 1;
    c->rtp = (rtp_h264_t){.ssrc = esp_random(), .seq = esp_random(), .payload_type = 96};
    c->rtp_base = esp_random();
    snprintf(c->nonce, sizeof(c->nonce), "%08lx%08lx%08lx%08lx", (unsigned long)esp_random(), (unsigned long)esp_random(),
             (unsigned long)esp_random(), (unsigned long)esp_random());
    c->queue = xQueueCreate(QUEUE_LEN, sizeof(media_frame_t *));
    make_room();
    int slot = -1;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < RTSP_MAX_CLIENTS && slot < 0; i++)
        if (!s_clients[i]) s_clients[slot = i] = c;
    xSemaphoreGive(s_lock);
    if (slot < 0 || !c->queue || xTaskCreatePinnedToCore(client_task, "rtsp_client", 6144, c, 12, &c->task, 0) != pdPASS) {
        static const char busy[] = "RTSP/1.0 453 Not Enough Bandwidth\r\n\r\n";
        send(fd, busy, sizeof(busy) - 1, MSG_DONTWAIT);
        ESP_LOGW(TAG, "refused a client: %s", slot < 0 ? "all places taken" : "no memory");
        if (slot >= 0) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_clients[slot] = NULL;
            xSemaphoreGive(s_lock);
        }
        close(fd);
        if (c->queue) vQueueDelete(c->queue);
        free(c);
    }
}

static void listener_task(void *arg)
{
    for (;;) {
        const int fd = socket(AF_INET, SOCK_STREAM, 0);
        const int one = 1;
        const struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(RTSP_PORT)};
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        if (fd >= 0 && !bind(fd, (const struct sockaddr *)&a, sizeof(a)) && !listen(fd, 3)) {
            for (;;) {
                struct sockaddr_in peer;
                socklen_t len = sizeof(peer);
                const int cfd = accept(fd, (struct sockaddr *)&peer, &len);
                if (cfd >= 0) accept_client(cfd, &peer);
                else if (errno != EAGAIN && errno != ECONNABORTED && errno != ENFILE) break;
                else vTaskDelay(pdMS_TO_TICKS(100));
            }
        }
        ESP_LOGE(TAG, "listener failed (%d), restarting it", errno);
        if (fd >= 0) close(fd);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

esp_err_t rtsp_server_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_lock, ESP_ERR_NO_MEM, TAG, "no memory");
    return xTaskCreatePinnedToCore(listener_task, "rtsp", 4096, NULL, 8, NULL, 0) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

void rtsp_server_get_stats(rtsp_server_stats_t *o, bool reset)
{
    *o = s_stats;
    o->send_avg_us = s_send_count ? s_send_sum / s_send_count : 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < RTSP_MAX_CLIENTS; i++)
        if (s_clients[i]) {
            o->clients++;
            o->playing += s_clients[i]->state == ST_PLAYING;
        }
    xSemaphoreGive(s_lock);
    if (reset) {
        s_send_sum = s_send_count = 0;
        s_stats.send_max_us = 0;
    }
}

int rtsp_server_get_clients(rtsp_client_info_t *out, int max)
{
    static const char *const STATE[] = {"idle", "ready", "playing", "paused"};
    int n = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < RTSP_MAX_CLIENTS && n < max; i++) {
        const client_t *c = s_clients[i];
        if (!c) continue;
        rtsp_client_info_t *o = &out[n++];
        *o = (rtsp_client_info_t){.frames = c->frames};
        inet_ntoa_r(c->peer.sin_addr, o->ip, sizeof(o->ip));
        strcpy(o->transport, c->state == ST_IDLE ? "" : c->tcp ? "tcp" : "udp");
        strcpy(o->stream, c->stream ? "sub" : "main");
        strcpy(o->state, STATE[c->state]);
        strlcpy(o->agent, c->agent, sizeof(o->agent));
        o->seconds = c->started_us ? (esp_timer_get_time() - c->started_us) / 1000000 : 0;
    }
    xSemaphoreGive(s_lock);
    return n;
}
