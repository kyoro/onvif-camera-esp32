// SPDX-License-Identifier: Apache-2.0
// Just enough XML for SOAP requests, without allocation: a checked document can be walked by
// element and local name. Documents with a DTD are rejected, so entities cannot expand.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *tag, *tag_end;     // from '<' to after '>' of the start tag
    const char *body, *body_end;   // between start and end tag
    const char *end;               // after the end tag
} xml_node_t;

// Well-formed enough to walk: balanced, not nested too deeply, one root. False otherwise.
bool xml_parse(const char *text, size_t len, xml_node_t *root);
bool xml_first(const xml_node_t *parent, xml_node_t *out); // first child element
bool xml_next(const xml_node_t *parent, xml_node_t *node); // in place: next sibling
bool xml_is(const xml_node_t *n, const char *local_name);
bool xml_child(const xml_node_t *parent, const char *local_name, xml_node_t *out);
bool xml_path(const xml_node_t *parent, const char *path, xml_node_t *out); // "Header/Security"
void xml_name(const xml_node_t *n, char *out, size_t size);
// Text with surrounding space removed and entities decoded. False if it does not fit.
bool xml_text(const xml_node_t *n, char *out, size_t size);
bool xml_child_text(const xml_node_t *parent, const char *path, char *out, size_t size);
bool xml_attr(const xml_node_t *n, const char *local_name, char *out, size_t size);
// The namespace of n, looked up in n and then in the given ancestors, nearest first.
bool xml_namespace(const xml_node_t *n, const xml_node_t *const *ancestors, int count, char *out, size_t size);

// Growing output buffer. A failed allocation sticks; check ok at the end.
typedef struct {
    char *data;
    size_t len, cap;
    bool ok;
} xml_out_t;
void xml_out_init(xml_out_t *o, size_t initial);
void xml_out_free(xml_out_t *o);
void xml_raw(xml_out_t *o, const char *s);
void xml_printf(xml_out_t *o, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void xml_escaped(xml_out_t *o, const char *s);

// xs:duration such as PT60S or PT1M30.5S to milliseconds, -1 if malformed. No years or months.
int64_t xml_parse_duration_ms(const char *s);

#ifdef __cplusplus
}
#endif
