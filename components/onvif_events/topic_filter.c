// SPDX-License-Identifier: Apache-2.0
// Kept free of ESP-IDF for the host tests.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE // strchrnul
#endif
#include <string.h>

#include "onvif_events.h"

const char *const ONVIF_TOPIC_NAMES[ONVIF_TOPIC_COUNT] = {
    "tns1:RuleEngine/CellMotionDetector/Motion",
    "tns1:VideoSource/MotionAlarm",
    "tns1:Device/Trigger/DigitalInput",
};

// Compares path segments by local name: the prefix is the client's own choice.
static bool matches(const char *p, size_t len, const char *topic)
{
    bool subtree = false;
    if (len >= 3 && !memcmp(p + len - 3, "//.", 3)) {
        subtree = true;
        len -= 3;
    }
    const char *end = p + len;
    while (p < end) {
        if (!*topic) return false;
        const char *pe = memchr(p, '/', end - p);
        if (!pe) pe = end;
        const char *te = strchrnul(topic, '/');
        const char *pc = memchr(p, ':', pe - p), *tc = memchr(topic, ':', te - topic);
        if (pc) p = pc + 1;
        if (tc) topic = tc + 1;
        const bool any = pe - p == 1 && *p == '*';
        if (!any && (pe - p != te - topic || memcmp(p, topic, pe - p))) return false;
        p = pe < end ? pe + 1 : end;
        topic = *te ? te + 1 : te;
    }
    return subtree || !*topic;
}

uint32_t onvif_topic_mask(const char *e)
{
    uint32_t mask = 0;
    while (*e) {
        while (*e == ' ' || *e == '|' || *e == '\n' || *e == '\r' || *e == '\t') e++;
        const size_t n = strcspn(e, "| \r\n\t");
        for (int t = 0; n && t < ONVIF_TOPIC_COUNT; t++)
            if (matches(e, n, ONVIF_TOPIC_NAMES[t])) mask |= 1u << t;
        e += n;
    }
    return mask;
}
