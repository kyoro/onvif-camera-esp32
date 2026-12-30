// SPDX-License-Identifier: Apache-2.0
#include "ws_scopes.h"

#include <string.h>
#include <strings.h>

static const char *word(const char **p, size_t *n)
{
    *p += strspn(*p, " \t\r\n");
    const char *w = *p;
    *n = strcspn(w, " \t\r\n");
    *p += *n;
    return *n ? w : NULL;
}

bool ws_types_match(const char *types)
{
    const char *w;
    size_t n;
    while ((w = word(&types, &n))) {
        const char *c = memchr(w, ':', n);
        if (c) {
            n -= c + 1 - w;
            w = c + 1;
        }
        if (!(n == 23 && !memcmp(w, "NetworkVideoTransmitter", 23)) && !(n == 6 && !memcmp(w, "Device", 6))) return false;
    }
    return true;
}

bool ws_scopes_match(const char *want, const char *have, const char *rule)
{
    const bool exact = strstr(rule, "strcmp0");
    if (rule[0] && !exact && !strstr(rule, "rfc2396")) return false; // uuid and ldap make no sense here
    const char *w, *h;
    size_t wn, hn;
    while ((w = word(&want, &wn))) {
        while (!exact && wn && w[wn - 1] == '/') wn--;
        bool found = false;
        const char *p = have;
        while (!found && (h = word(&p, &hn)))
            found = exact ? wn == hn && !memcmp(w, h, wn)
                          : hn >= wn && !strncasecmp(w, h, wn) && (hn == wn || h[wn] == '/'); // whole segments only
        if (!found) return false;
    }
    return true;
}
