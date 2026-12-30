// SPDX-License-Identifier: Apache-2.0
#include "xml_lite.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#define GROW(p, n) heap_caps_realloc(p, n, MALLOC_CAP_SPIRAM)
#else
#define GROW(p, n) realloc(p, n)
#endif

#define MAX_DEPTH 24

static bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

static const char *find(const char *p, const char *end, const char *what)
{
    const size_t n = strlen(what);
    for (; p + n <= end; p++)
        if (!memcmp(p, what, n)) return p;
    return NULL;
}

// Moves to the next tag, skipping text, comments, CDATA and processing instructions.
// kind: 0 end of input, 1 start, 2 end, 3 empty element, -1 error
static const char *next_tag(const char *p, const char *end, int *kind, const char **after)
{
    while (p < end) {
        const char *lt = memchr(p, '<', end - p);
        if (!lt) break;
        if (end - lt < 3) goto bad;
        const char *skip = NULL;
        if (lt[1] == '?') skip = "?>";
        else if (end - lt >= 4 && !memcmp(lt, "<!--", 4)) skip = "-->";
        else if (end - lt >= 9 && !memcmp(lt, "<![CDATA[", 9)) skip = "]]>";
        else if (lt[1] == '!') goto bad; // DOCTYPE
        if (skip) {
            const char *e = find(lt + 2, end, skip);
            if (!e) goto bad;
            p = e + strlen(skip);
            continue;
        }
        char quote = 0;
        const char *q = lt + 1;
        for (; q < end; q++) {
            if (quote) {
                if (*q == quote) quote = 0;
            } else if (*q == '"' || *q == '\'') quote = *q;
            else if (*q == '>') break;
            else if (*q == '<') goto bad;
        }
        if (q >= end) goto bad;
        *after = q + 1;
        *kind = lt[1] == '/' ? 2 : q[-1] == '/' ? 3 : 1;
        return lt;
    }
    *kind = 0;
    return end;
bad:
    *kind = -1;
    return NULL;
}

static size_t name_len(const char *p, const char *end)
{
    const char *s = p;
    while (p < end && !space(*p) && *p != '>' && *p != '/' && *p != '=') p++;
    return p - s;
}

static bool element(const char *p, const char *end, xml_node_t *out)
{
    int kind;
    const char *after;
    const char *t = next_tag(p, end, &kind, &after);
    if (kind != 1 && kind != 3) return false;
    *out = (xml_node_t){t, after, after, after, after};
    if (kind == 3) return true;
    struct { const char *name; size_t len; } stack[MAX_DEPTH];
    int depth = 0;
    stack[depth].name = t + 1;
    stack[depth++].len = name_len(t + 1, after);
    p = after;
    while (depth) {
        t = next_tag(p, end, &kind, &after);
        if (kind <= 0) return false;
        if (kind == 1) {
            if (depth == MAX_DEPTH) return false;
            stack[depth].name = t + 1;
            stack[depth++].len = name_len(t + 1, after);
        } else if (kind == 2) {
            depth--;
            const size_t n = name_len(t + 2, after);
            if (n != stack[depth].len || memcmp(t + 2, stack[depth].name, n)) return false;
        }
        p = after;
    }
    out->body_end = t;
    out->end = after;
    return true;
}

bool xml_parse(const char *text, size_t len, xml_node_t *root)
{
    int kind;
    const char *after;
    if (memchr(text, 0, len) || !element(text, text + len, root)) return false;
    next_tag(root->end, text + len, &kind, &after);
    return kind == 0;
}

bool xml_first(const xml_node_t *parent, xml_node_t *out) { return element(parent->body, parent->body_end, out); }
bool xml_next(const xml_node_t *parent, xml_node_t *n) { return element(n->end, parent->body_end, n); }

static const char *local(const char *name, size_t *n)
{
    const char *c = memchr(name, ':', *n);
    if (!c) return name;
    *n -= c + 1 - name;
    return c + 1;
}

bool xml_is(const xml_node_t *n, const char *want)
{
    size_t len = name_len(n->tag + 1, n->tag_end);
    const char *l = local(n->tag + 1, &len);
    return strlen(want) == len && !memcmp(l, want, len);
}

void xml_name(const xml_node_t *n, char *out, size_t size)
{
    size_t len = name_len(n->tag + 1, n->tag_end);
    const char *l = local(n->tag + 1, &len);
    if (len >= size) len = size - 1;
    memcpy(out, l, len);
    out[len] = 0;
}

bool xml_child(const xml_node_t *parent, const char *name, xml_node_t *out)
{
    const xml_node_t p = *parent; // out may be parent
    xml_node_t n;
    for (bool ok = xml_first(&p, &n); ok; ok = xml_next(&p, &n))
        if (xml_is(&n, name)) {
            *out = n;
            return true;
        }
    return false;
}

bool xml_path(const xml_node_t *parent, const char *path, xml_node_t *out)
{
    xml_node_t n = *parent;
    while (*path) {
        char name[64];
        const size_t len = strcspn(path, "/");
        if (len >= sizeof(name)) return false;
        memcpy(name, path, len);
        name[len] = 0;
        if (!xml_child(&n, name, &n)) return false;
        path += len + (path[len] == '/');
    }
    *out = n;
    return true;
}

static bool decode(const char *p, const char *end, char *out, size_t size)
{
    size_t o = 0;
    while (p < end) {
        if (o + 5 > size) return false; // room for one UTF-8 character and the terminator
        if (*p != '&') {
            out[o++] = *p++;
            continue;
        }
        const char *semi = memchr(p, ';', end - p);
        if (!semi || semi - p > 10) return false;
        const size_t n = semi - p - 1;
        const char *e = p + 1;
        if (n == 2 && !memcmp(e, "lt", 2)) out[o++] = '<';
        else if (n == 2 && !memcmp(e, "gt", 2)) out[o++] = '>';
        else if (n == 3 && !memcmp(e, "amp", 3)) out[o++] = '&';
        else if (n == 4 && !memcmp(e, "quot", 4)) out[o++] = '"';
        else if (n == 4 && !memcmp(e, "apos", 4)) out[o++] = '\'';
        else if (n >= 2 && *e == '#') {
            const unsigned long c = e[1] == 'x' ? strtoul(e + 2, NULL, 16) : strtoul(e + 1, NULL, 10);
            if (!c || c > 0x10FFFF) return false;
            if (c < 0x80) out[o++] = c;
            else if (c < 0x800) {
                out[o++] = 0xC0 | c >> 6;
                out[o++] = 0x80 | (c & 63);
            } else if (c < 0x10000) {
                out[o++] = 0xE0 | c >> 12;
                out[o++] = 0x80 | (c >> 6 & 63);
                out[o++] = 0x80 | (c & 63);
            } else {
                out[o++] = 0xF0 | c >> 18;
                out[o++] = 0x80 | (c >> 12 & 63);
                out[o++] = 0x80 | (c >> 6 & 63);
                out[o++] = 0x80 | (c & 63);
            }
        } else return false;
        p = semi + 1;
    }
    out[o] = 0;
    return true;
}

bool xml_text(const xml_node_t *n, char *out, size_t size)
{
    const char *a = n->body, *b = n->body_end;
    while (a < b && space(*a)) a++;
    while (b > a && space(b[-1])) b--;
    return decode(a, b, out, size);
}

bool xml_child_text(const xml_node_t *parent, const char *path, char *out, size_t size)
{
    xml_node_t n;
    return xml_path(parent, path, &n) && xml_text(&n, out, size);
}

// Calls back for each attribute until it returns true.
static bool attr(const xml_node_t *n, const char *name, bool whole, char *out, size_t size)
{
    const char *p = n->tag + 1, *end = n->tag_end - 1;
    p += name_len(p, end);
    while (p < end) {
        while (p < end && (space(*p) || *p == '/')) p++;
        size_t len = name_len(p, end);
        const char *k = p;
        p += len;
        while (p < end && space(*p)) p++;
        if (p >= end || *p != '=') return false;
        p++;
        while (p < end && space(*p)) p++;
        if (p >= end || (*p != '"' && *p != '\'')) return false;
        const char *v = p + 1, *e = memchr(v, *p, end - v);
        if (!e) return false;
        if (!whole) k = local(k, &len);
        if (len == strlen(name) && !memcmp(k, name, len)) return decode(v, e, out, size);
        p = e + 1;
    }
    return false;
}

bool xml_attr(const xml_node_t *n, const char *name, char *out, size_t size) { return attr(n, name, false, out, size); }

bool xml_namespace(const xml_node_t *n, const xml_node_t *const *anc, int count, char *out, size_t size)
{
    const char *name = n->tag + 1;
    const size_t len = name_len(name, n->tag_end);
    const char *c = memchr(name, ':', len);
    char key[48] = "xmlns";
    if (c) {
        if (c - name > 40) return false;
        snprintf(key, sizeof(key), "xmlns:%.*s", (int)(c - name), name);
    }
    if (attr(n, key, true, out, size)) return true;
    for (int i = 0; i < count; i++)
        if (attr(anc[i], key, true, out, size)) return true;
    return false;
}

// ---- output ----

static bool reserve(xml_out_t *o, size_t more)
{
    if (!o->ok) return false;
    if (o->len + more + 1 <= o->cap) return true;
    size_t cap = o->cap ? o->cap : 512;
    while (cap < o->len + more + 1) cap *= 2;
    char *d = GROW(o->data, cap);
    if (!d) return o->ok = false;
    o->data = d;
    o->cap = cap;
    return true;
}

void xml_out_init(xml_out_t *o, size_t initial)
{
    *o = (xml_out_t){.ok = true};
    if (reserve(o, initial)) o->data[0] = 0;
}

void xml_out_free(xml_out_t *o)
{
    free(o->data);
    *o = (xml_out_t){0};
}

void xml_raw(xml_out_t *o, const char *s)
{
    const size_t n = strlen(s);
    if (!reserve(o, n)) return;
    memcpy(o->data + o->len, s, n + 1);
    o->len += n;
}

void xml_printf(xml_out_t *o, const char *fmt, ...)
{
    for (int i = 0; i < 2; i++) {
        const size_t room = o->ok ? o->cap - o->len : 0;
        va_list a;
        va_start(a, fmt);
        const int n = vsnprintf(room ? o->data + o->len : NULL, room, fmt, a);
        va_end(a);
        if (n < 0 || !o->ok) return;
        if ((size_t)n < room) {
            o->len += n;
            return;
        }
        if (!reserve(o, n)) return;
    }
}

void xml_escaped(xml_out_t *o, const char *s)
{
    char b[2] = {0};
    for (; *s; s++) {
        switch (*s) {
        case '&': xml_raw(o, "&amp;"); break;
        case '<': xml_raw(o, "&lt;"); break;
        case '>': xml_raw(o, "&gt;"); break;
        case '"': xml_raw(o, "&quot;"); break;
        default:
            if ((unsigned char)*s < 0x20) break;
            b[0] = *s;
            xml_raw(o, b);
        }
    }
}

int64_t xml_parse_duration_ms(const char *s)
{
    if (*s++ != 'P' || !*s) return -1;
    int64_t ms = 0;
    bool time = false, any = false;
    while (*s) {
        if (*s == 'T' && !time) {
            time = true;
            s++;
            continue;
        }
        char *e;
        if (*s < '0' || *s > '9') return -1;
        const double v = strtod(s, &e);
        if (e == s || v > 1e8) return -1;
        double unit;
        if (!time) unit = *e == 'D' ? 86400e3 : *e == 'W' ? 604800e3 : 0;
        else unit = *e == 'H' ? 3600e3 : *e == 'M' ? 60e3 : *e == 'S' ? 1e3 : 0;
        if (unit == 0) return -1;
        ms += (int64_t)(v * unit);
        any = true;
        s = e + 1;
    }
    return any ? ms : -1;
}
