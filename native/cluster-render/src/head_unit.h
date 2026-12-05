/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Robert Nisipeanu */
/* Whether this head unit refuses the services that touch the car's media,
 * GPU or cluster (cluster-render, waze-on-cluster's capture), by the
 * bootloader's hwvariant= on the kernel command line: the rule of
 * waze-on-cluster's patch/head_unit.js, which its patchers and patchd
 * follow; both run the cases in test/head_unit_cases.jsonl. WOC_CMDLINE
 * points it elsewhere for tests.
 *
 * And whether the head-unit software lacks vsomeip 3 (libvsomeip3.so.3 in
 * /usr/lib or /lib; 2019 software has only vsomeip 2), which every service
 * of ours that reaches the cluster loads: cluster-render-idrive7 and
 * waze-on-cluster's woc-aa-relays link it, and cluster-render-idrive8
 * loads it through RAMSES 27's libvsomeip.so.2, a shim over it. iDrive 7
 * and iDrive 8 software have it in /usr/lib (VERIFIED in their root
 * filesystems: 3.1.34 and 3.1.37). cluster-render's launcher checks it
 * once the generation is known, waze-on-cluster at its start, and
 * head_unit.js for its patchers and patchd. WOC_VSOMEIP3 (the library's
 * path) points it elsewhere for tests. */
#ifndef CLD_HEAD_UNIT_H
#define CLD_HEAD_UNIT_H

#include <string>

namespace cld {

/* Why our services must stay inert on this head unit; "" where they run. */
std::string head_unit_refused();

/* Why the cluster services cannot run on this head-unit software; "" when
 * it has libvsomeip3.so.3. */
std::string head_unit_vsomeip3_refused();

/* The rule on the command line's text; null: unreadable. */
std::string head_unit_rule(const std::string *cmdline);

}  // namespace cld

#endif
