// ============================================================================
// src/Simulcast.hpp — las capas que publica un participante, como el SDK oficial
// ============================================================================
#pragma once

#include <string>
#include <vector>

namespace hinchada {

/// Las capas de simulcast como el SDK de JavaScript (publishUtils.ts, computeVideoEncodings):
/// para 16:9, q = 320×180 a 160 kbps y 20 fps, h = 640×360 a 450 kbps y 20 fps, y f = el
/// tamaño publicado con el bitrate de su preset (720p: 1,7 Mbps a 30 fps).
struct CapaPublicada {
    std::string rid;
    int ancho = 0, alto = 0, bps = 0, fps = 0;
    double escala = 1;
};
std::vector<CapaPublicada> capasComoElSdk(int ancho, int alto, int fps, bool simulcast, const std::string& codec);

} // namespace hinchada
