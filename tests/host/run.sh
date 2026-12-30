#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Builds and runs the host tests with the address and undefined-behaviour sanitizers. Needs only a C compiler.
set -e
cd "$(dirname "$0")"
C=../../components
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
${CC:-cc} -std=gnu17 -g -O1 -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. -I$C/http_server/include -I$C/xml_lite/include -I$C/rtp_h264/include -I$C/onvif_events/include \
    -I$C/rtsp_server -I$C/onvif_discovery -I$C/motion_detector \
    test_main.c $C/http_server/auth.c $C/xml_lite/xml_lite.c $C/rtp_h264/rtp_h264.c $C/rtp_h264/h264_sps.c \
    $C/onvif_events/topic_filter.c $C/rtsp_server/rtsp_parser.c $C/onvif_discovery/ws_scopes.c $C/motion_detector/motion_algorithm.c \
    -lm -o "$out/test"
"$out/test"
