// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
/* The HMI's InputRelayManager as aapd uses it (PATCH.md "Input after a
 * restart"): the service, aapd's relay UUIDs, and the payloads of
 * destroyInputRelay, CommonAPI SOME/IP serialization (big-endian). */
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace aa_relays {

/* de.bmw.infotainment.hmi.inputrelay.InputRelayManager:v1_1,
 * InputRelayManagerInst1. */
const uint16_t kService = 0xfcae;
const uint16_t kInstance = 0x0080;
const uint8_t kMajor = 1;
const uint16_t kDestroyInputRelay = 0x0002;

/* aapd's relays: touch and the controller (foreground), the steering
 * wheel's push-to-talk (background). */
const char *const kUuids[] = {"bfc59d48-ef3d-4a2f-bb02-6c84fd2bca29", "23c567a0-3d4d-4751-9823-2062a8f211db"};

/* InputRelayError */
const uint32_t kOk = 0;
const uint32_t kNotFound = 4;

/* A CommonAPI string: its byte length (with the BOM and the NUL), the UTF-8
 * BOM, the bytes, a NUL. */
inline std::vector<uint8_t> string_arg(const std::string &s)
{
    const uint32_t n = uint32_t(s.size() + 4);
    std::vector<uint8_t> b{uint8_t(n >> 24), uint8_t(n >> 16), uint8_t(n >> 8), uint8_t(n), 0xef, 0xbb, 0xbf};
    b.insert(b.end(), s.begin(), s.end());
    b.push_back(0);
    return b;
}

/* destroyInputRelay's reply: InputRelayError, a UInt32. false for any
 * other length. */
inline bool reply_error(const uint8_t *p, size_t n, uint32_t *error)
{
    if (n != 4) return false;
    *error = uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
    return true;
}

/* Whether the relay is gone: destroyed now, or there was none. */
inline bool freed(uint32_t error) { return error == kOk || error == kNotFound; }

}  // namespace aa_relays
