// ============================================================================
// src/Rtc.hpp — lo de libwebrtc que comparten todos los participantes
//
//   Fabrica      una PeerConnectionFactory con sus tres hilos (red, trabajo,
//                señalización) y su módulo de audio SIN dispositivo: nada sale
//                por los parlantes ni entra por un micrófono. El módulo tira de
//                la reproducción cada 10 ms porque sin eso libwebrtc no
//                decodifica el audio recibido (NetEq se consume desde ahí); lo
//                decodificado se mide y se tira. Varias fábricas reparten la
//                carga de red y de señalización entre núcleos.
//   Emisora      los hilos que generan el video (uno por tamaño) y el audio y
//                los reparten a las fuentes de cada participante.
//   Codificadores  modo real: las fábricas de libwebrtc envueltas en el adaptador
//                de simulcast (como Chrome). Modo compartido: ver Central.
//   Decodificadores  reales para el % pedido de los videos recibidos; el resto
//                se recibe y se descarta sin decodificar (y se cuenta).
//   Central      modo compartido: una codificación por capa (por tamaño y
//                bitrate) y la misma salida para todos los que publican: el
//                servidor ve el tráfico de N publicadores con la CPU de uno.
//   EstadoStats  de getStats a la Muestra (tasas y deltas por stream).
//
// Todo esto se compila sin RTTI (como libwebrtc).
// ============================================================================
#pragma once

#include "Generadores.hpp"
#include "Metricas.hpp"

#include "api/audio_codecs/audio_encoder_factory.h"
#include "api/media_stream_interface.h"
#include "api/video_codecs/video_encoder_factory.h"
#include "api/notifier.h"
#include "api/peer_connection_interface.h"
#include "api/scoped_refptr.h"
#include "api/stats/rtc_stats_report.h"
#include "api/video/video_frame.h"
#include "api/video/video_frame_buffer.h"
#include "api/video/video_sink_interface.h"
#include "media/base/adapted_video_track_source.h"
#include "rtc_base/buffer.h"
#include "rtc_base/thread.h"

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace hinchada {

class Reproductor;

struct AjustesRtc {
    bool compartido = false;
    std::shared_ptr<Reproductor> grabado; ///< modo grabado
    double decodificarPct = 100;
    bool decodificarAudio = true;
    bool rotuloCapa = true; ///< modo real: cada capa con su definición en el centro (RotuloCapa)
};

class Central;

/// Modo grabado: un cuadro sin píxeles («nativo») con el número del invitado. El
/// «codificador» de paso no lo mira (solo lee el número) y avisa que acepta nativos, así
/// libwebrtc no lo convierte; si una capa va achicada (la baja del gateway), achicarlo es
/// otro cuadro vacío: no se escala nada.
class CuadroVacio : public webrtc::VideoFrameBuffer {
   public:
    CuadroVacio(int ancho, int alto, int numero) : ancho_(ancho), alto_(alto), numero_(numero) {}
    Type type() const override { return Type::kNative; }
    int width() const override { return ancho_; }
    int height() const override { return alto_; }
    rtc::scoped_refptr<webrtc::I420BufferInterface> ToI420() override;
    rtc::scoped_refptr<webrtc::VideoFrameBuffer> CropAndScale(int, int, int, int, int ancho, int alto) override;
    int numero() const { return numero_; }
    /// El CuadroVacio de `f`, o nullptr si el cuadro es otra cosa.
    static const CuadroVacio* de(const webrtc::VideoFrame& f);

   private:
    static constexpr std::uint32_t kMarca = 0x48494e43; // «HINC»
    std::uint32_t marca_ = kMarca;
    int ancho_, alto_, numero_;
};

/// Fuente de video de un participante: recibe los cuadros de la Emisora.
class FuenteVideo : public rtc::AdaptedVideoTrackSource {
   public:
    void entregar(const webrtc::VideoFrame& f);
    /// Modo grabado: el número del invitado (elige la variante grabada con su número).
    void numero(int n) { numero_ = n; }
    SourceState state() const override { return kLive; }
    bool remote() const override { return false; }
    bool is_screencast() const override { return false; }
    absl::optional<bool> needs_denoising() const override { return false; }

   private:
    int numero_ = -1;
};

/// Fuente de audio de un participante: PCM de 16 bits, 48 kHz mono, de a 10 ms.
/// Cuando el participante «calla» (hablando(), Generadores.hpp) entrega silencio digital:
/// la sala ve a cada uno hablar a su ritmo, no a todos a la vez.
class FuenteAudio : public webrtc::Notifier<webrtc::AudioSourceInterface> {
   public:
    void entregar(const std::int16_t* pcm, std::size_t muestras);
    /// Quién es (para sus turnos de hablar): índice, total y cuántos hablan a la vez (--hablan).
    void locutor(int indice, int total, int k) {
        indice_ = indice;
        total_ = total;
        k_ = k;
    }
    SourceState state() const override { return kLive; }
    bool remote() const override { return false; }
    void AddSink(webrtc::AudioTrackSinkInterface* s) override;
    void RemoveSink(webrtc::AudioTrackSinkInterface* s) override;

   private:
    std::mutex mu_;
    std::vector<webrtc::AudioTrackSinkInterface*> sumideros_;
    int indice_ = 0, total_ = 1, k_ = -1;
    std::vector<std::int16_t> silencio_;
};

class Emisora {
   public:
    /// `fijo`: los cuadros no tienen píxeles (modo grabado: el «codificador» no los mira;
    /// solo marcan el ritmo y el tamaño).
    /// `voz`: el audio sintético es una voz con frases (si no, un tono continuo).
    Emisora(std::string y4m, std::string wav, bool fijo = false, bool voz = true);
    ~Emisora();
    bool ok(std::string& error) const;
    /// `pulso`: solo un cuadro cada tanto (modo compartido: alcanza para que la
    /// pila configure el codificador; lo que sale lo pone la Central).
    void agregarVideo(int ancho, int alto, int fps, rtc::scoped_refptr<FuenteVideo> f, bool pulso);
    void quitarVideo(FuenteVideo* f);
    void agregarAudio(rtc::scoped_refptr<FuenteAudio> f);
    void quitarAudio(FuenteAudio* f);
    /// Cada cuadro generado, a tamaño completo (para la Central).
    void escuchar(std::function<void(int ancho, int alto, int fps, const webrtc::VideoFrame&)> f);
    void parar();

   private:
    struct Canal;
    Canal& canal(int ancho, int alto, int fps);
    std::string y4m_, error_;
    bool fijo_ = false;
    std::mutex mu_;
    std::vector<std::unique_ptr<Canal>> canales_;
    std::function<void(int, int, int, const webrtc::VideoFrame&)> oyente_;
    std::vector<rtc::scoped_refptr<FuenteAudio>> audios_;
    std::unique_ptr<GeneradorAudio> audio_;
    std::atomic<bool> parar_{false};
    std::thread hiloAudio_;
};

class Fabrica {
   public:
    Fabrica(int indice, const AjustesRtc& a, Central* central);
    ~Fabrica();
    bool ok() const { return pcf_ != nullptr; }
    rtc::Thread* senal() const { return senal_.get(); }
    webrtc::PeerConnectionFactoryInterface* pcf() const { return pcf_.get(); }
    int indice() const { return indice_; }
    void tarea(std::function<void()> f);
    void tareaEn(int ms, std::function<void()> f);
    /// Cuadros recibidos y descartados sin decodificar (--decodificar menos de 100).
    static std::uint64_t descartados();

   private:
    int indice_;
    std::unique_ptr<rtc::Thread> red_, trabajo_, senal_;
    rtc::scoped_refptr<webrtc::PeerConnectionFactoryInterface> pcf_;
};

/// Modo compartido. Ver Rtc.cpp.
class Central {
   public:
    /// `rotular`: cada capa con su definición en el centro (--rotulo-capa).
    explicit Central(Emisora& e, bool rotular = true);
    ~Central();
    std::unique_ptr<webrtc::VideoEncoderFactory> fabricaVideo();
    rtc::scoped_refptr<webrtc::AudioEncoderFactory> fabricaAudio();
    /// Cuántas codificaciones reales hay (para el informe).
    int codificaciones() const;

    struct Impl;

   private:
    std::shared_ptr<Impl> d_;
};

/// Los codificadores de video de esta máquina (sin el adaptador de simulcast).
std::unique_ptr<webrtc::VideoEncoderFactory> codificadoresDeVideo();

/// El paquete Opus de un bloque de tiempo (`bloque` = ms / (10 × n10)), agregado a `out`;
/// `silencio`: el participante calla (lo que entró fue silencio digital).
using PaqueteAudio = std::function<void(std::int64_t bloque, std::size_t n10, bool silencio, rtc::Buffer& out)>;
/// Da el PaqueteAudio para un formato (vacío: ese participante codifica de verdad).
using ProveedorAudio = std::function<PaqueteAudio(const webrtc::SdpAudioFormat&, int pt)>;
/// Fábrica de audio que no codifica (modos compartido y grabado): solo Opus.
rtc::scoped_refptr<webrtc::AudioEncoderFactory> fabricaAudioDePaso(ProveedorAudio p);

/// Cuenta lo que sale del decodificador para un video recibido.
class SumideroVideo : public rtc::VideoSinkInterface<webrtc::VideoFrame> {
   public:
    void OnFrame(const webrtc::VideoFrame& f) override;
    std::uint64_t cuadros() const { return cuadros_.load(); }
    int ancho() const { return ancho_.load(); }
    int alto() const { return alto_.load(); }
    /// Cuándo salió el primero (steady_clock, en sus unidades; 0: ninguno todavía).
    std::int64_t primero() const { return primero_.load(); }

   private:
    std::atomic<std::uint64_t> cuadros_{0};
    std::atomic<std::int64_t> primero_{0};
    std::atomic<int> ancho_{0}, alto_{0};
};

/// Lo que se acuerda entre una lectura de getStats y la siguiente (por PeerConnection).
class EstadoStats {
   public:
    /// Suma a `m` lo de este informe. `pistaDeMid(mid, trackId)` da el sid de lo
    /// recibido; `pistaLocal(trackId)` el de lo enviado; `decodificados(trackId)`
    /// los cuadros que salieron del decodificador (acumulados, del sumidero).
    void leer(const webrtc::RTCStatsReport& r, MuestraParticipante& m,
              const std::function<std::string(const std::string&, const std::string&)>& pistaDeMid,
              const std::function<std::string(const std::string&)>& pistaLocal,
              const std::function<std::int64_t(const std::string&)>& decodificados,
              const std::function<std::string(const std::string&)>& publicadorDe,
              const std::function<std::string(const std::string&)>& ridDeMid = {});

   private:
    struct Previo {
        double bytes = 0, paquetes = 0, perdidos = 0, cuadros = 0, cuadros2 = 0, congel = 0, ocultas = 0, muestras = 0;
        double pli = 0, nack = 0, decod = -1;
    };
    std::map<std::string, Previo> previos_;
    double tPrevio_ = -1;
};

/// La configuración de PeerConnection que usan los participantes.
webrtc::PeerConnectionInterface::RTCConfiguration configuracionPc(
    const std::vector<webrtc::PeerConnectionInterface::IceServer>& ice, bool soloRelay);

/// Pone `codec` primero en las preferencias del transceptor (H.264: el 42e01f con
/// packetization-mode 1 primero; los otros perfiles, con el resto). Si esta máquina no
/// tiene ese codec, no toca nada (y avisa una vez).
void preferirCodec(webrtc::PeerConnectionFactoryInterface* pcf, webrtc::RtpTransceiverInterface* t,
                   cricket::MediaType tipo, const std::string& codec);

} // namespace hinchada
