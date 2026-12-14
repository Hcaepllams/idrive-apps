/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 IterioDev */
/* Host test for the settings (settings.h, config.h): the shipped
 * cluster-render.conf loads with every key known; instances on by default
 * on iDrive 7 and off on iDrive 8, as shipped too; the HUD's slot auto as
 * shipped and by default (0x323, the F Series HUD's 0x373 its alternate),
 * a slot, a size or yield slots set in the local conf: as before auto, no
 * alternate; the map giving way to 0x111 as shipped and by default, to
 * nothing with map_yield_slots empty; id8_<name>_<field> taken
 * for any target name and each generation-8 field, every other unknown key
 * still refused, and by a Config without the family (waze-on-cluster's)
 * too; key += adding each entry once; a target declared by its keys alone
 * loaded on iDrive 8. Drop-ins, on files it writes: a widget target added;
 * read in the order of their paths, across patterns, a file matched twice
 * once, a skipped one not stopping the next, the earlier of two with one
 * content kept; drop_ins empty reading none; and every bad one skipped
 * whole with why, the settings as before it: an unknown key or line, a
 * missing scene id, a content or scene id another target's, a scene id not
 * allowed, a list set rather than added to, another key or another
 * target's key set, a target already listed, a category other than the
 * widget one, a content outside the dynamic widgets or the head unit's
 * own, a scene id not ours, more than kMaxDropInTargets targets from
 * drop-ins, a symlink, writable by the group or others, another owner. A
 * widget's picture: read; a device, a pipe, a missing, empty or too large
 * file refused; a symlink to one followed.
 *
 *   settings_test   (from cluster-render's folder) */
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "../src/settings.h"

using namespace crs;

static int failures;

static void ok(const char *name, bool cond)
{
    std::printf("%-4s %s\n", cond ? "ok" : "FAIL", name);
    if (!cond) failures++;
}

static std::string dir;

/* The service's settings before the drop-ins, drop_ins this test's
 * folders: b's pattern first. */
static cld::Config base()
{
    cld::Config c;
    define_keys(&c);
    std::string err;
    c.set_pair("drop_ins = " + dir + "/b/*.conf " + dir + "/a/*.conf", &err);
    return c;
}

static void clear()
{
    const int r = std::system(("rm -f " + dir + "/a/* " + dir + "/b/*").c_str());
    (void)r;
}

static void put(const std::string &name, const std::string &text, mode_t mode = 0644)
{
    std::ofstream(dir + "/" + name) << text;
    chmod((dir + "/" + name).c_str(), mode);
}

static std::vector<std::string> read_drop_ins(cld::Config *c, uid_t owner = getuid())
{
    std::vector<std::string> report;
    load_drop_ins(c, owner, &report);
    return report;
}

static bool starts(const std::string &s, const std::string &with) { return s.compare(0, with.size(), with) == 0; }

/* A widget target as a tool ships it (cluster-render.conf's example). */
static std::string widget(const std::string &name = "mywidget", const std::string &content = "43204020",
                          const std::string &scene = "0x4d4755000020")
{
    const std::string k = "id8_" + name + "_";
    return "# " + name + "\n"
           "id8_targets += " + name + "\n"
           "id8_scene_ids_allowed += " + scene + "\n" +
           k + "category = 43100301\n" + k + "content = " + content + "\n" + k + "scene_id = " + scene + "\n" +
           k + "size = 2240x896\n" + k + "linger_ms = 3000\n" + k + "description = My widget\n" + k +
           "order = 60\n" + k + "focus = 0\n";
}

static std::string without(std::string text, const std::string &line)
{
    const size_t at = text.find(line);
    if (at != std::string::npos)
        text.erase(at, text.find('\n', at) + 1 - at);
    return text;
}

/* text as the only drop-in: skipped, why naming want, the settings as
 * before it. */
static bool skipped(const std::string &text, const std::string &want, mode_t mode = 0644, uid_t owner = getuid())
{
    clear();
    put("a/50-test.conf", text, mode);
    cld::Config c = base();
    const std::map<std::string, std::string> before = c.values();
    const std::vector<std::string> report = read_drop_ins(&c, owner);
    const bool r = report.size() == 1 && starts(report[0], "skipped " + dir + "/a/50-test.conf: ") &&
                   report[0].find(want) != std::string::npos && c.values() == before;
    for (size_t i = 0; !r && i < report.size(); i++)
        std::printf("     %s\n", report[i].c_str());
    return r;
}

static size_t entries_count(const std::string &list)
{
    size_t n = 0;
    std::stringstream ss(list);
    for (std::string e; std::getline(ss, e, ',');)
        n += !e.empty();
    return n;
}

static bool refused(cld::Config *c, const std::string &pair)
{
    std::string err;
    return !c->set_pair(pair, &err) && starts(err, "unknown setting ");
}

int main()
{
    char tmpl[] = "/tmp/settings_test.XXXXXX";
    if (!mkdtemp(tmpl))
        return 1;
    dir = tmpl;
    mkdir((dir + "/a").c_str(), 0755);
    mkdir((dir + "/b").c_str(), 0755);
    std::string err;

    {
        cld::Config c;
        define_keys(&c);
        ok("the shipped cluster-render.conf loads", c.load("cluster-render.conf", &err));
        GovernorConfig budget;
        ok("the shipped upload budget", load_budget(c, &budget, &err) && budget.max_bps == 5500 * 1024 &&
           budget.floor_bps == 2000 * 1024 && budget.step_bps == 500 * 1024);
        ok("drop_ins as shipped",
           c.str("drop_ins") == "/var/opt/cluster-render/conf.d/*.conf /var/opt/*/current/cluster-render.d/*.conf");
        ok("instances as shipped: on on iDrive 7, off on iDrive 8",
           c.num("instancing") == 1 && c.num("id8_instancing") == 0);
    }

    {
        const std::string path = dir + "/main.conf";
        put("main.conf", "local_conf = " + dir + "/local.conf\nupload_kb_per_s = 0x1000 # ceiling\n");
        put("local.conf", "upload_floor_kb_per_s = 0\nupload_step_kb_per_s = 0100\n");
        cld::Config c = base();
        bool user_set = false;
        GovernorConfig b;
        ok("local step and zero floor keep the remembered ceiling eligible",
           load_option(&c, true, path, &user_set, &err) && !user_set && load_budget(c, &b, &err) &&
               b.max_bps == 4096 * 1024 && b.floor_bps == 0 && b.step_bps == 64 * 1024);
        put("local.conf", "upload_kb_per_s = 0x1000\n");
        ok("a local cap overrides the remembered ceiling even if it matches the main file",
           load_option(&c, true, path, &user_set, &err) && user_set && load_budget(c, &b, &err) &&
               b.max_bps == 4096 * 1024);
        put("local.conf", "upload_floor_kb_per_s = 2000\n");
        ok("a later main cap uses memory again", load_option(&c, true, path, &user_set, &err) && !user_set);
        ok("-s with spaces overrides memory and clamps the floor to the cap",
           load_option(&c, false, " upload_kb_per_s = 1500 ", &user_set, &err) && user_set &&
               load_budget(c, &b, &err) && b.max_bps == 1500 * 1024 && b.floor_bps == b.max_bps);
        ok("-s can explicitly disable the limit",
           load_option(&c, false, "upload_kb_per_s=0", &user_set, &err) && load_budget(c, &b, &err) &&
               b.max_bps == 0 && b.floor_bps == 0);
        put("local.conf", "upload_kb_per_s = O8000\n");
        ok("a malformed local cap fails unless a later override supplies a valid cap",
           load_option(&c, true, path, &user_set, &err) && !load_budget(c, &b, &err) &&
               load_option(&c, false, "upload_kb_per_s=5500", &user_set, &err) && load_budget(c, &b, &err) &&
               b.max_bps == 5500 * 1024);
    }
    {
        for (const std::string pair : {"upload_kb_per_s=", "upload_kb_per_s=8,000", "upload_kb_per_s=08000",
                                       "upload_kb_per_s=5500k", "upload_kb_per_s=-1", "upload_kb_per_s=1048577",
                                       "upload_step_kb_per_s=0", "upload_step_kb_per_s=500k",
                                       "upload_step_kb_per_s=18014398509481984", "upload_floor_kb_per_s=-1",
                                       "upload_floor_kb_per_s=abc", "upload_floor_kb_per_s=999999999999999999999"}) {
            cld::Config c = base();
            GovernorConfig b;
            bool user_set = false;
            const std::string key = pair.substr(0, pair.find('='));
            std::istringstream in(pair);
            ok(("config rejects " + pair).c_str(), c.load(in, "test", &err) && !load_budget(c, &b, &err) &&
                                                      starts(err, key));
            c = base();
            ok(("-s rejects " + pair).c_str(), load_option(&c, false, pair, &user_set, &err) &&
                                                   !load_budget(c, &b, &err) && starts(err, key));
        }
    }

    {
        /* The iDrive 7 hud target with the shipped conf (or the defaults)
         * and pairs over it, as from the local conf. */
        const auto hud = [&err](bool shipped_conf, const std::vector<std::string> &pairs, TargetSpec *out) {
            cld::Config c;
            define_keys(&c);
            if (shipped_conf && !c.load("cluster-render.conf", &err))
                return false;
            for (const std::string &p : pairs)
                if (!c.set_pair(p, &err))
                    return false;
            std::vector<TargetSpec> t;
            if (!load_targets(c, 7, &t, &err))
                return false;
            for (const TargetSpec &s : t)
                if (s.name == "hud") {
                    *out = s;
                    return true;
                }
            return false;
        };
        const std::vector<uint64_t> standard_yield = {0x321, 0x322}, f_yield = {0x371, 0x372};
        TargetSpec h;
        ok("hud_slot = auto as shipped: 0x323 at 800x480 giving way to 0x321,0x322, the F Series HUD's 0x373 at 480x240 "
           "giving way to 0x371,0x372 its alternate",
           hud(true, {}, &h) && h.slot == 0x323 && h.width == 800 && h.height == 480 && h.yield_slots == standard_yield &&
               h.alt_slot == 0x373 && h.alt_width == 480 && h.alt_height == 240 && h.alt_yield_slots == f_yield);
        h = TargetSpec();
        ok("hud_slot = auto by default as well", hud(false, {}, &h) && h.slot == 0x323 && h.alt_slot == 0x373);
        h = TargetSpec();
        ok("the F Series HUD's three lines in the local conf: taken as they are, no alternate",
           hud(true, {"hud_slot = 0x373", "hud_size = 480x240", "hud_yield_slots = 0x371,0x372"}, &h) &&
               h.slot == 0x373 && h.width == 480 && h.height == 240 && h.yield_slots == f_yield && !h.alt_slot);
        h = TargetSpec();
        ok("hud_slot = 0x323 in the local conf: the standard HUD, no alternate",
           hud(true, {"hud_slot = 0x323"}, &h) && h.slot == 0x323 && h.width == 800 && !h.alt_slot);
        h = TargetSpec();
        ok("a hud_size of its own in the local conf: 0x323 at that size, no alternate, as before auto",
           hud(true, {"hud_size = 640x320"}, &h) && h.slot == 0x323 && h.width == 640 && !h.alt_slot);
        h = TargetSpec();
        ok("hud_yield_slots of its own in the local conf: 0x323, no alternate, as before auto",
           hud(true, {"hud_yield_slots = 0x322"}, &h) && h.slot == 0x323 &&
               h.yield_slots == (std::vector<uint64_t>{0x322}) && !h.alt_slot);
    }

    {
        /* The iDrive 7 map target's yield slots: the assisted driving view's
         * 0x111 as shipped and by default, none when the local conf empties
         * them. */
        const auto map = [&err](bool shipped_conf, const std::vector<std::string> &pairs, TargetSpec *out) {
            cld::Config c;
            define_keys(&c);
            if (shipped_conf && !c.load("cluster-render.conf", &err))
                return false;
            for (const std::string &p : pairs)
                if (!c.set_pair(p, &err))
                    return false;
            std::vector<TargetSpec> t;
            if (!load_targets(c, 7, &t, &err))
                return false;
            for (const TargetSpec &s : t)
                if (s.name == "map") {
                    *out = s;
                    return true;
                }
            return false;
        };
        const std::vector<uint64_t> adv = {0x111};
        TargetSpec m;
        ok("map_yield_slots as shipped: 0x111, 1500 ms",
           map(true, {}, &m) && m.slot == 0x100 && m.yield_slots == adv && m.yield_ms == 1500);
        m = TargetSpec();
        ok("map_yield_slots by default: 0x111", map(false, {}, &m) && m.yield_slots == adv);
        m = TargetSpec();
        ok("map_yield_slots = (empty) in the local conf: no yield slots",
           map(true, {"map_yield_slots ="}, &m) && m.yield_slots.empty());
    }

    {
        cld::Config c;
        define_keys(&c);
        ok("instances by default: on on iDrive 7, off on iDrive 8",
           c.num("instancing") == 1 && c.num("id8_instancing") == 0);
        ok("instancing = 0 taken", c.set_pair("instancing = 0", &err) && c.num("instancing") == 0);
    }

    {
        cld::Config c;
        define_keys(&c);
        bool all = true;
        for (const char *f : {"category", "content", "scene_id", "size", "linger_ms", "description", "order",
                              "preview", "background_id", "layouts", "focus"})
            all = all && c.set_pair(std::string("id8_mine2_") + f + " = 1", &err) &&
                  c.str((std::string("id8_mine2_") + f).c_str()) == "1";
        ok("id8_<name>_<field>: every generation-8 field taken for a new name", all);
        ok("id8_<name>_<field>: unset, empty", !c.has("id8_other_size") && c.str("id8_other_order").empty());
        ok("unknown field refused", refused(&c, "id8_mine_colour = red"));
        ok("upper case name refused", refused(&c, "id8_Mine_size = 64x64"));
        ok("name with _ refused", refused(&c, "id8_my_widget_size = 64x64"));
        ok("empty name refused", refused(&c, "id8__size = 64x64") && refused(&c, "id8_size = 64x64"));
        ok("guard_path, which nothing reads, accepted", !refused(&c, "guard_path = /tmp/g.txt") &&
                                                           !refused(&c, "guard_path ="));
        ok("other prefixes refused", refused(&c, "id7_mine_size = 64x64") && refused(&c, "mine_size = 64x64") &&
                                         refused(&c, "foo = 1") && refused(&c, "foo += 1"));
        cld::Config plain;
        ok("a Config without the family refuses them", refused(&plain, "id8_mine_size = 64x64"));
    }

    {
        cld::Config c;
        define_keys(&c);
        ok("+= appends each entry once",
           c.set_pair("id8_targets += mine, widget,mine", &err) && c.str("id8_targets") == "map,hud,guide,widget,popup,mine");
        ok("+= to an empty value", c.set_pair("id8_mine_layouts+=1", &err) && c.str("id8_mine_layouts") == "1");
        ok("= still replaces", c.set_pair("id8_targets = popup", &err) && c.str("id8_targets") == "popup");
    }

    {
        cld::Config c;
        define_keys(&c);
        for (const char *p : {"id8_targets += mine", "id8_scene_ids_allowed += 0x4d4755000020", "id8_mine_category = 43100301",
                              "id8_mine_content = 43204020", "id8_mine_scene_id = 0x4d4755000020", "id8_mine_size = 2240x896",
                              "id8_mine_linger_ms = 2000"})
            c.set_pair(p, &err);
        std::vector<TargetSpec> t;
        const bool loaded = load_targets(c, 8, &t, &err);
        ok("a target by its keys alone loads on iDrive 8",
           loaded && t.size() == 6 && t[5].name == "mine" && t[5].slot == 43100301 && t[5].content == 43204020 &&
               t[5].scene_id == 0x4d4755000020ull && t[5].width == 2240 && t[5].height == 896 && t[5].linger_ms == 2000);
        ok("only the shipped pop-up asks for static focus",
           loaded && t.size() == 6 && !t[3].static_focus && t[4].static_focus && !t[5].static_focus);
        cld::Config d;
        define_keys(&d);
        d.set_pair("id8_targets += mine", &err);
        t.clear();
        ok("a new target with no keys refused", !load_targets(d, 8, &t, &err) && err.find("must be set") != std::string::npos);
    }

    {
        clear();
        put("a/50-mywidget.conf", widget());
        cld::Config c = base();
        const std::vector<std::string> report = read_drop_ins(&c);
        std::vector<TargetSpec> t;
        ok("a drop-in adds a widget target",
           report.size() == 1 && report[0] == "loaded " + dir + "/a/50-mywidget.conf" &&
               c.str("id8_targets") == "map,hud,guide,widget,popup,mywidget" && load_targets(c, 8, &t, &err) &&
               t.size() == 6 && t[5].name == "mywidget" && t[5].content == 43204020 &&
               c.str("id8_mywidget_description") == "My widget" && c.str("id8_widget_description") == "Cluster renderer");
    }

    {
        clear();
        put("b/05-z.conf", widget("z", "43204022", "0x4d4755000022"));
        put("a/20-y.conf", widget("y", "43204021", "0x4d4755000021"));
        put("a/10-x.conf", widget("x", "43204020", "0x4d4755000020"));
        put("a/15-bad.conf", "fps = 10\n");
        cld::Config c = base();
        const std::vector<std::string> report = read_drop_ins(&c);
        ok("in the order of their paths, across patterns; a skipped one does not stop the next",
           report.size() == 4 && report[0] == "loaded " + dir + "/a/10-x.conf" && starts(report[1], "skipped " + dir + "/a/15-bad.conf") &&
               report[2] == "loaded " + dir + "/a/20-y.conf" && report[3] == "loaded " + dir + "/b/05-z.conf" &&
               c.str("id8_targets") == "map,hud,guide,widget,popup,x,y,z");
    }

    {
        clear();
        put("a/10-x.conf", widget("x", "43204020", "0x4d4755000020"));
        put("a/20-y.conf", widget("y", "43204020", "0x4d4755000021"));
        cld::Config c = base();
        const std::vector<std::string> report = read_drop_ins(&c);
        ok("two with one content: the earlier kept",
           report.size() == 2 && starts(report[0], "loaded ") && starts(report[1], "skipped ") &&
               report[1].find("its content is target x's") != std::string::npos &&
               c.str("id8_targets") == "map,hud,guide,widget,popup,x" && !c.has("id8_y_content"));
    }

    {
        clear();
        put("a/10-x.conf", widget("x"));
        cld::Config c = base();
        c.set_pair("drop_ins = " + dir + "/a/*.conf " + dir + "/a/10-*", &err);
        ok("a file matched twice read once", read_drop_ins(&c).size() == 1);
        cld::Config none = base();
        none.set_pair("drop_ins =", &err);
        const std::map<std::string, std::string> before = none.values();
        ok("drop_ins empty: none read", read_drop_ins(&none).empty() && none.values() == before);
    }

    const std::string w = widget();
    ok("unknown key: skipped", skipped(w + "id8_mywidget_colour = red\n", "50-test.conf:12: unknown setting id8_mywidget_colour"));
    ok("a line that is no setting: skipped", skipped(w + "mywidget\n", "expected key=value"));
    ok("missing scene id: skipped",
       skipped(without(w, "id8_mywidget_scene_id"), "id8_mywidget_scene_id must be set"));
    ok("another target's content: skipped",
       skipped(widget("mywidget", "43204001"), "target mywidget: its content is target widget's"));
    ok("another target's scene id: skipped",
       skipped(widget("mywidget", "43204020", "0x4d4755000001"), "target mywidget: its scene id is target widget's"));
    ok("scene id not allowed: skipped",
       skipped(without(w, "id8_scene_ids_allowed"), "scene id 0x4d4755000020 is not in id8_scene_ids_allowed"));
    ok("id8_targets set, not added to: skipped",
       skipped(w + "id8_targets = mywidget\n", "id8_targets set: a drop-in only adds to it (+=)"));
    ok("id8_scene_ids_allowed set: skipped",
       skipped(w + "id8_scene_ids_allowed = 0x4d4755000020\n", "id8_scene_ids_allowed set"));
    ok("another key: skipped", skipped(w + "fps = 10\n", "fps set: a drop-in sets only the id8_ keys of the targets it adds"));
    ok("another target's key: skipped", skipped(w + "id8_widget_order = 1\n", "id8_widget_order set"));
    ok("a shipped target added again, its key set: skipped",
       skipped("id8_targets += widget\nid8_widget_focus = 1\n", "id8_widget_focus set"));
    ok("writable by the group: skipped", skipped(w, "writable by its group or others", 0664));
    ok("writable by others: skipped", skipped(w, "writable by its group or others", 0646));
    ok("another owner: skipped", skipped(w, "not owned by uid " + std::to_string((unsigned long)getuid() + 1), 0644,
                                         getuid() + 1));
    ok("a shipped target listed again with =, its keys set: skipped",
       skipped("id8_targets = map,hud,guide,widget,popup,map\nid8_map_content = 43204020\n", "target map: a target already"));
    ok("a new target listed twice with =: skipped",
       skipped(w + "id8_targets = map,hud,guide,widget,popup,mywidget,mywidget\n", "target mywidget: a target already"));
    ok("a category other than the widget one: skipped",
       skipped(w + "id8_mywidget_category = 43100201\n", "target mywidget: its category is not the widget category"));
    ok("a content below the dynamic widgets: skipped",
       skipped(widget("mywidget", "43200501"), "target mywidget: its content is not a dynamic widget's"));
    ok("a content above the dynamic widgets: skipped",
       skipped(widget("mywidget", "43205001"), "target mywidget: its content is not a dynamic widget's"));
    ok("the head unit's own content: skipped",
       skipped(widget("mywidget", "43202120"), "target mywidget: its content is not a dynamic widget's") &&
           skipped(widget("mywidget", "43202020"), "its content is not a dynamic widget's"));
    ok("a scene id not ours: skipped",
       skipped(widget("mywidget", "43204020", "0x010004f0"), "id8_scene_ids_allowed: 0x010004f0 is not a scene id of ours"));
    ok("an allowed scene id not ours, with no target: skipped",
       skipped("id8_scene_ids_allowed += 0x4d4755000030, 0x01000400\n", "0x01000400 is not a scene id of ours"));
    {
        clear();
        for (int i = 0; i <= (int)kMaxDropInTargets; i++)
            put("a/" + std::to_string(10 + i) + "-w.conf",
                widget("w" + std::to_string(i), std::to_string(43204100 + i), "0x4d47550002" + std::to_string(10 + i)));
        cld::Config c = base();
        const std::vector<std::string> report = read_drop_ins(&c);
        size_t loaded = 0;
        for (const std::string &r : report)
            loaded += starts(r, "loaded ");
        ok("at most kMaxDropInTargets targets from drop-ins, the next skipped",
           report.size() == kMaxDropInTargets + 1 && loaded == kMaxDropInTargets &&
               report.back().find("more than " + std::to_string(kMaxDropInTargets) + " targets from drop-ins") !=
                   std::string::npos &&
               entries_count(c.str("id8_targets")) == 5 + kMaxDropInTargets);
    }
    {
        std::vector<char> png;
        std::string why;
        put("p.png", "\x89PNG");
        ok("a picture read", read_preview(dir + "/p.png", &png, &why) && png.size() == 4);
        put("big.png", std::string(kMaxPreview + 1, 'x'));
        why.clear();
        ok("a picture too large refused", !read_preview(dir + "/big.png", &png, &why) && why.find("larger than") == 0 && png.empty());
        why.clear();
        ok("a device refused", !read_preview("/dev/zero", &png, &why) && why == "not a regular file");
        why.clear();
        const bool fifo = mkfifo((dir + "/fifo").c_str(), 0600) == 0;
        ok("a pipe refused without blocking", fifo && !read_preview(dir + "/fifo", &png, &why) && why == "not a regular file");
        why.clear();
        ok("a missing picture refused", !read_preview(dir + "/none.png", &png, &why) && !why.empty());
        why.clear();
        put("empty.png", "");
        ok("an empty picture refused", !read_preview(dir + "/empty.png", &png, &why) && why == "empty");
        why.clear();
        const int r = symlink((dir + "/p.png").c_str(), (dir + "/link.png").c_str());
        ok("a symlink to a picture read", r == 0 && read_preview(dir + "/link.png", &png, &why) && png.size() == 4);
    }
    {
        clear();
        put("real.conf", w);
        const int r = symlink((dir + "/real.conf").c_str(), (dir + "/a/50-test.conf").c_str());
        cld::Config c = base();
        const std::map<std::string, std::string> before = c.values();
        const std::vector<std::string> report = read_drop_ins(&c);
        ok("a symlink: skipped", r == 0 && report.size() == 1 && report[0] == "skipped " + dir + "/a/50-test.conf: a symlink" &&
                                     c.values() == before);
    }

    const int removed = std::system(("rm -rf " + dir).c_str());
    (void)removed;
    std::printf(failures ? "%d FAILED\n" : "all ok\n", failures);
    return failures ? 1 : 0;
}
