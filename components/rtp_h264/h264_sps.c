// SPDX-License-Identifier: Apache-2.0
#include "h264_sps.h"

#include <stdbool.h>

typedef struct {
    uint8_t *out;
    size_t size, len;
    uint8_t cur, bits, zeros;
    bool overflow;
} bits_t;

static void put_byte(bits_t *b, uint8_t v)
{
    if (b->zeros >= 2 && v <= 3) { // emulation prevention
        if (b->len < b->size) b->out[b->len] = 3;
        b->len++;
        b->zeros = 0;
    }
    if (b->len < b->size) b->out[b->len] = v;
    b->len++;
    b->zeros = v ? 0 : b->zeros + 1;
    if (b->len > b->size) b->overflow = true;
}
static void u(bits_t *b, uint32_t v, int n)
{
    while (n--) {
        b->cur = b->cur << 1 | ((v >> n) & 1);
        if (++b->bits == 8) {
            put_byte(b, b->cur);
            b->bits = b->cur = 0;
        }
    }
}
static void ue(bits_t *b, uint32_t v)
{
    int n = 0;
    for (uint32_t t = v + 1; t > 1; t >>= 1) n++;
    u(b, 0, n);
    u(b, v + 1, n + 1);
}

uint8_t h264_level_idc(uint16_t width, uint16_t height, uint8_t fps)
{
    static const struct { uint32_t mbps, fs; uint8_t idc; } T[] = {
        {11880, 396, 20}, {20250, 1620, 22}, {40500, 1620, 30}, {108000, 3600, 31}, {216000, 5120, 32},
        {245760, 8192, 40}, {522240, 8704, 42}, {589824, 22080, 50}};
    const uint32_t fs = ((width + 15) / 16) * ((height + 15) / 16);
    for (unsigned i = 0; i < sizeof(T) / sizeof(T[0]); i++)
        if (fs * fps <= T[i].mbps && fs <= T[i].fs) return T[i].idc;
    return 51;
}

size_t h264_sps_write(uint8_t *out, size_t size, const h264_sps_params_t *p)
{
    bits_t b = {.out = out, .size = size};
    const int mbw = (p->width + 15) / 16, mbh = (p->height + 15) / 16;
    u(&b, 0x67, 8);
    u(&b, 66, 8);   // baseline
    u(&b, 0xC0, 8); // constraint sets 0 and 1: constrained baseline
    u(&b, h264_level_idc(p->width, p->height, p->fps), 8);
    ue(&b, 0); // sps id
    ue(&b, 4); // log2_max_frame_num - 4: must match the encoder's slice headers
    ue(&b, 2); // pic_order_cnt_type: must match too
    ue(&b, 1); // reference frames
    u(&b, 0, 1);
    ue(&b, mbw - 1);
    ue(&b, mbh - 1);
    u(&b, 1, 1); // frame_mbs_only
    u(&b, 1, 1); // direct_8x8_inference
    const int crop_x = (mbw * 16 - p->width) / 2, crop_y = (mbh * 16 - p->height) / 2;
    u(&b, crop_x || crop_y, 1);
    if (crop_x || crop_y) {
        ue(&b, 0);
        ue(&b, crop_x);
        ue(&b, 0);
        ue(&b, crop_y);
    }
    u(&b, 1, 1); // VUI
    u(&b, 1, 1); // aspect ratio
    u(&b, 1, 8); //   square pixels
    u(&b, 0, 1); // overscan
    u(&b, 1, 1); // video signal type
    u(&b, 5, 3); //   unspecified format
    u(&b, 1, 1); //   full range
    u(&b, 1, 1); //   colour description
    u(&b, 1, 8); //   BT.709 primaries (sRGB)
    u(&b, 1, 8); //   BT.709 transfer
    u(&b, 6, 8); //   BT.601 matrix
    u(&b, 0, 1); // chroma location
    u(&b, 1, 1); // timing
    u(&b, 1, 32);
    u(&b, 2u * p->fps, 32);
    u(&b, 0, 1); //   not a fixed rate: webcams slow down in the dark
    u(&b, 0, 1); // NAL HRD
    u(&b, 0, 1); // VCL HRD
    u(&b, 0, 1); // pic_struct
    u(&b, 1, 1); // bitstream restriction: lets decoders output at once
    u(&b, 1, 1);
    ue(&b, 0);
    ue(&b, 0);
    ue(&b, 10);
    ue(&b, 10);
    ue(&b, 0); //   no reordering
    ue(&b, 1); //   one buffered frame
    u(&b, 1, 1); // stop bit
    while (b.bits) u(&b, 0, 1);
    return b.overflow ? 0 : b.len;
}
