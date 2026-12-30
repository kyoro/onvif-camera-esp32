// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdbool.h>
// Empty means anything. Types are compared by local name.
bool ws_types_match(const char *types);
// Every wanted scope must match one of ours by the given rule (default: RFC 2396 segments).
bool ws_scopes_match(const char *want, const char *have, const char *rule);
