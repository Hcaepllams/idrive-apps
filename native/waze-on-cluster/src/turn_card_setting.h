// SPDX-License-Identifier: GPL-3.0-or-later
/* Whether the turn card (turn_card.h) is drawn over the cluster map and
 * where: "off", "bottom" (under the phone's own UI) or "top". The app's
 * choice, saved in the state file, which the app's setting writes
 * ({"cmd":"turn_card","mode":...} on the control socket), wherever the map
 * comes from. Without one, turn_card in the configuration over CarPlay's
 * map, and off over Android Auto's, which draws a turn card of its own.
 * Another value in either, or a state file that does not read, counts as
 * off, with a warning. The state file is written whole and renamed into
 * place; one that cannot be written leaves the choice in effect until the
 * service stops, with a warning. */
#ifndef WOC_TURN_CARD_SETTING_H
#define WOC_TURN_CARD_SETTING_H

#include <string>

namespace woc {

class TurnCardSetting {
public:
    enum Mode { Off, Bottom, Top };

    /* conf: turn_card's value; state_path: the app's choice. */
    TurnCardSetting(const std::string &conf, const std::string &state_path);
    /* Where the card goes now. */
    Mode mode() const { return saved_ ? saved_mode_ : android_auto_ ? Off : conf_mode_; }
    const char *name() const;
    /* The app's choice, "off", "bottom" or "top"; false for any other
     * value, nothing changed. */
    bool set(const std::string &value);
    /* Whether the map is Android Auto's (not CarPlay's); true when that
     * changes mode(). */
    bool set_android_auto(bool aa);

private:
    std::string path_;
    Mode conf_mode_ = Off, saved_mode_ = Off;
    bool saved_ = false;   /* the app's choice is saved */
    bool android_auto_ = false;
};

}  // namespace woc

#endif
