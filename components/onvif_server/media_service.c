// SPDX-License-Identifier: Apache-2.0
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "onvif_internal.h"
#include "video_pipeline.h"

// Fixed objects: one video source, and per stream one profile with its encoder configuration.
static const char *const PROFILE[] = {"profile_main", "profile_sub"}, *const ENCODER[] = {"encoder_main", "encoder_sub"},
                  *const NAME[] = {"main", "sub"};
#define SOURCE "video_source"
#define SOURCE_CONFIG "video_source_config"

typedef struct {
    int count;
    struct { int w, h, fps, kbps; } s[2];
    float camera_fps;
} streams_t;

static streams_t streams(const app_config_t *c)
{
    video_pipeline_stats_t st;
    video_pipeline_get_stats(&st, false);
    streams_t r = {.count = 1 + (c->sub_stream && st.sub_width), .camera_fps = c->fps};
    // Without a camera, report what is configured.
    r.s[0].w = st.width ? st.width : c->width;
    r.s[0].h = st.height ? st.height : c->height;
    r.s[0].kbps = c->bitrate_kbps;
    r.s[1].w = st.sub_width;
    r.s[1].h = st.sub_height;
    r.s[1].kbps = c->sub_bitrate_kbps;
    r.s[0].fps = r.s[1].fps = c->fps;
    return r;
}

// Quality 1..5 is the lowest quantizer the rate control may use; 3 is the default of 18.
static int quality(int qp_min) { return qp_min >= 26 ? 1 : qp_min >= 22 ? 2 : qp_min >= 18 ? 3 : qp_min >= 14 ? 4 : 5; }

static void resolution(xml_out_t *o, const char *tag, int w, int h)
{
    xml_printf(o, "<tt:%s><tt:Width>%d</tt:Width><tt:Height>%d</tt:Height></tt:%s>", tag, w, h, tag);
}

static void source_config(xml_out_t *o, const streams_t *t, const char *tag)
{
    xml_printf(o, "<%s token=\"" SOURCE_CONFIG "\"><tt:Name>camera</tt:Name><tt:UseCount>%d</tt:UseCount><tt:SourceToken>" SOURCE
                  "</tt:SourceToken><tt:Bounds x=\"0\" y=\"0\" width=\"%d\" height=\"%d\"/></%s>", tag, t->count, t->s[0].w, t->s[0].h, tag);
}

static void encoder_config(xml_out_t *o, const streams_t *t, const app_config_t *c, int i, const char *tag)
{
    xml_printf(o, "<%s token=\"%s\"><tt:Name>%s</tt:Name><tt:UseCount>1</tt:UseCount><tt:Encoding>H264</tt:Encoding>", tag, ENCODER[i], NAME[i]);
    resolution(o, "Resolution", t->s[i].w, t->s[i].h);
    xml_printf(o,
               "<tt:Quality>%d</tt:Quality><tt:RateControl><tt:FrameRateLimit>%d</tt:FrameRateLimit><tt:EncodingInterval>1</tt:EncodingInterval>"
               "<tt:BitrateLimit>%d</tt:BitrateLimit></tt:RateControl><tt:H264><tt:GovLength>%ld</tt:GovLength><tt:H264Profile>Baseline</tt:H264Profile>"
               "</tt:H264><tt:Multicast><tt:Address><tt:Type>IPv4</tt:Type><tt:IPv4Address>0.0.0.0</tt:IPv4Address></tt:Address><tt:Port>0</tt:Port>"
               "<tt:TTL>0</tt:TTL><tt:AutoStart>false</tt:AutoStart></tt:Multicast><tt:SessionTimeout>PT60S</tt:SessionTimeout></%s>",
               quality(c->qp_min), t->s[i].fps, t->s[i].kbps, c->gop, tag);
}

static void profile(xml_out_t *o, const streams_t *t, const app_config_t *c, int i, const char *tag)
{
    xml_printf(o, "<trt:%s token=\"%s\" fixed=\"true\"><tt:Name>%s</tt:Name>", tag, PROFILE[i], NAME[i]);
    source_config(o, t, "tt:VideoSourceConfiguration");
    encoder_config(o, t, c, i, "tt:VideoEncoderConfiguration");
    xml_printf(o, "</trt:%s>", tag);
}

// Finds the stream a token in the request means; answers with a fault otherwise.
static int by_token(soap_t *s, const streams_t *t, const char *element, const char *const *tokens, const char *fault, bool optional)
{
    char v[64];
    if (!xml_child_text(s->body, element, v, sizeof(v)) || !v[0]) {
        if (optional) return 0;
    } else {
        for (int i = 0; i < t->count; i++)
            if (!strcmp(v, tokens[i])) return i;
    }
    FAULT_SENDER(s, fault, "No such token");
    return -1;
}

void onvif_media_caps(xml_out_t *o)
{
    xml_raw(o, "<trt:Capabilities SnapshotUri=\"true\" Rotation=\"false\" VideoSourceMode=\"false\" OSD=\"false\">"
               "<trt:ProfileCapabilities MaximumNumberOfProfiles=\"2\"/><trt:StreamingCapabilities RTPMulticast=\"false\" RTP_TCP=\"false\""
               " RTP_RTSP_TCP=\"true\" NonAggregateControl=\"false\"/></trt:Capabilities>");
}

static void GetServiceCapabilities(soap_t *s)
{
    xml_raw(s->out, "<trt:GetServiceCapabilitiesResponse>");
    onvif_media_caps(s->out);
    xml_raw(s->out, "</trt:GetServiceCapabilitiesResponse>");
}

static void GetProfiles(soap_t *s)
{
    const streams_t t = streams(&s->cfg);
    xml_raw(s->out, "<trt:GetProfilesResponse>");
    for (int i = 0; i < t.count; i++) profile(s->out, &t, &s->cfg, i, "Profiles");
    xml_raw(s->out, "</trt:GetProfilesResponse>");
}

static void GetProfile(soap_t *s)
{
    const streams_t t = streams(&s->cfg);
    const int i = by_token(s, &t, "ProfileToken", PROFILE, "ter:NoProfile", false);
    if (i < 0) return;
    xml_raw(s->out, "<trt:GetProfileResponse>");
    profile(s->out, &t, &s->cfg, i, "Profile");
    xml_raw(s->out, "</trt:GetProfileResponse>");
}

static void GetVideoSources(soap_t *s)
{
    const streams_t t = streams(&s->cfg);
    xml_printf(s->out, "<trt:GetVideoSourcesResponse><trt:VideoSources token=\"" SOURCE "\"><tt:Framerate>%.1f</tt:Framerate>", t.camera_fps);
    resolution(s->out, "Resolution", t.s[0].w, t.s[0].h);
    xml_raw(s->out, "</trt:VideoSources></trt:GetVideoSourcesResponse>");
}

static void source_configs(soap_t *s, const char *response, const char *tag)
{
    const streams_t t = streams(&s->cfg);
    xml_printf(s->out, "<trt:%s>", response);
    source_config(s->out, &t, tag);
    xml_printf(s->out, "</trt:%s>", response);
}
static void GetVideoSourceConfigurations(soap_t *s) { source_configs(s, "GetVideoSourceConfigurationsResponse", "trt:Configurations"); }
static void GetCompatibleVideoSourceConfigurations(soap_t *s)
{
    source_configs(s, "GetCompatibleVideoSourceConfigurationsResponse", "trt:Configurations");
}

static void GetVideoSourceConfiguration(soap_t *s)
{
    char v[64] = "";
    xml_child_text(s->body, "ConfigurationToken", v, sizeof(v));
    if (strcmp(v, SOURCE_CONFIG)) FAULT_SENDER(s, "ter:NoConfig", "No such token");
    else source_configs(s, "GetVideoSourceConfigurationResponse", "trt:Configuration");
}

static void GetVideoSourceConfigurationOptions(soap_t *s)
{
    const streams_t t = streams(&s->cfg);
    xml_printf(s->out,
               "<trt:GetVideoSourceConfigurationOptionsResponse><trt:Options MaximumNumberOfProfiles=\"2\"><tt:BoundsRange>"
               "<tt:XRange><tt:Min>0</tt:Min><tt:Max>0</tt:Max></tt:XRange><tt:YRange><tt:Min>0</tt:Min><tt:Max>0</tt:Max></tt:YRange>"
               "<tt:WidthRange><tt:Min>%d</tt:Min><tt:Max>%d</tt:Max></tt:WidthRange><tt:HeightRange><tt:Min>%d</tt:Min><tt:Max>%d</tt:Max></tt:HeightRange>"
               "</tt:BoundsRange><tt:VideoSourceTokensAvailable>" SOURCE "</tt:VideoSourceTokensAvailable></trt:Options>"
               "</trt:GetVideoSourceConfigurationOptionsResponse>", t.s[0].w, t.s[0].w, t.s[0].h, t.s[0].h);
}

static void encoder_configs(soap_t *s, const char *response)
{
    const streams_t t = streams(&s->cfg);
    xml_printf(s->out, "<trt:%s>", response);
    for (int i = 0; i < t.count; i++) encoder_config(s->out, &t, &s->cfg, i, "trt:Configurations");
    xml_printf(s->out, "</trt:%s>", response);
}
static void GetVideoEncoderConfigurations(soap_t *s) { encoder_configs(s, "GetVideoEncoderConfigurationsResponse"); }

static void GetCompatibleVideoEncoderConfigurations(soap_t *s)
{
    const streams_t t = streams(&s->cfg); // profiles are fixed, so only their own configuration fits
    const int i = by_token(s, &t, "ProfileToken", PROFILE, "ter:NoProfile", false);
    if (i < 0) return;
    xml_raw(s->out, "<trt:GetCompatibleVideoEncoderConfigurationsResponse>");
    encoder_config(s->out, &t, &s->cfg, i, "trt:Configurations");
    xml_raw(s->out, "</trt:GetCompatibleVideoEncoderConfigurationsResponse>");
}

static void GetVideoEncoderConfiguration(soap_t *s)
{
    const streams_t t = streams(&s->cfg);
    const int i = by_token(s, &t, "ConfigurationToken", ENCODER, "ter:NoConfig", false);
    if (i < 0) return;
    xml_raw(s->out, "<trt:GetVideoEncoderConfigurationResponse>");
    encoder_config(s->out, &t, &s->cfg, i, "trt:Configuration");
    xml_raw(s->out, "</trt:GetVideoEncoderConfigurationResponse>");
}

#define MAX_MODES 48
typedef struct { int n, w[MAX_MODES], h[MAX_MODES]; } sizes_t;
static void main_sizes(const streams_t *t, sizes_t *z)
{
    video_mode_t *m = calloc(MAX_MODES, sizeof(*m));
    const size_t n = m ? onvif_get_modes(m, MAX_MODES) : 0;
    z->n = 0;
    for (size_t i = 0; i < n; i++) {
        if (m[i].format != VIDEO_FORMAT_MJPEG || m[i].width > 1920 || m[i].height > 1088) continue;
        int k = 0;
        while (k < z->n && (z->w[k] != m[i].width || z->h[k] != m[i].height)) k++;
        if (k < z->n) continue;
        z->w[z->n] = m[i].width;
        z->h[z->n++] = m[i].height;
    }
    free(m);
    if (!z->n) {
        z->w[0] = t->s[0].w;
        z->h[0] = t->s[0].h;
        z->n = 1;
    }
}

static void GetVideoEncoderConfigurationOptions(soap_t *s)
{
    const streams_t t = streams(&s->cfg);
    char v[64];
    // Either token may name the stream.
    const int i = xml_child_text(s->body, "ConfigurationToken", v, sizeof(v)) && v[0]
                      ? by_token(s, &t, "ConfigurationToken", ENCODER, "ter:NoConfig", false)
                      : by_token(s, &t, "ProfileToken", PROFILE, "ter:NoProfile", true);
    if (i < 0) return;
    sizes_t z = {.n = 1, .w = {t.s[i].w}, .h = {t.s[i].h}};
    if (i == 0) main_sizes(&t, &z);
    static const char HEAD[] = "<trt:GetVideoEncoderConfigurationOptionsResponse><trt:Options><tt:QualityRange><tt:Min>1</tt:Min><tt:Max>5</tt:Max>"
                               "</tt:QualityRange><tt:H264>";
    xml_raw(s->out, HEAD);
    char ranges[420];
    snprintf(ranges, sizeof(ranges),
             "<tt:GovLengthRange><tt:Min>1</tt:Min><tt:Max>250</tt:Max></tt:GovLengthRange><tt:FrameRateRange><tt:Min>1</tt:Min><tt:Max>30</tt:Max>"
             "</tt:FrameRateRange><tt:EncodingIntervalRange><tt:Min>1</tt:Min><tt:Max>1</tt:Max></tt:EncodingIntervalRange>"
             "<tt:H264ProfilesSupported>Baseline</tt:H264ProfilesSupported>");
    for (int k = 0; k < z.n; k++) resolution(s->out, "ResolutionsAvailable", z.w[k], z.h[k]);
    xml_raw(s->out, ranges);
    xml_raw(s->out, "</tt:H264><tt:Extension><tt:H264>");
    for (int k = 0; k < z.n; k++) resolution(s->out, "ResolutionsAvailable", z.w[k], z.h[k]);
    xml_raw(s->out, ranges);
    xml_printf(s->out, "<tt:BitrateRange><tt:Min>%d</tt:Min><tt:Max>%d</tt:Max></tt:BitrateRange></tt:H264></tt:Extension></trt:Options>"
                       "</trt:GetVideoEncoderConfigurationOptionsResponse>", i ? 50 : 100, i ? 4000 : 12000);
}

static void SetVideoEncoderConfiguration(soap_t *s)
{
    const streams_t t = streams(&s->cfg);
    xml_node_t c;
    char v[64] = "";
    int i = 0;
    if (!xml_child(s->body, "Configuration", &c) || !xml_attr(&c, "token", v, sizeof(v))) i = t.count;
    while (i < t.count && strcmp(v, ENCODER[i])) i++;
    if (i >= t.count) {
        FAULT_SENDER(s, "ter:NoConfig", "No such token");
        return;
    }
    static const struct { const char *path, *key; bool both; } F[] = {
        {"Resolution/Width", "width", false}, {"Resolution/Height", "height", false}, {"RateControl/FrameRateLimit", "fps", false},
        {"H264/GovLength", "gop", false}, {"RateControl/BitrateLimit", "bitrate_kbps", true}, {"Quality", "qp_min", false}};
    cJSON *j = cJSON_CreateObject();
    int w = t.s[i].w, h = t.s[i].h;
    const char *bad = NULL;
    if (xml_child_text(&c, "Encoding", v, sizeof(v)) && strcmp(v, "H264")) bad = "Only H264 is supported";
    for (int k = 0; k < 6; k++) {
        if (!xml_child_text(&c, F[k].path, v, sizeof(v))) continue;
        int n = atof(v); // Quality is a float
        if (k == 0) w = n;
        if (k == 1) h = n;
        if (k == 5) {
            if (n < 1 || n > 5) bad = "Quality is out of range";
            if (n == quality(s->cfg.qp_min)) continue; // keep a finer setting from the web page
            n = 30 - 4 * n;
        }
        // Frame rate, GOP and quality are shared; the sub stream only has its own bit rate.
        if (i == 0) cJSON_AddNumberToObject(j, F[k].key, n);
        else if (F[k].both) cJSON_AddNumberToObject(j, "sub_bitrate_kbps", n);
    }
    sizes_t z = {.n = 1, .w = {t.s[i].w}, .h = {t.s[i].h}};
    if (i == 0) main_sizes(&t, &z);
    int k = 0;
    while (k < z.n && (z.w[k] != w || z.h[k] != h)) k++;
    if (k == z.n) bad = "The camera does not offer this resolution";
    char field[32];
    if (!bad && app_config_update(j, field, sizeof(field), NULL) != ESP_OK) bad = "A value is out of range";
    cJSON_Delete(j);
    if (bad) FAULT_SENDER(s, "ter:ConfigModify", bad);
    else xml_raw(s->out, "<trt:SetVideoEncoderConfigurationResponse/>");
}

static void GetGuaranteedNumberOfVideoEncoderInstances(soap_t *s)
{
    const int n = streams(&s->cfg).count;
    xml_printf(s->out, "<trt:GetGuaranteedNumberOfVideoEncoderInstancesResponse><trt:TotalNumber>%d</trt:TotalNumber><trt:H264>%d</trt:H264>"
                       "</trt:GetGuaranteedNumberOfVideoEncoderInstancesResponse>", n, n);
}

static void media_uri(soap_t *s, const char *response, const char *uri)
{
    xml_printf(s->out, "<trt:%s><trt:MediaUri><tt:Uri>%s</tt:Uri><tt:InvalidAfterConnect>false</tt:InvalidAfterConnect>"
                       "<tt:InvalidAfterReboot>false</tt:InvalidAfterReboot><tt:Timeout>PT0S</tt:Timeout></trt:MediaUri></trt:%s>", response, uri, response);
}

static void GetStreamUri(soap_t *s)
{
    const streams_t t = streams(&s->cfg);
    const int i = by_token(s, &t, "ProfileToken", PROFILE, "ter:NoProfile", false);
    if (i < 0) return;
    char v[32] = "";
    if (xml_child_text(s->body, "StreamSetup/Stream", v, sizeof(v)) && strcmp(v, "RTP-Unicast")) {
        FAULT_SENDER(s, "ter:InvalidStreamSetup", "Only RTP-Unicast is supported");
        return;
    }
    if (xml_child_text(s->body, "StreamSetup/Transport/Protocol", v, sizeof(v)) && !strcmp(v, "HTTP")) {
        FAULT_SENDER(s, "ter:InvalidStreamSetup", "RTSP over HTTP is not supported");
        return;
    }
    char uri[64];
    snprintf(uri, sizeof(uri), "rtsp://%s:554/stream/%s", s->ip, NAME[i]);
    media_uri(s, "GetStreamUriResponse", uri);
}

static void GetSnapshotUri(soap_t *s)
{
    const streams_t t = streams(&s->cfg);
    if (by_token(s, &t, "ProfileToken", PROFILE, "ter:NoProfile", false) < 0) return;
    char uri[64];
    snprintf(uri, sizeof(uri), "http://%s/snapshot.jpg", s->ip);
    media_uri(s, "GetSnapshotUriResponse", uri);
}

static void SetSynchronizationPoint(soap_t *s)
{
    const streams_t t = streams(&s->cfg);
    const int i = by_token(s, &t, "ProfileToken", PROFILE, "ter:NoProfile", false);
    if (i < 0) return;
    video_pipeline_request_keyframe(i);
    xml_raw(s->out, "<trt:SetSynchronizationPointResponse/>");
}

#define OP(n) {#n, n, false}
const soap_entry_t ONVIF_MEDIA_OPS[] = {
    {"GetServiceCapabilities", GetServiceCapabilities, true}, OP(GetProfiles), OP(GetProfile), OP(GetVideoSources),
    OP(GetVideoSourceConfigurations), OP(GetVideoSourceConfiguration), OP(GetVideoSourceConfigurationOptions),
    OP(GetCompatibleVideoSourceConfigurations), OP(GetVideoEncoderConfigurations), OP(GetVideoEncoderConfiguration),
    OP(GetCompatibleVideoEncoderConfigurations), OP(GetVideoEncoderConfigurationOptions), OP(SetVideoEncoderConfiguration),
    OP(GetGuaranteedNumberOfVideoEncoderInstances), OP(GetStreamUri), OP(GetSnapshotUri), OP(SetSynchronizationPoint), {0}};
