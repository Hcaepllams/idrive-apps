// SPDX-License-Identifier: GPL-3.0-or-later
/* Writes every kind of turn card, over a map-coloured ground, as one PAM
 * picture (RGB_ALPHA), to look at the drawing; "compact" the compact cards
 * (below the arrow), "eta" each with an arrival time and a time left, under
 * an hour on some and over on others; "scripts" the road names in the
 * scripts the road font's packs draw (fonts/ in this tree), before and after
 * a cut:
 *
 *   make build/host/turn_card_preview && build/host/turn_card_preview [compact] [eta] [scripts] > cards.pam
 */
#include <cstdio>
#include <string>
#include <vector>

#include "card_pack.h"
#include "turn_card.h"

using namespace woc;

int main(int argc, char **argv)
{
    bool compact = false, eta = false, scripts = false;
    for (int i = 1; i < argc; i++) {
        compact = compact || std::string(argv[i]) == "compact";
        eta = eta || std::string(argv[i]) == "eta";
        scripts = scripts || std::string(argv[i]) == "scripts";
    }
    card_pack_dir(WOC_FONTS);
    const unsigned ch = compact ? kTurnCardCompactH : kTurnCardH;
    struct Case {
        Maneuver::Kind kind;
        int exit;
        const char *dist, *road;
    } cases[] = {
        {Maneuver::Straight, 0, "1,2 km", "Avenida Exemplo"},
        {Maneuver::SlightLeft, 0, "300 m", "Rua das Ac\xC3\xA1" "cias"},
        {Maneuver::Left, 0, "200 m", "Rua Jo\xC3\xA3o das Flores, \xC3\x81rvore, S\xC3\xA3o Jos\xC3\xA9"},
        {Maneuver::SharpLeft, 0, "90 m", "Travessa Curta"},
        {Maneuver::SlightRight, 0, "450 m", "Estrada Velha"},
        {Maneuver::Right, 0, "20 m", "R. Exemplo"},
        {Maneuver::SharpRight, 0, "60 m", "Rua Diagonal"},
        {Maneuver::UTurn, 0, "150 m", "Retorno"},
        {Maneuver::UTurnRight, 0, "150 m", "U-turn"},
        {Maneuver::KeepLeft, 0, "800 m", "Marginal Esquerda"},
        {Maneuver::KeepRight, 0, "800 m", "Marginal Direita"},
        {Maneuver::ExitLeft, 0, "2 km", "Sa\xC3\xAD" "da 12"},
        {Maneuver::ExitRight, 0, "1,5 km", "Sa\xC3\xAD\x64\x61 7 - Centro"},
        {Maneuver::Roundabout, 90, "100 m", "1\xC2\xAA sa\xC3\xAD\x64\x61"},
        {Maneuver::Roundabout, 0, "100 m", "2\xC2\xAA sa\xC3\xAD\x64\x61"},
        {Maneuver::Roundabout, -90, "100 m", "3\xC2\xAA sa\xC3\xAD\x64\x61"},
        {Maneuver::Roundabout, 180, "100 m", "Retorno na rotat\xC3\xB3ria"},
        {Maneuver::Roundabout, 45, "100 m", "Rotat\xC3\xB3ria"},
        {Maneuver::Arrive, 0, "0 m", "Casa de Teste"},
        {Maneuver::ArriveLeft, 0, "50 m", "Destino \xC3\xA0 esquerda"},
        {Maneuver::ArriveRight, 0, "50 m", "Destino \xC3\xA0 direita"},
        {Maneuver::Other, 0, "70 m", "Balsa"},
        {Maneuver::Right, 0, "200 m", ""},
        {Maneuver::Left, 0, "1.234,5 km", "\xD0\x9B\xD0\xB5\xD0\xBD\xD0\xB8\xD0\xBD\xD1\x81\xD0\xBA\xD0\xB8\xD0\xB9 \xD0\xBF\xD1\x80\xD0\xBE\xD1\x81\xD0\xBF\xD0\xB5\xD0\xBA\xD1\x82 / Very long road name that will not fit"},
    };
    /* each script's road names, a short one and one that is cut */
    const Case script_cases[] = {
        {Maneuver::Right, 0, "300 m", u8"테헤란로"},
        {Maneuver::KeepLeft, 0, "1,2 km", u8"올림픽대로 잠실 IC 방면 강남대로 123길"},
        {Maneuver::Left, 0, "150 m", u8"東名高速道路"},
        {Maneuver::ExitLeft, 0, "2 km", u8"首都高速都心環状線 霞が関出口 さくら通り方面"},
        {Maneuver::Right, 0, "400 m", u8"长安街"},
        {Maneuver::SlightRight, 0, "800 m", u8"北京市朝阳区建国门外大街 京通快速路方向"},
        {Maneuver::Left, 0, "200 m", u8"忠孝東路四段"},
        {Maneuver::KeepRight, 0, "1 km", u8"中山高速公路 臺北市 中正區 重慶南路一段"},
        {Maneuver::Right, 0, "100 m", u8"שדרות רוטשילד 12"},
        {Maneuver::Left, 0, "3 km", u8"כביש 6 (חוצה ישראל) לכיוון חיפה 4/2"},
        {Maneuver::Right, 0, "250 m", u8"شارع الملك فهد"},
        {Maneuver::ExitRight, 0, "1,5 km", u8"طريق الشيخ زايد مخرج 41 إلى دبي مارينا"},
        {Maneuver::Left, 0, "300 m", u8"خیابان ولیعصر"},
        {Maneuver::Right, 0, "500 m", u8"ถนนสุขุมวิท"},
        {Maneuver::KeepLeft, 0, "2 km", u8"ทางพิเศษศรีรัช ที่น้ำ ป้าย ฝั่งธนบุรี"},
        {Maneuver::Right, 0, "150 m", u8"რუსთაველის გამზირი"},
        {Maneuver::Left, 0, "200 m", u8"Մաշտոցի պողոտա"},
        {Maneuver::Straight, 0, "1 km", u8"E30 Москва – Варшава / Αθήνα"},
    };
    const Case *list = scripts ? script_cases : cases;
    const int n = scripts ? sizeof script_cases / sizeof script_cases[0] : sizeof cases / sizeof cases[0], cols = 2,
              pad = 12;
    const int rows = (n + cols - 1) / cols;
    const int W = cols * (int)kTurnCardW + (cols + 1) * pad, H = rows * (int)ch + (rows + 1) * pad;
    std::vector<uint8_t> img((size_t)W * H * 4);
    for (int i = 0; i < W * H; i++) {
        img[i * 4] = 92, img[i * 4 + 1] = 110, img[i * 4 + 2] = 96, img[i * 4 + 3] = 255;
    }
    for (int k = 0; k < n; k++) {
        Maneuver m;
        m.kind = list[k].kind;
        m.exit_deg = list[k].exit;
        m.distance = list[k].dist;
        m.road = list[k].road;
        if (eta) {
            char at[8];
            std::snprintf(at, sizeof at, "%02d:%02d", (8 + k) % 24, (k * 7) % 60);
            m.arrival = at;
            /* every third without a time left, as when travelTime does not read */
            const int left = (k % 3 == 2) ? 0 : (k % 2 ? 5 + k * 2 : 60 + k * 9);
            char ls[16] = "";
            if (left && left < 60)
                std::snprintf(ls, sizeof ls, "%d min", left);
            else if (left)
                std::snprintf(ls, sizeof ls, "%d h %02d", left / 60, left % 60);
            m.remaining = ls;
        }
        std::vector<uint8_t> card;
        render_turn_card(m, &card, compact);
        const int ox = pad + (k % cols) * ((int)kTurnCardW + pad), oy = pad + (k / cols) * ((int)ch + pad);
        for (unsigned y = 0; y < ch; y++)
            for (unsigned x = 0; x < kTurnCardW; x++) {
                const uint8_t *s = &card[(y * kTurnCardW + x) * 4];
                uint8_t *d = &img[((size_t)(oy + y) * W + ox + x) * 4];
                const float a = s[3] / 255.0f;
                for (int c = 0; c < 3; c++)
                    d[c] = (uint8_t)(s[c] * a + d[c] * (1 - a) + 0.5f);
            }
    }
    std::printf("P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", W, H);
    std::fwrite(img.data(), 1, img.size(), stdout);
    return 0;
}
