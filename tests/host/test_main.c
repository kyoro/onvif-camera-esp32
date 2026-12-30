// SPDX-License-Identifier: Apache-2.0
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "auth.h"
#include "h264_sps.h"
#include "mbedtls/md5.h"
#include "motion_algorithm.h"
#include "onvif_events.h"
#include "rtp_h264.h"
#include "rtsp_parser.h"
#include "ws_scopes.h"
#include "xml_lite.h"

static int s_checks, s_failed;
#define CHECK(x) do { s_checks++; if (!(x)) { s_failed++; printf("%s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

// ---- authentication ----

static void test_auth(void)
{
    mbedtls_md5_context c;
    uint8_t d[16];
    mbedtls_md5_starts(&c);
    mbedtls_md5_update(&c, "abc", 3);
    mbedtls_md5_finish(&c, d);
    CHECK(!memcmp(d, "\x90\x01\x50\x98\x3c\xd2\x4f\xb0\xd6\x96\x3f\x7d\x28\xe1\x7f\x72", 16)); // the stand-in itself

    const char *user = "admin", *pw = "se\"cret", *m = "POST"; // responses computed with Python's hashlib
#define HEAD "Digest username=\"admin\", realm=\"onvif-camera\", nonce=\"abc\", uri=\"/onvif/device_service\", "
    const char *qop = HEAD "qop=auth, nc=00000001, cnonce=\"xyz\", response=\"04bb11dfa5aabee995ad6efb89a7fc32\"";
    const char *old = HEAD "response=\"A22C20F67645641F6FF32CDAAB146B31\", algorithm=MD5";
    char nonce[AUTH_NONCE_SIZE];
    CHECK(auth_digest_verify(qop, m, user, pw, NULL, "abc", NULL, 0) == AUTH_OK);
    CHECK(auth_digest_verify(old, m, user, pw, NULL, "abc", NULL, 0) == AUTH_OK);
    CHECK(auth_digest_verify(qop, m, user, pw, NULL, "other", NULL, 0) == AUTH_STALE);
    CHECK(auth_digest_verify(qop, m, user, pw, NULL, NULL, nonce, sizeof(nonce)) == AUTH_OK && !strcmp(nonce, "abc"));
    CHECK(auth_digest_verify(qop, m, user, pw, "/onvif/device_service", "abc", NULL, 0) == AUTH_OK);
    CHECK(auth_digest_verify(qop, m, user, pw, "/onvif/device_service?x=1", "abc", NULL, 0) == AUTH_OK);
    CHECK(auth_digest_verify(qop, m, user, pw, "/api/v1/ota", "abc", NULL, 0) == AUTH_DENIED); // header of another request
    CHECK(auth_digest_verify(qop, m, user, pw, "/onvif/device_servic", "abc", NULL, 0) == AUTH_DENIED);
    CHECK(auth_digest_verify(qop, "GET", user, pw, NULL, "abc", NULL, 0) == AUTH_DENIED);
    CHECK(auth_digest_verify(qop, m, user, "wrong", NULL, "abc", NULL, 0) == AUTH_DENIED);
    CHECK(auth_digest_verify(qop, m, "root", pw, NULL, "abc", NULL, 0) == AUTH_DENIED);
    CHECK(auth_digest_verify(qop, m, user, "", NULL, "abc", NULL, 0) == AUTH_DENIED); // no password set: nobody gets in
    CHECK(auth_digest_verify("Basic YWRtaW46", m, user, pw, NULL, "abc", NULL, 0) == AUTH_DENIED);
    CHECK(auth_digest_verify("Digest username=\"admin", m, user, pw, NULL, "abc", NULL, 0) == AUTH_DENIED);
    CHECK(auth_digest_verify(NULL, m, user, pw, NULL, "abc", NULL, 0) == AUTH_DENIED);

    const uint8_t key[16] = {1, 2, 3}, other[16] = {4};
    auth_nonce_make(key, 7, 1000, nonce);
    CHECK(auth_nonce_check(key, 7, 1000, 3600, nonce) == AUTH_OK);
    CHECK(auth_nonce_check(key, 8, 1000, 3600, nonce) == AUTH_STALE); // overheard by another address
    CHECK(auth_nonce_check(key, 7, 4600, 3600, nonce) == AUTH_OK);
    CHECK(auth_nonce_check(key, 7, 4601, 3600, nonce) == AUTH_STALE);
    CHECK(auth_nonce_check(key, 7, 999, 3600, nonce) == AUTH_STALE); // from the future
    CHECK(auth_nonce_check(other, 7, 1000, 3600, nonce) == AUTH_STALE);
    nonce[3] ^= 1;
    CHECK(auth_nonce_check(key, 7, 1000, 3600, nonce) == AUTH_STALE);
    CHECK(auth_nonce_check(key, 7, 1000, 3600, "short") == AUTH_STALE);

    // The example of the ONVIF Core Specification / Application Programmer's Guide
    uint8_t hash[20];
    const char *digest = "tuOSpGlFlIXsozq4HFNeeGeFLEI=", *n = "LKqI6G/AikKCQrN0zqZFlg==", *created = "2010-09-16T07:50:45Z";
    CHECK(auth_wsse_verify(digest, n, created, "userpassword", hash));
    uint8_t again[20]; // another spelling of the same token is recognised by its hash
    CHECK(auth_wsse_verify("tuOSpGlFlIXsozq4HFNeeGeFLEI", "LKqI6G/AikKCQrN0zqZFlg==A", created, "userpassword", again) && !memcmp(hash, again, 20));
    CHECK(!auth_wsse_verify(digest, n, created, "userpassworD", hash));
    CHECK(!auth_wsse_verify(digest, n, "2010-09-16T07:50:46Z", "userpassword", hash));
    CHECK(!auth_wsse_verify(digest, n, created, "", hash));
    CHECK(!auth_wsse_verify("tuOS", n, created, "userpassword", hash));
    CHECK(!auth_wsse_verify(digest, "not base64!", created, "userpassword", hash));

    CHECK(auth_equal("abc", "abc") && !auth_equal("abc", "abd") && !auth_equal("abc", "") && !auth_equal("", "a") && !auth_equal("aa", "a"));
    CHECK(auth_parse_utc("1970-01-01T00:00:00Z") == 0);
    CHECK(auth_parse_utc("2026-12-30T10:00:00Z") == 1798624800);
    CHECK(auth_parse_utc("2024-02-29T23:59:59.123Z") == 1709251199);
    CHECK(auth_parse_utc("2026-13-30T10:00:00Z") == 0 && auth_parse_utc("yesterday") == 0 && auth_parse_utc("") == 0);
}

// ---- XML ----

static void test_xml(void)
{
    const char *doc = "<?xml version=\"1.0\"?><!-- c --><s:Envelope xmlns:s='http://soap' xmlns:t=\"http://t\"><s:Header/>"
                      "<s:Body><t:Get a=\"1\" t:b='x &amp; y'><Name> a &lt;b&gt; &#65;&#x42; </Name><Name>two</Name><E></E></t:Get></s:Body></s:Envelope>";
    xml_node_t root, n, k;
    char b[64];
    CHECK(xml_parse(doc, strlen(doc), &root) && xml_is(&root, "Envelope"));
    CHECK(xml_path(&root, "Body/Get", &n));
    CHECK(xml_child_text(&n, "Name", b, sizeof(b)) && !strcmp(b, "a <b> AB"));
    CHECK(xml_child(&n, "Name", &k) && xml_next(&n, &k) && xml_text(&k, b, sizeof(b)) && !strcmp(b, "two"));
    CHECK(xml_next(&n, &k) && xml_is(&k, "E") && !xml_next(&n, &k));
    CHECK(xml_attr(&n, "b", b, sizeof(b)) && !strcmp(b, "x & y"));
    CHECK(!xml_attr(&n, "missing", b, sizeof(b)));
    CHECK(!xml_child_text(&n, "Name", b, 3)); // does not fit
    const xml_node_t *up[] = {&root};
    CHECK(xml_namespace(&n, up, 1, b, sizeof(b)) && !strcmp(b, "http://t"));

    static const char *const BAD[] = {
        "", "x", "<a>", "<a></b>", "<a><b></a></b>", "<a/><b/>", "</a>", "<a", "<a b=\"></a>", "<!DOCTYPE a><a/>",
        "<!DOCTYPE a [<!ENTITY x \"y\">]><a>&x;</a>", "<a><!-- </a>", "<a><![CDATA[ </a>"};
    for (size_t i = 0; i < sizeof(BAD) / sizeof(BAD[0]); i++) CHECK(!xml_parse(BAD[i], strlen(BAD[i]), &root));
    char deep[1000] = "";
    for (int i = 0; i < 100; i++) strcat(deep, "<a>");
    for (int i = 0; i < 100; i++) strcat(deep, "</a>");
    CHECK(!xml_parse(deep, strlen(deep), &root));

    xml_out_t o;
    xml_out_init(&o, 4);
    xml_raw(&o, "<a>");
    xml_escaped(&o, "<&\">'");
    xml_printf(&o, "%d%s", 42, "</a>");
    CHECK(o.ok && xml_parse(o.data, o.len, &root) && xml_text(&root, b, sizeof(b)) && !strcmp(b, "<&\">'42"));
    xml_out_free(&o);

    CHECK(xml_parse_duration_ms("PT60S") == 60000 && xml_parse_duration_ms("PT1M30.5S") == 90500);
    CHECK(xml_parse_duration_ms("PT1H") == 3600000 && xml_parse_duration_ms("P1D") == 86400000);
    CHECK(xml_parse_duration_ms("60") == -1 && xml_parse_duration_ms("PT") == -1 && xml_parse_duration_ms("") == -1);
}

// ---- RTSP ----

static void test_rtsp(void)
{
    rtsp_request_t r;
    const char *q = "SETUP rtsp://10.0.0.1:554/stream/main/track1 RTSP/1.0\r\nCSeq: 3\r\ntransport:RTP/AVP/TCP;unicast;interleaved=0-1\r\n"
                    "Session: 1234;timeout=60\r\nContent-Length: 2\r\n\r\nhiOPTIONS";
    const int len = strlen(q) - 7;
    CHECK(rtsp_parse_request(q, strlen(q), &r) == len);
    CHECK(!strcmp(r.method, "SETUP") && !strcmp(r.url, "rtsp://10.0.0.1:554/stream/main/track1") && !strcmp(r.cseq, "3"));
    CHECK(!strcmp(r.session, "1234") && !strcmp(r.transport, "RTP/AVP/TCP;unicast;interleaved=0-1"));
    for (int i = 0; i < len; i++) CHECK(rtsp_parse_request(q, i, &r) == 0); // incomplete, never wrong
    CHECK(rtsp_parse_request("GET / HTTP/1.1\r\n\r\n", 18, &r) == -1);
    const char *big = "OPTIONS * RTSP/1.0\r\nCSeq: 1\r\nContent-Length: 999999\r\n\r\n";
    CHECK(rtsp_parse_request(big, strlen(big), &r) == -1);

    rtsp_transport_t t;
    CHECK(rtsp_parse_transport("RTP/AVP;unicast;client_port=5000-5001", &t) && !t.tcp && t.first == 5000 && t.second == 5001);
    CHECK(rtsp_parse_transport("RTP/AVP/TCP;unicast;interleaved=2-3", &t) && t.tcp && t.first == 2 && t.second == 3);
    CHECK(rtsp_parse_transport("RTP/AVP;multicast;port=1-2,RTP/AVP/UDP;unicast;client_port=7000", &t) && !t.tcp && t.second == 7001);
    CHECK(!rtsp_parse_transport("RTP/AVP;multicast", &t) && !rtsp_parse_transport("", &t));
    CHECK(!rtsp_parse_transport("RTP/AVP/TCP;interleaved=300-301", &t) && !rtsp_parse_transport("RTP/AVP;client_port=0-1", &t));
    CHECK(!rtsp_parse_transport("RTP/SAVP;unicast;client_port=5000-5001", &t));
}

// ---- RTP ----

typedef struct {
    uint8_t out[8000];
    size_t len, largest;
    int packets, markers;
    uint16_t seq;
    bool ok;
} sink_t;

static bool collect(void *ctx, const uint8_t *h, size_t hlen, const uint8_t *p, size_t plen)
{
    sink_t *s = ctx;
    const uint16_t seq = h[2] << 8 | h[3];
    s->ok &= h[0] == 0x80 && (h[1] & 127) == 96 && (!s->packets || seq == (uint16_t)(s->seq + 1)) && h[4] == 0x12 && h[7] == 0x78;
    s->seq = seq;
    s->markers += h[1] >> 7;
    s->packets++;
    if (hlen + plen > s->largest) s->largest = hlen + plen;
    if (hlen == RTP_HEADER_SIZE) { // single NAL
        memcpy(s->out, p, plen);
        s->len = plen;
        return true;
    }
    s->ok &= (h[12] & 31) == 28;
    if (h[13] & 0x80) s->out[0] = (h[12] & 0xE0) | (h[13] & 31), s->len = 1;
    memcpy(s->out + s->len, p, plen);
    s->len += plen;
    s->ok &= !(h[13] & 0x40) || !(h[1] & 0x80) == !(s->markers);
    return true;
}

static void test_rtp(void)
{
    static uint8_t nal[5000];
    for (size_t i = 0; i < sizeof(nal); i++) nal[i] = i * 7;
    nal[0] = 0x65;
    static const size_t LEN[] = {1, 2, 1387, 1388, 1389, 1390, 2773, 5000};
    for (size_t i = 0; i < sizeof(LEN) / sizeof(LEN[0]); i++) { // also across the sequence number's wrap
        rtp_h264_t r = {.ssrc = 7, .seq = 65534, .payload_type = 96};
        sink_t s = {.ok = true};
        CHECK(rtp_h264_send_nal(&r, nal, LEN[i], true, 0x12345678, 1400, collect, &s));
        CHECK(s.ok && s.markers == 1 && s.largest <= 1400 && s.len == LEN[i] && !memcmp(s.out, nal, LEN[i]));
        CHECK(r.packets == (uint32_t)s.packets);
        sink_t t = {.ok = true};
        CHECK(rtp_h264_send_nal(&r, nal, LEN[i], false, 0x12345678, 1400, collect, &t) && t.markers == 0);
    }
    rtp_h264_t r = {.ssrc = 0x01020304, .packets = 5, .octets = 600};
    uint8_t b[64];
    const size_t n = rtcp_write_sr(&r, b, sizeof(b), 1, 2, 3, "cam");
    CHECK(n == 44 && b[1] == 200 && b[3] == 6 && b[4] == 1 && b[23] == 5 && b[29] == 202 && (b[31] + 1) * 4 == (int)n - 28);
    CHECK(rtcp_write_sr(&r, b, 20, 1, 2, 3, "cam") == 0);
}

// ---- SPS, read back with an independent parser ----

typedef struct { const uint8_t *p; int bit; } reader_t;
static int bit(reader_t *r) { const int v = r->p[r->bit / 8] >> (7 - r->bit % 8) & 1; r->bit++; return v; }
static int ue(reader_t *r)
{
    int z = 0, v = 1;
    while (!bit(r) && z < 31) z++;
    for (int i = 0; i < z; i++) v = v << 1 | bit(r);
    return v - 1;
}

static void test_sps(void)
{
    static const uint16_t SIZE[][2] = {{1920, 1080}, {1280, 720}, {640, 480}, {640, 360}, {1440, 1080}, {720, 404}, {320, 240}};
    for (size_t i = 0; i < sizeof(SIZE) / sizeof(SIZE[0]); i++) {
        uint8_t raw[64], b[64] = {0};
        const h264_sps_params_t p = {SIZE[i][0], SIZE[i][1], 30};
        const size_t n = h264_sps_write(raw, sizeof(raw), &p);
        CHECK(n > 8 && raw[0] == 0x67 && raw[n - 1]);
        size_t m = 0;
        for (size_t k = 0; k < n; k++) {
            CHECK(!(k >= 2 && !raw[k - 1] && !raw[k - 2] && raw[k] < 3)); // no start code inside
            if (k >= 2 && raw[k] == 3 && !raw[k - 1] && !raw[k - 2]) continue;
            b[m++] = raw[k];
        }
        reader_t r = {b, 32};
        ue(&r), ue(&r);
        CHECK(ue(&r) == 2);
        ue(&r), bit(&r);
        int w = (ue(&r) + 1) * 16, h = (ue(&r) + 1) * 16;
        CHECK(bit(&r) == 1);
        bit(&r);
        if (bit(&r)) {
            w -= 2 * ue(&r), w -= 2 * ue(&r);
            h -= 2 * ue(&r), h -= 2 * ue(&r);
        }
        CHECK(w == SIZE[i][0] && h == SIZE[i][1]);
        CHECK(h264_sps_write(raw, 6, &p) == 0);
    }
    CHECK(h264_level_idc(1920, 1080, 30) == 40 && h264_level_idc(1280, 720, 30) == 31);
}

// ---- ONVIF ----

static void test_topics(void)
{
    const uint32_t cell = 1 << ONVIF_TOPIC_CELL_MOTION, alarm = 1 << ONVIF_TOPIC_MOTION_ALARM, input = 1 << ONVIF_TOPIC_DIGITAL_INPUT;
#define T(x) onvif_topic_mask(x)
    CHECK(T("") == 0); // a missing filter is the caller's business
    CHECK(T("tns1:RuleEngine/CellMotionDetector/Motion") == cell);
    CHECK(T("  tns1:VideoSource/MotionAlarm | tns1:Device/Trigger/DigitalInput ") == (alarm | input));
    CHECK(T("tt:RuleEngine//.") == cell); // any prefix, subtree
    CHECK(T("tns1:RuleEngine/CellMotionDetector") == 0 && T("tns1:Nothing/Here") == 0);
}

static void test_scopes(void)
{
    CHECK(ws_types_match("") && ws_types_match("dn:NetworkVideoTransmitter") && ws_types_match(" tds:Device dn:NetworkVideoTransmitter "));
    CHECK(!ws_types_match("dn:NetworkVideoDisplay") && !ws_types_match("wsdp:Printer"));
    const char *have = "onvif://www.onvif.org/type/video_encoder onvif://www.onvif.org/Profile/Streaming onvif://www.onvif.org/name/Cam";
    CHECK(ws_scopes_match("", have, "") && ws_scopes_match("onvif://www.onvif.org/type", have, ""));
    CHECK(ws_scopes_match("onvif://www.onvif.org/type/ onvif://www.onvif.org/name/Cam", have, ""));
    CHECK(!ws_scopes_match("onvif://www.onvif.org/ty", have, "") && !ws_scopes_match("onvif://www.onvif.org/name/Other", have, ""));
    CHECK(!ws_scopes_match("onvif://www.onvif.org/type", have, "http://docs.oasis-open.org/ws-dd/ns/discovery/2009/01/strcmp0"));
}

// ---- motion ----

#define W 128
#define H 72
static void picture(uint8_t *g, int light, int x, int seed)
{
    srand(seed);
    for (int i = 0; i < W * H; i++) g[i] = 60 + light + i % W / 2 + rand() % 7; // a gradient with noise
    for (int row = 20; x >= 0 && row < 50; row++) memset(g + row * W + x, 220, 16);
}

static void test_motion(void)
{
    static motion_state_t s;
    static uint8_t g[W * H];
    int hits = 0;
#define RUN(n, light, x) for (int i = 0; i < n; i++) picture(g, light, x, seed++), hits += motion_analyze(&s, g, W, H, W, 50)
    int seed = 1;
    RUN(100, 0, -1);
    CHECK(hits == 0); // noise
    RUN(50, i, -1);
    CHECK(hits == 0); // daylight changes
    RUN(20, 50 + 25, -1);
    CHECK(hits == 0); // exposure jump
    RUN(30, 75, i * 3);
    CHECK(hits > 20); // something walks through
    hits = 0;
    RUN(200, 75, 90);
    hits = 0;
    RUN(20, 75, 90);
    CHECK(hits == 0); // and stays: becomes background
    CHECK(!motion_analyze(&s, g, 4, 4, 4, 50)); // too small to judge
    CHECK(motion_threshold(100) < motion_threshold(50) && motion_threshold(50) < motion_threshold(1));
}

// ---- damaged input: the sanitizers are the judges ----

static void test_mutations(void)
{
    static const char *const SEED[] = {
        "<s:Envelope xmlns:s='http://soap'><s:Body><Get a=\"1\"><Name>a&lt;&#65;</Name></Get></s:Body></s:Envelope>",
        "SETUP rtsp://h/stream/main RTSP/1.0\r\nCSeq: 3\r\nTransport: RTP/AVP/TCP;unicast;interleaved=0-1\r\nContent-Length: 2\r\n\r\nhi",
        "Digest username=\"admin\", realm=\"onvif-camera\", nonce=\"abc\", uri=\"/x\", qop=auth, nc=1, cnonce=\"xyz\", response=\"04bb\"",
        "tns1:RuleEngine/CellMotionDetector/Motion|tns1:VideoSource//.",
        "onvif://www.onvif.org/type/video_encoder onvif://www.onvif.org/name/Cam", "PT1M30.5S", "2024-02-29T23:59:59.123Z"};
    static const char SPECIAL[] = "<>&;\"'=/:,| \r\n\\!?-[]\t.";
    srand(1);
    for (int round = 0; round < 200000; round++) {
        const char *seed = SEED[round % (sizeof(SEED) / sizeof(SEED[0]))];
        size_t len = strlen(seed);
        char *t = malloc(len + 1); // exactly sized, so that every overrun is caught
        memcpy(t, seed, len + 1);
        for (int i = rand() % 5; i >= 0; i--) t[rand() % len] = rand() % 2 ? SPECIAL[rand() % (sizeof(SPECIAL) - 1)] : 1 + rand() % 255;
        if (rand() % 3 == 0) t[len = rand() % len] = 0;
        t = realloc(t, len + 1);
        xml_node_t root, n;
        char b[24];
        if (xml_parse(t, len, &root) && xml_path(&root, "Body/Get", &n)) {
            xml_child_text(&n, "Name", b, sizeof(b));
            xml_attr(&n, "a", b, sizeof(b));
            const xml_node_t *up[] = {&root};
            xml_namespace(&n, up, 1, b, sizeof(b));
        }
        rtsp_request_t r;
        rtsp_transport_t tr;
        CHECK(rtsp_parse_request(t, len, &r) <= (int)len);
        rtsp_parse_transport(t, &tr);
        auth_digest_verify(t, "GET", "admin", "pw", NULL, "abc", NULL, 0);
        uint8_t hash[20];
        auth_wsse_verify(t, t, t, "pw", hash);
        auth_parse_utc(t);
        xml_parse_duration_ms(t);
        onvif_topic_mask(t);
        ws_types_match(t);
        ws_scopes_match(t, t, "");
        free(t);
    }
}

int main(void)
{
    test_auth();
    test_xml();
    test_rtsp();
    test_rtp();
    test_sps();
    test_topics();
    test_scopes();
    test_motion();
    test_mutations();
    printf("%d checks, %d failed\n", s_checks, s_failed);
    return s_failed != 0;
}
