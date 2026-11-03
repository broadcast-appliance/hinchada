// ============================================================================
// src/Grabado.hpp — modo «grabado»: mandar bytes ya codificados, en loop
//
//   grabar()       `hinchada grabar`: codifica UNA VEZ el patrón de prueba en las
//                  capas de capasPorDefecto() (VP8 y, en macOS, H.264 por VideoToolbox)
//                  y Opus, y lo guarda (Grabacion.hpp).
//   Reproductor    lo grabado cargado en memoria (cada cuadro en un búfer de
//                  libwebrtc compartido por todos) y sus fábricas: un «codificador»
//                  de paso por participante que ignora los cuadros crudos y entrega,
//                  por cada capa que libwebrtc tiene prendida, el cuadro que sigue
//                  del archivo de esa capa (con su tiempo RTP, su marca de clave y su
//                  índice de simulcast). Obedece como un codificador de verdad: una
//                  capa sin bitrate (dynacast, {type:capas} del gateway, congestión)
//                  no sale; un pedido de cuadro clave (PLI/FIR) salta al próximo
//                  cuadro clave del archivo; si la tasa que da el control de congestión
//                  no alcanza, cambia a una tasa grabada más baja (en el próximo cuadro
//                  clave del loop, sin saltar). Cada invitado manda la variante con su
//                  número (el que viene en el cuadro vacío de su fuente) si se grabó.
//                  El audio: un paquete Opus grabado cada 20 ms, la voz o el silencio
//                  según el invitado hable o calle (FuenteAudio).
// ============================================================================
#pragma once

#include "Grabacion.hpp"
#include "Opciones.hpp"

#include "api/audio_codecs/audio_encoder_factory.h"
#include "api/scoped_refptr.h"
#include "api/video_codecs/video_encoder_factory.h"

#include <atomic>
#include <memory>
#include <string>

namespace hinchada {

/// `hinchada grabar`: arma el archivo `o.grabado`. false con `error`.
bool grabar(const Opciones& o, std::string& error);

/// La ruta del archivo: --grabado o «grabado.hgr» al lado del programa.
std::string rutaGrabado(const Opciones& o);

/// Que el archivo esté y sirva para estas opciones: de esta versión (la 3 trae el rótulo
/// de la capa), con los números pedidos y con el rótulo como pide --rotulo-capa. Si no,
/// lo graba (una vez). Lee solo el índice. false con `error`.
bool asegurarGrabado(const Opciones& o, std::string& error);

class Reproductor {
   public:
    /// Carga el archivo; si no está, lo graba antes (una sola vez).
    static std::shared_ptr<Reproductor> abrir(const Opciones& o, std::string& error);
    std::unique_ptr<webrtc::VideoEncoderFactory> fabricaVideo();
    rtc::scoped_refptr<webrtc::AudioEncoderFactory> fabricaAudio();

    /// Saltos al próximo cuadro clave por pedido del servidor (PLI/FIR) o al prender una capa.
    static std::uint64_t saltosClave();
    /// Cambios de tasa grabada por el control de congestión.
    static std::uint64_t cambiosTasa();
    /// El ritmo de lo entregado desde la última llamada: cuánto se apartó cada intervalo
    /// entre cuadros (capas a fps completo) de su período, en ms: p50, p95 y máximo.
    /// false si no se entregó nada.
    static bool ritmo(double& p50, double& p95, double& maximo);

    struct Impl;

   private:
    std::shared_ptr<Impl> d_;
};

} // namespace hinchada
