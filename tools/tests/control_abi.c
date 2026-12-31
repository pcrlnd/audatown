// SPDX-License-Identifier: GPL-3.0-only
// Build independently with cl /std:c11 /W4 /WX /I src/controlbridge tools/tests/control_abi.c
#include "ac_abi_01.h"
#include <stdio.h>
#include <string.h>

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "Line %d: %s\n", __LINE__, #test); return 1; } } while (0)

static AcCode AC_CALL post(void* h, uint64_t id, const uint8_t* src, uint32_t bytes)
{
    return h && id && src && bytes ? AC_OK : AC_INVALID;
}

static AcCode AC_CALL next(void* h, uint64_t* id, uint8_t* dst, uint32_t cap, uint32_t* bytes)
{
    return h && id && dst && cap && bytes ? AC_EMPTY : AC_INVALID;
}

static AcCode AC_CALL clockNext(void* h, AcClock01* dst, uint32_t cap)
{
    return h && dst && cap >= sizeof(*dst) ? AC_EMPTY : AC_INVALID;
}

int main(void)
{
    struct FutureHost { AcHost01 table; uint64_t tail; };
    struct FutureResult { AcBridge01 table; uint64_t tail; };
    int context = 1;
    struct FutureHost host = {{sizeof(host), AC_ABI_MAJOR, AC_ABI_MINOR,
                               AC_CAP_SERVICES | (UINT64_C(1) << 63), 7, &context, post, next, NULL}, 42};
    struct FutureResult result = {{sizeof(result), AC_ABI_MAJOR, AC_ABI_MINOR, NULL, NULL, NULL}, 17};
    AcHost01* h = &host.table;
    AcBridge01* b = &result.table;
    CHECK(strcmp(AC_ENTRY, "ac_bridge_open_0") == 0);
    CHECK(ac_validate_open_01(h, b) == AC_OK && host.tail == 42 && result.tail == 17);
    CHECK(ac_validate_open_01(NULL, b) == AC_INVALID);
    CHECK(ac_validate_open_01(h, NULL) == AC_INVALID);
    for (uint32_t n = 0; n < sizeof(*h); ++n) {
        h->size = n;
        CHECK(ac_validate_open_01(h, b) == AC_INVALID);
    }
    h->size = sizeof(*h);
    for (uint32_t n = 0; n < sizeof(*b); ++n) {
        b->size = n;
        CHECK(ac_validate_open_01(h, b) == AC_INVALID);
    }
    b->size = sizeof(*b);
    ++h->minor;
    CHECK(ac_validate_open_01(h, b) == AC_VERSION);
    --h->minor;
    ++b->major;
    CHECK(ac_validate_open_01(h, b) == AC_VERSION);
    --b->major;
    h->session_id = 0;
    CHECK(ac_validate_open_01(h, b) == AC_INVALID);
    h->session_id = 7;
    h->capabilities = AC_CAP_SERVICES | AC_CAP_CLOCK;
    CHECK(ac_validate_open_01(h, b) == AC_INVALID);
    h->clock_next = clockNext;
    for (uint64_t mask = 0; mask < 32; ++mask) {
        h->capabilities = mask;
        const int valid = (mask & AC_CAP_SERVICES) && (!(mask & AC_CAP_OUTPUT) || (mask & AC_CAP_CLOCK));
        CHECK(ac_validate_open_01(h, b) == (valid ? AC_OK : AC_UNSUPPORTED));
    }
    h->post = NULL;
    CHECK(ac_validate_open_01(h, b) == AC_INVALID);
    puts("Control ABI 0.1 checks passed");
    return 0;
}
