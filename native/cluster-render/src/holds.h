/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Robert Nisipeanu */
/* The rules the service adds to iDrive 7's targets: the guide hold's
 * settings, the HUD's and the panel's fallback.
 *
 * The guide hold's settings (cluster-render.conf "guide hold", iDrive 7):
 * unless guide_hold = 0, a hold (slots.h) that follows the map while the
 * box is mapped in its slot, appended to the targets: one in 0x105 or
 * 0x103, whichever the slot table reports the box in (guide_slots = auto),
 * or one per slot of guide_slots. */
#ifndef CRS_HOLDS_H
#define CRS_HOLDS_H

#include <stdint.h>
#include <string>
#include <vector>

#include "slots.h"

namespace crs {

/* The settings as written. */
struct HoldSettings {
    std::string hold, slots, scene_id, content_class, take_over;   /* guide_hold, guide_slots, ... */
};

/* Appends a hold per slot of slots unless hold is 0; hold other than 0 or 1
 * counts as 1, with *warn saying so. slots: auto, one hold guide_auto with
 * scene_id whose slot is 0x105 or 0x103 (TargetSpec::table_slots),
 * neither another target's; or hex slot ids 0x1-0xfff, separated by commas
 * or spaces, each once and no other target's. Scene ids from scene_id up,
 * one per slot, each in allowed and no other target's.
 * take_over: the hex content ids the holds' take-overs may unmap, at least
 * one, separated the same way, never 0x01000314 (the seat-belt-warning
 * panel). Anything else adds no hold: false, with *warn naming it, and
 * targets left as they were. */
bool load_holds(const HoldSettings &cfg, const std::vector<uint64_t> &allowed, std::vector<TargetSpec> *targets,
                std::string *warn);

/* The HUD's slot and scene on iDrive 7 (README.md "The HUD"); the F Series
 * HUD's slot (seen on a 1 Series F40, which lists 0x323 too), its size and
 * its pop-up slots. The KOMBI has two sets of HUD slots, HUD_High3's
 * (0x3[0-3]x, 0x323 the BRM pop-up the hud target takes) and HUD_Mid1.5's
 * (0x35x-0x37x, 0x373 its BRM pop-up), and lists both; the head unit's HMI
 * maps into one or the other (getSlotId: HUD mid 0x373 / 0x371 / 0x372, HUD
 * high 0x323 / 0x321 / 0x322). */
const uint64_t kHudSlot = 0x323, kHudOldSlot = 0x373, kHudScene = 0x01000400;
const uint32_t kHudWidth = 800, kHudHeight = 480, kHudOldWidth = 480, kHudOldHeight = 240;
const std::vector<uint64_t> kHudYieldSlots = {0x321, 0x322};
const std::vector<uint64_t> kHudOldYieldSlots = {0x371, 0x372};

/* hud_slot = auto (README.md "The HUD"): the hud target t gets kHudSlot and,
 * while it has the standard kHudWidth x kHudHeight and gives way to
 * kHudYieldSlots, the F Series HUD's slot kHudOldSlot as its alternate
 * slot (slots.h "Alternate slot"), at kHudOldWidth x kHudOldHeight giving
 * way to kHudOldYieldSlots. A size or yield slots of the owner's (the local
 * conf) leave it without one, as before auto. */
void hud_auto(TargetSpec *t);

/* The iDrive 7 HUD's rules for t, the hud target: only slot kHudSlot or
 * kHudOldSlot with scene kHudScene, never
 * taking a slot from the stock HMI; then its layers write from the HUD's
 * share of the budget. False,
 * with *why, for any other slot or a take-over: the HUD is left out. */
bool hud_rules(TargetSpec *t, std::string *why);

/* The panel target t's rules (README.md "Scene ids"): its fallback scene
 * id, as written (panel_fallback_scene_id), a number in allowed, becomes
 * t's fallback unless it is t's own id or empty.
 * False, with *err, for any other fallback: the service does not start. */
bool fallback_rules(TargetSpec *t, const std::string &fallback, const std::vector<uint64_t> &allowed,
                    std::string *err);

}  // namespace crs

#endif
