// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
/* Host test for woc-aa-relays' payloads (aa_relays.h): the UUID as a
 * CommonAPI string, byte for byte as the HMI accepted it, and the reply's
 * InputRelayError. */
#include <cstdio>
#include <string>

#include "../src/aa_relays.h"

static int failures;
static void ok(const char *name, bool cond)
{
    std::printf("%-4s %s\n", cond ? "ok" : "FAIL", name);
    if (!cond) failures++;
}

static std::string hex(const std::vector<uint8_t> &b)
{
    std::string s;
    char h[3];
    for (uint8_t c : b) {
        std::snprintf(h, sizeof h, "%02x", c);
        s += h;
    }
    return s;
}

int main()
{
    ok("the foreground relay's UUID as a CommonAPI string",
       hex(aa_relays::string_arg(aa_relays::kUuids[0])) ==
           "00000028efbbbf62666335396434382d656633642d346132662d626230322d36633834666432626361323900");
    ok("the background relay's UUID as a CommonAPI string",
       hex(aa_relays::string_arg(aa_relays::kUuids[1])) ==
           "00000028efbbbf32336335363761302d336434642d343735312d393832332d32303632613866323131646200");

    uint32_t e = 99;
    const uint8_t destroyed[] = {0, 0, 0, 0}, none[] = {0, 0, 0, 4}, other[] = {0, 0, 0, 2};
    ok("reply 00000000: destroyed", aa_relays::reply_error(destroyed, 4, &e) && e == 0 && aa_relays::freed(e));
    ok("reply 00000004: no relay, freed", aa_relays::reply_error(none, 4, &e) && e == 4 && aa_relays::freed(e));
    ok("reply 00000002: not freed", aa_relays::reply_error(other, 4, &e) && e == 2 && !aa_relays::freed(e));
    ok("a reply shorter than a UInt32 is no reply", !aa_relays::reply_error(none, 3, &e));
    ok("a reply longer than a UInt32 is no reply", !aa_relays::reply_error(none, 5, &e));

    std::printf("%s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
