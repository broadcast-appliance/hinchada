// ============================================================================
// src/H264Lazo.hpp — H.264 que da la vuelta sin cuadro clave (modo grabado)
//
// El loop grabado es: un IDR de ENTRADA (cuadro 0 del loop) y después cuadros P que
// encajan consigo mismos. Para que el cuadro 1 de cada vuelta tenga exactamente la
// referencia con la que se codificó (el IDR), la costura (el cuadro 0 de cada vuelta
// después de la primera) es un cuadro P «todo salteado» que copia el IDR guardado como
// referencia de largo plazo: la copia es exacta (P_Skip con vector cero y sin filtro de
// bloques), así que cada vuelta se decodifica idéntica a la primera, sin deriva.
//
// Lo que da el codificador (VideoToolbox) se normaliza UNA vez al grabar (el «ladrillo»):
//   SPS: max_num_ref_frames 2 (el IDR de largo plazo + el cuadro anterior),
//        log2_max_frame_num 4 (frame_num de 4 bits), pic_order_cnt_type 2 (el orden sale
//        del frame_num: sin POC en las cabeceras), rango de TV (video_full_range_flag 0;
//        VideoToolbox marca rango completo aunque los datos son 16..235), constrained
//        baseline (42e0..: lo que dice el SDP) y bitstream_restriction sin reordenar.
//   Slices: la cabecera se vuelve a escribir con ese formato (el resto de los bits del
//        slice va tal cual, corrido) y en un orden fijo: el frame_num de un P queda
//        siempre en los bits 3..6 del primer byte después del encabezado NAL. Sin SEI.
// Al mandar, el frame_num se pone con un contador corrido desde el último IDR
// (ponerFrameNum: un byte; ese byte empieza con 111, así que nunca entra en un
// 00 00 0x y no cambia la prevención de emulación).
//
// Sin libwebrtc: se prueba solo.
// ============================================================================
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace hinchada::h264 {

constexpr int kLog2MaxFrameNum = 4; ///< MaxFrameNum = 16

/// Qué es el cuadro al normalizar.
enum class Rol {
    Entrada,      ///< el IDR del cuadro 0: queda como referencia de largo plazo (la costura lo copia)
    EntradaFase,  ///< un IDR de entrada en otra fase (para PLI): referencia común
    P,            ///< un cuadro P del loop
};

class Normalizador {
   public:
    /// `au`: un cuadro en Annex B como lo da el codificador (con SPS/PPS si es clave).
    /// `out`: el cuadro normalizado en Annex B (códigos de inicio de 4 bytes), con SPS y
    /// PPS si es un IDR. `idrId`: el idr_pic_id (distinto en cada entrada).
    bool normalizar(const std::uint8_t* au, std::size_t n, Rol rol, int idrId, std::vector<std::uint8_t>& out,
                    std::string& error);
    /// La costura: un P de un solo slice con todos los macrobloques salteados, que copia
    /// la referencia de largo plazo 0 (el IDR de entrada), sin filtro de bloques.
    /// Hace falta haber normalizado antes un IDR (por el SPS).
    std::vector<std::uint8_t> costura() const;
    int macrobloques() const { return anchoMbs_ * altoMbs_; }

    // Lo que se leyó del SPS/PPS original (para las cabeceras de los slices).
    struct Sps {
        int id = 0, log2MaxFrameNum = 4, pocType = 0, log2MaxPocLsb = 4, numRefFrames = 1;
        bool deltaPicOrderAlwaysZero = false;
        int numRefFramesInPocCycle = 0;
    };
    struct Pps {
        int id = 0;
        bool cabac = false, bottomFieldPicOrder = false, weightedPred = false, deblockingControl = false,
             redundantPicCnt = false;
        int numSliceGroups = 1;
    };

   private:
    bool leerSps(const std::vector<std::uint8_t>& rbsp, std::vector<std::uint8_t>& nuevo, std::string& error);
    bool leerPps(const std::vector<std::uint8_t>& rbsp, std::string& error);
    bool slice(const std::vector<std::uint8_t>& rbsp, Rol rol, int idrId, std::vector<std::uint8_t>& nuevo,
               std::string& error) const;
    Sps sps_;
    Pps pps_;
    bool haySps_ = false, hayPps_ = false;
    int anchoMbs_ = 0, altoMbs_ = 0;
    std::vector<std::uint8_t> spsNuevo_, ppsNal_; ///< ya escapados, con su encabezado NAL
};

/// Pone `frameNum` (mod 16) en un cuadro P normalizado (una o más NAL de slice no IDR con
/// código de inicio de 4 bytes). false si el cuadro no tiene la forma esperada.
bool ponerFrameNum(std::uint8_t* cuadro, std::size_t n, int frameNum);

// Utilidades (públicas para los tests).
std::vector<std::uint8_t> desescapar(const std::uint8_t* p, std::size_t n);
std::vector<std::uint8_t> escapar(const std::vector<std::uint8_t>& rbsp);
/// Las NAL de un flujo Annex B (sin el código de inicio, escapadas).
std::vector<std::vector<std::uint8_t>> partirAnnexB(const std::uint8_t* p, std::size_t n);

} // namespace hinchada::h264
