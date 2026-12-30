// SPDX-License-Identifier: Apache-2.0
#include <string.h>

#include "esp_check.h"
#include "esp_h264_enc_dual_hw.h"
#include "esp_h264_enc_single_hw.h"
#include "encoder_heap.h"
#include "h264_sps.h"
#include "esp_private/periph_ctrl.h"
#include "hal/axi_icm_ll.h"
#include "soc/hp_sys_clkrst_struct.h"
#include "video_encoder.h"

static const char *TAG = "h264";

#define MAX_STREAMS 2

struct h264_encoder {
    int count;
    esp_h264_enc_handle_t single;
    esp_h264_enc_dual_handle_t dual;
    esp_h264_enc_param_hw_handle_t param[MAX_STREAMS];
    uint8_t sps[MAX_STREAMS][VIDEO_MAX_PARAM_SET];
    size_t sps_len[MAX_STREAMS];
};

// A restart without a power cycle leaves the encoder clocked and its DMA waiting for memory
// accesses that will never finish. esp_h264 1.5.2 then waits forever for that DMA to become idle.
// It skips the wait when the clocks are off, so reset the module and turn them off first.
static void recover_after_restart(void)
{
    static bool done;
    if (done) return;
    done = true;
    PERIPH_RCC_ATOMIC() {
        HP_SYS_CLKRST.hp_rst_en2.reg_rst_en_h264 = 1;
        HP_SYS_CLKRST.hp_rst_en2.reg_rst_en_h264 = 0;
        HP_SYS_CLKRST.soc_clk_ctrl1.reg_h264_sys_clk_en = 0;
        HP_SYS_CLKRST.peri_clk_ctrl26.reg_h264_clk_en = 0;
    }
}

// The encoder needs 33.4 ms for a 1080p picture when nothing disturbs it, but 37.4 ms while the JPEG
// decoder competes for PSRAM. Giving the encoder priority costs the decoder 6 of its 8 spare ms.
static void prioritize_encoder(void)
{
    axi_icm_ll_set_h264_dma_qos_arbiter_prio(0, 8, 8);
    axi_icm_ll_set_h264_dma_qos_arbiter_prio(1, 8, 8);
}

static esp_err_t to_esp(esp_h264_err_t e)
{
    switch (e) {
    case ESP_H264_ERR_OK: return ESP_OK;
    case ESP_H264_ERR_ARG: return ESP_ERR_INVALID_ARG;
    case ESP_H264_ERR_MEM:
    case ESP_H264_ERR_OVERFLOW: return ESP_ERR_INVALID_SIZE;
    case ESP_H264_ERR_TIMEOUT: return ESP_ERR_TIMEOUT;
    default: return ESP_FAIL;
    }
}

static esp_h264_enc_cfg_t to_cfg(const h264_encoder_config_t *c)
{
    return (esp_h264_enc_cfg_t){
        .pic_type = ESP_H264_RAW_FMT_O_UYY_E_VYY,
        .gop = c->gop,
        .fps = c->fps,
        .res = {c->width, c->height},
        .rc = {.bitrate = c->bitrate, .qp_min = c->qp_min, .qp_max = c->qp_max},
    };
}

esp_err_t h264_encoder_new(const h264_encoder_config_t *cfg, int count, h264_encoder_handle_t *out)
{
    ESP_RETURN_ON_FALSE(count >= 1 && count <= MAX_STREAMS, ESP_ERR_INVALID_ARG, TAG, "stream count");
    ESP_RETURN_ON_ERROR(encoder_heap_init(), TAG, "encoder memory");
    struct h264_encoder *e = calloc(1, sizeof(*e));
    ESP_RETURN_ON_FALSE(e, ESP_ERR_NO_MEM, TAG, "no memory");
    e->count = count;
    recover_after_restart();
    prioritize_encoder();
    esp_h264_err_t err;
    if (count == 1) {
        const esp_h264_enc_cfg_hw_t c = to_cfg(&cfg[0]);
        err = esp_h264_enc_hw_new(&c, &e->single);
        if (err == ESP_H264_ERR_OK) err = esp_h264_enc_hw_get_param_hd(e->single, &e->param[0]);
        if (err == ESP_H264_ERR_OK) err = esp_h264_enc_open(e->single);
    } else {
        const esp_h264_enc_cfg_dual_hw_t c = {.cfg0 = to_cfg(&cfg[0]), .cfg1 = to_cfg(&cfg[1])};
        err = esp_h264_enc_dual_hw_new(&c, &e->dual);
        if (err == ESP_H264_ERR_OK) err = esp_h264_enc_dual_hw_get_param_hd0(e->dual, &e->param[0]);
        if (err == ESP_H264_ERR_OK) err = esp_h264_enc_dual_hw_get_param_hd1(e->dual, &e->param[1]);
        if (err == ESP_H264_ERR_OK) err = esp_h264_enc_dual_open(e->dual);
    }
    if (err != ESP_H264_ERR_OK) {
        ESP_LOGE(TAG, "cannot create the encoder (%d)", err);
        h264_encoder_delete(e);
        return to_esp(err);
    }
    for (int i = 0; i < count; i++) {
        const h264_sps_params_t p = {cfg[i].width, cfg[i].height, cfg[i].fps};
        e->sps_len[i] = h264_sps_write(e->sps[i], sizeof(e->sps[i]), &p);
    }
    ESP_LOGI(TAG, "encoder memory left: %u bytes", encoder_heap_free());
    *out = e;
    return ESP_OK;
}

void h264_encoder_delete(h264_encoder_handle_t e)
{
    if (!e)
        return;
    if (e->single) {
        esp_h264_enc_close(e->single);
        esp_h264_enc_del(e->single);
    }
    if (e->dual) {
        esp_h264_enc_dual_close(e->dual);
        esp_h264_enc_dual_del(e->dual);
    }
    free(e);
}

// The encoder writes [SPS, PPS,] slice, each behind a 4-byte start code. The parameter sets are
// tiny, so only the first bytes are searched and never the slice.
static bool split_nals(media_frame_t *f, const uint8_t *sps, size_t sps_len)
{
    const uint8_t *p = f->data, *end = f->data + f->len, *limit = f->len > 160 ? p + 160 : end;
    f->nal_count = 0;
    while (p + 5 <= end && f->nal_count < MEDIA_FRAME_MAX_NALS) {
        if (p[0] || p[1] || p[2] || p[3] != 1)
            return false;
        const uint8_t *nal = p + 4;
        const int type = nal[0] & 0x1F;
        if (type == 1 || type == 5) {
            f->nals[f->nal_count++] = (media_nal_t){nal, end - nal};
            f->keyframe = type == 5;
            return true;
        }
        const uint8_t *next = nal + 1;
        while (next + 4 <= limit && (next[0] || next[1] || next[2] || next[3] != 1))
            next++;
        if (next + 4 > limit)
            return false;
        f->nals[f->nal_count++] = type == 7 ? (media_nal_t){sps, sps_len} : (media_nal_t){nal, next - nal};
        p = next;
    }
    return false;
}

esp_err_t h264_encoder_encode(h264_encoder_handle_t e, int stream, const media_frame_t *yuv, media_frame_t *out)
{
    esp_h264_enc_in_frame_t in = {.raw_data = {yuv->data, VIDEO_RAW_SIZE(yuv->width, yuv->height)}};
    esp_h264_enc_out_frame_t o = {.raw_data = {out->data, out->capacity}};
    const esp_h264_err_t err = e->dual ? esp_h264_enc_dual_process_one(e->dual, stream, &in, &o)
                                       : esp_h264_enc_process(e->single, &in, &o);
    if (err != ESP_H264_ERR_OK)
        return to_esp(err);
    out->len = o.length;
    out->width = yuv->width;
    out->height = yuv->height;
    out->pts_us = yuv->pts_us;
    out->seq = yuv->seq;
    return split_nals(out, e->sps[stream], e->sps_len[stream]) ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

esp_err_t h264_encoder_set_rate(h264_encoder_handle_t e, int stream, uint32_t bitrate, uint8_t fps)
{
    if (stream >= e->count)
        return ESP_ERR_INVALID_ARG;
    esp_h264_err_t err = esp_h264_enc_set_fps(&e->param[stream]->base, fps);
    if (err == ESP_H264_ERR_OK) err = esp_h264_enc_set_bitrate(&e->param[stream]->base, bitrate);
    return to_esp(err);
}

void h264_encoder_request_idr(h264_encoder_handle_t e, int stream)
{
    if (stream < e->count)
        esp_h264_enc_force_idr(&e->param[stream]->base);
}
