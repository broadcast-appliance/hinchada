// ============================================================================
// src/Simulcast.cpp — ver Simulcast.hpp
// ============================================================================
#include "Simulcast.hpp"

#include <algorithm>
#include <cmath>

namespace hinchada {
namespace {

struct Preset {
    int ancho, alto, bps, fps;
};
// livekit client-sdk-js 2.23, src/room/track/options.ts (VideoPresets / VideoPresets43).
const Preset k169[] = {{160, 90, 90000, 20},       {320, 180, 160000, 20},    {384, 216, 180000, 20},
                       {640, 360, 450000, 20},     {960, 540, 800000, 25},    {1280, 720, 1700000, 30},
                       {1920, 1080, 3000000, 30},  {2560, 1440, 5000000, 30}, {3840, 2160, 8000000, 30}};
const Preset k43[] = {{160, 120, 70000, 20},     {240, 180, 125000, 20},   {320, 240, 140000, 20},
                      {480, 360, 330000, 20},    {640, 480, 500000, 20},   {720, 540, 600000, 25},
                      {960, 720, 1300000, 30},   {1440, 1080, 2300000, 30}, {1920, 1440, 3800000, 30}};

} // namespace

std::vector<CapaPublicada> capasComoElSdk(int ancho, int alto, int fps, bool simulcast, const std::string& codec) {
    const double aspecto = ancho > alto ? static_cast<double>(ancho) / alto : static_cast<double>(alto) / ancho;
    const bool es169 = std::fabs(aspecto - 16.0 / 9) < std::fabs(aspecto - 4.0 / 3);
    const Preset* ps = es169 ? k169 : k43;
    const int tam = std::max(ancho, alto);
    Preset enc = ps[0];
    for (int i = 0; i < 9; ++i) {
        enc = ps[i];
        if (ps[i].ancho >= tam) break;
    }
    if (codec == "av1" || codec == "h265") enc.bps = static_cast<int>(enc.bps * 0.7);
    else if (codec == "vp9") enc.bps = static_cast<int>(enc.bps * 0.85);
    const int fpsFuente = std::min(fps, enc.fps);
    const CapaPublicada original{"f", ancho, alto, enc.bps, fpsFuente, 1};
    const auto desde = [&](const Preset& p, const char* rid) {
        const double esc = std::max(1.0, static_cast<double>(std::min(ancho, alto)) / std::min(p.ancho, p.alto));
        return CapaPublicada{rid, static_cast<int>(ancho / esc), static_cast<int>(alto / esc), p.bps, std::min(fpsFuente, p.fps), esc};
    };
    if (!simulcast) return {CapaPublicada{"", ancho, alto, enc.bps, fpsFuente, 1}};
    // defaultSimulcastPresets: h180 y h360 (de su aspecto).
    const Preset baja = ps[1], media = ps[3];
    if (tam >= 960) return {desde(baja, "q"), desde(media, "h"), original};
    if (tam >= 480) return {desde(baja, "q"), CapaPublicada{"h", ancho, alto, enc.bps, fpsFuente, 1}};
    return {CapaPublicada{"q", ancho, alto, enc.bps, fpsFuente, 1}};
}

} // namespace hinchada
