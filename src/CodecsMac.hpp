// src/CodecsMac.hpp — codecs de video de macOS (H.264 por VideoToolbox). Ver CodecsMac.mm.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "api/video_codecs/video_decoder_factory.h"
#include "api/video_codecs/video_encoder_factory.h"

namespace hinchada {

struct CuadroI420;

std::unique_ptr<webrtc::VideoEncoderFactory> codificadoresMac();
std::unique_ptr<webrtc::VideoDecoderFactory> decodificadoresMac();

/// H.264 de VideoToolbox para `hinchada grabar`, sin el envoltorio de libwebrtc: así se
/// elige cuándo va un IDR (solo cuando se pide) y el QP de CADA cuadro (BaseFrameQP, con
/// el control de tasa de baja latencia; macOS 12+): el loop se graba a calidad constante,
/// como los «ladrillos» normalizados. Lo que no anduvo para acotar el clave con el
/// control de tasa: DataRateLimits (no acota un cuadro solo), el QP mínimo (solo lo toma
/// en el primer cuadro de la sesión y lo deja puesto) y una tasa baja para el primer
/// cuadro (ata el QP de los P al del IDR: el loop a media tasa).
/// Constrained baseline, sin reordenar, de a un cuadro (sincrónico).
class H264VT {
   public:
    H264VT();
    ~H264VT();
    bool abrir(int ancho, int alto, int fps, std::string& error);
    /// El cuadro `i` con QP `qp` (en Annex B, con SPS/PPS si salió IDR). `clave`: forzar un IDR.
    bool codificar(const CuadroI420& c, std::int64_t i, bool clave, int qp, std::vector<std::uint8_t>& annexB,
                   bool& esClave, std::string& error);

    struct Impl;

   private:
    std::unique_ptr<Impl> d_;
};

} // namespace hinchada
