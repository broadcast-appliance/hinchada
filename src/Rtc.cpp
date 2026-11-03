// ============================================================================
// src/Rtc.cpp — ver Rtc.hpp
// ============================================================================
#include "Rtc.hpp"

#include "Grabado.hpp"

#include "api/audio/audio_frame.h"
#include "api/audio/audio_mixer.h"
#include "api/audio_codecs/audio_encoder.h"
#include "api/audio_codecs/audio_encoder_factory.h"
#include "api/audio_codecs/builtin_audio_decoder_factory.h"
#include "api/audio_codecs/builtin_audio_encoder_factory.h"
#include "api/create_peerconnection_factory.h"
#include "api/make_ref_counted.h"
#include "api/stats/rtcstats_objects.h"
#include "api/units/time_delta.h"
#include "api/video/i420_buffer.h"
#include "api/video/video_bitrate_allocation.h"
#include "api/video_codecs/video_decoder.h"
#include "api/video_codecs/video_decoder_factory.h"
#include "api/video_codecs/video_encoder.h"
#include "api/video_codecs/video_encoder_factory.h"
#include "media/engine/simulcast_encoder_adapter.h"
#include "modules/audio_device/include/audio_device.h"
#include "modules/audio_device/include/audio_device_default.h"
#include "modules/video_coding/include/video_codec_interface.h"
#include "modules/video_coding/include/video_error_codes.h"
#include "modules/video_coding/utility/simulcast_rate_allocator.h"
#include "rtc_base/logging.h"
#include "rtc_base/ssl_adapter.h"
#include "rtc_base/time_utils.h"
#include "system_wrappers/include/clock.h"

#if defined(__APPLE__)
#include "CodecsMac.hpp"
#else
#include "api/video_codecs/video_decoder_factory_template.h"
#include "api/video_codecs/video_decoder_factory_template_dav1d_adapter.h"
#include "api/video_codecs/video_decoder_factory_template_libvpx_vp8_adapter.h"
#include "api/video_codecs/video_decoder_factory_template_libvpx_vp9_adapter.h"
#include "api/video_codecs/video_encoder_factory_template.h"
#include "api/video_codecs/video_encoder_factory_template_libaom_av1_adapter.h"
#include "api/video_codecs/video_encoder_factory_template_libvpx_vp8_adapter.h"
#include "api/video_codecs/video_encoder_factory_template_libvpx_vp9_adapter.h"
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <set>

namespace hinchada {
namespace {

using Reloj = std::chrono::steady_clock;

std::unique_ptr<webrtc::VideoEncoderFactory> codificadoresDelSistema() {
#if defined(__APPLE__)
    return codificadoresMac();
#else
    return std::make_unique<webrtc::VideoEncoderFactoryTemplate<
        webrtc::LibvpxVp8EncoderTemplateAdapter, webrtc::LibvpxVp9EncoderTemplateAdapter,
        webrtc::LibaomAv1EncoderTemplateAdapter>>();
#endif
}

std::unique_ptr<webrtc::VideoDecoderFactory> decodificadoresDelSistema() {
#if defined(__APPLE__)
    return decodificadoresMac();
#else
    return std::make_unique<webrtc::VideoDecoderFactoryTemplate<
        webrtc::LibvpxVp8DecoderTemplateAdapter, webrtc::LibvpxVp9DecoderTemplateAdapter,
        webrtc::Dav1dDecoderTemplateAdapter>>();
#endif
}

// --- Audio sin dispositivo ---------------------------------------------------------

/// Módulo de audio que no captura ni reproduce: tira de la reproducción cada 10 ms
/// (así libwebrtc decodifica el audio recibido) y tira lo que sale. Nada suena.
class AdmMudo : public webrtc::webrtc_impl::AudioDeviceModuleDefault<webrtc::AudioDeviceModule> {
   public:
    explicit AdmMudo(bool decodificar) : decodificar_(decodificar) {}
    ~AdmMudo() override { StopPlayout(); }
    int32_t RegisterAudioCallback(webrtc::AudioTransport* t) override {
        std::lock_guard<std::mutex> l(m_);
        transporte_ = t;
        return 0;
    }
    int32_t PlayoutIsAvailable(bool* a) override {
        *a = true;
        return 0;
    }
    int32_t RecordingIsAvailable(bool* a) override {
        *a = false;
        return 0;
    }
    int32_t StartPlayout() override {
        if (!decodificar_ || sonando_.exchange(true)) return 0;
        hilo_ = std::thread([this] { bucle(); });
        return 0;
    }
    int32_t StopPlayout() override {
        if (!sonando_.exchange(false)) return 0;
        if (hilo_.joinable()) hilo_.join();
        return 0;
    }
    bool Playing() const override { return sonando_.load(); }

   private:
    void bucle() {
        constexpr int kCuadros = 480; // 10 ms a 48 kHz
        std::vector<int16_t> buf(kCuadros * 2);
        auto proximo = Reloj::now();
        while (sonando_.load()) {
            proximo += std::chrono::milliseconds(10);
            {
                std::lock_guard<std::mutex> l(m_);
                if (transporte_) {
                    size_t n = 0;
                    int64_t transcurrido = 0, ntp = 0;
                    transporte_->NeedMorePlayData(kCuadros, sizeof(int16_t) * 2, 2, 48000, buf.data(), n, &transcurrido, &ntp);
                }
            }
            std::this_thread::sleep_until(proximo);
        }
    }
    bool decodificar_;
    std::mutex m_;
    webrtc::AudioTransport* transporte_ = nullptr;
    std::atomic<bool> sonando_{false};
    std::thread hilo_;
};

/// Reparto parejo: de cada 100, `pct` son «sí» (el n-ésimo de la serie).
bool tocaReal(std::uint64_t n, double pct) {
    return pct >= 100 || (pct > 0 && std::floor((n + 1) * pct / 100.0) > std::floor(n * pct / 100.0));
}

/// El mezclador del módulo de audio: el de libwebrtc saca audio de TODAS las pistas
/// recibidas cada 10 ms en un solo hilo (decodifica cada una con NetEq) y con cientos
/// de pistas no llega. Este decodifica el % pedido (--decodificar) y no mezcla nada:
/// lo decodificado solo se mide (nivel, ocultamiento en getStats).
class MezcladorMuestreo : public webrtc::AudioMixer {
   public:
    explicit MezcladorMuestreo(double pct) : pct_(pct) {}
    bool AddSource(Source* s) override {
        std::lock_guard<std::mutex> l(mu_);
        fuentes_.emplace_back(s, tocaReal(agregadas_++, pct_));
        return true;
    }
    void RemoveSource(Source* s) override {
        std::lock_guard<std::mutex> l(mu_);
        fuentes_.erase(std::remove_if(fuentes_.begin(), fuentes_.end(), [s](const auto& f) { return f.first == s; }),
                       fuentes_.end());
    }
    void Mix(size_t canales, webrtc::AudioFrame* salida) override {
        std::lock_guard<std::mutex> l(mu_);
        for (auto& [s, real] : fuentes_)
            if (real) s->GetAudioFrameWithInfo(48000, &tmp_);
        salida->UpdateFrame(0, nullptr, 480, 48000, webrtc::AudioFrame::kNormalSpeech, webrtc::AudioFrame::kVadUnknown,
                            canales);
    }

   private:
    double pct_;
    std::mutex mu_;
    std::vector<std::pair<Source*, bool>> fuentes_;
    std::uint64_t agregadas_ = 0;
    webrtc::AudioFrame tmp_;
};

// --- Codificadores y decodificadores --------------------------------------------------

/// Modo real: los del sistema dentro del adaptador de simulcast (como Chrome: si
/// el codificador sabe hacer simulcast solo, lo usa; si no, uno por capa).
/// Modo real con --rotulo-capa: envuelve el codificador de CADA capa (el adaptador de
/// simulcast arma uno por capa y le pasa el cuadro ya achicado a su tamaño) y le estampa en
/// el centro la definición de lo que de verdad codifica (RotuloCapa: «360p» y abajo
/// «640x360 20fps»). El cuadro de la Emisora es el mismo para todos los invitados y todas
/// las capas: se estampa sobre una copia (un memcpy del cuadro de la capa, chico al lado de
/// codificarlo). Para que haya un codificador por capa no deja que uno solo haga todas
/// (libvpx VP8 sabe): no declara simulcast y rechaza la configuración de varias capas;
/// el adaptador cae a uno por capa (como con H.264 por VideoToolbox, que ya era así).
class CodificadorRotulado : public webrtc::VideoEncoder {
   public:
    explicit CodificadorRotulado(std::unique_ptr<webrtc::VideoEncoder> e) : e_(std::move(e)) {}
    void SetFecControllerOverride(webrtc::FecControllerOverride* f) override { e_->SetFecControllerOverride(f); }
    int InitEncode(const webrtc::VideoCodec* c, const Settings& s) override {
        if (c->numberOfSimulcastStreams > 1) return WEBRTC_VIDEO_CODEC_ERR_SIMULCAST_PARAMETERS_NOT_SUPPORTED;
        fps_ = std::max(1, static_cast<int>(c->maxFramerate));
        return e_->InitEncode(c, s);
    }
    int32_t RegisterEncodeCompleteCallback(webrtc::EncodedImageCallback* cb) override { return e_->RegisterEncodeCompleteCallback(cb); }
    int32_t Release() override { return e_->Release(); }
    int32_t Encode(const webrtc::VideoFrame& f, const std::vector<webrtc::VideoFrameType>* tipos) override {
        const auto& buf = f.video_frame_buffer();
        if (!buf || buf->type() == webrtc::VideoFrameBuffer::Type::kNative) return e_->Encode(f, tipos);
        const auto i420 = buf->ToI420();
        if (!i420) return e_->Encode(f, tipos);
        const int w = i420->width(), h = i420->height();
        if (w != rAncho_ || h != rAlto_ || fps_ != rFps_) { // una vez por tamaño: no por cuadro
            rotulo_ = RotuloCapa(w, h, RotuloCapa::detalle(w, h, fps_));
            rAncho_ = w;
            rAlto_ = h;
            rFps_ = fps_;
        }
        if (rotulo_.vacio()) return e_->Encode(f, tipos);
        rtc::scoped_refptr<webrtc::I420Buffer> copia = webrtc::I420Buffer::Copy(*i420);
        rotulo_.estampar(copia->MutableDataY(), copia->StrideY(), copia->MutableDataU(), copia->StrideU(), copia->MutableDataV(),
                         copia->StrideV());
        webrtc::VideoFrame g = f;
        g.set_video_frame_buffer(copia);
        return e_->Encode(g, tipos);
    }
    void SetRates(const RateControlParameters& p) override { e_->SetRates(p); }
    void OnPacketLossRateUpdate(float p) override { e_->OnPacketLossRateUpdate(p); }
    void OnRttUpdate(int64_t rtt) override { e_->OnRttUpdate(rtt); }
    void OnLossNotification(const LossNotification& l) override { e_->OnLossNotification(l); }
    EncoderInfo GetEncoderInfo() const override {
        EncoderInfo i = e_->GetEncoderInfo();
        i.supports_simulcast = false; // uno por capa (ver arriba)
        return i;
    }

   private:
    std::unique_ptr<webrtc::VideoEncoder> e_;
    int fps_ = 30;
    RotuloCapa rotulo_;
    int rAncho_ = 0, rAlto_ = 0, rFps_ = 0;
};

/// Los codificadores del sistema, cada uno envuelto en CodificadorRotulado.
class FabricaRotulada : public webrtc::VideoEncoderFactory {
   public:
    explicit FabricaRotulada(webrtc::VideoEncoderFactory* interna) : interna_(interna) {}
    std::vector<webrtc::SdpVideoFormat> GetSupportedFormats() const override { return interna_->GetSupportedFormats(); }
    std::unique_ptr<webrtc::VideoEncoder> CreateVideoEncoder(const webrtc::SdpVideoFormat& f) override {
        auto e = interna_->CreateVideoEncoder(f);
        if (!e) return nullptr;
        return std::make_unique<CodificadorRotulado>(std::move(e));
    }

   private:
    webrtc::VideoEncoderFactory* interna_;
};

class FabricaReal : public webrtc::VideoEncoderFactory {
   public:
    explicit FabricaReal(bool rotular) : interna_(codificadoresDelSistema()), rotulada_(interna_.get()), rotular_(rotular) {}
    std::vector<webrtc::SdpVideoFormat> GetSupportedFormats() const override { return interna_->GetSupportedFormats(); }
    std::unique_ptr<webrtc::VideoEncoder> CreateVideoEncoder(const webrtc::SdpVideoFormat& f) override {
        webrtc::VideoEncoderFactory* capas = rotular_ ? static_cast<webrtc::VideoEncoderFactory*>(&rotulada_) : interna_.get();
        return std::make_unique<webrtc::SimulcastEncoderAdapter>(capas, f);
    }

   private:
    std::unique_ptr<webrtc::VideoEncoderFactory> interna_;
    FabricaRotulada rotulada_;
    bool rotular_;
};

std::atomic<std::uint64_t> g_descartados{0};

/// Recibe y descarta (sin decodificar): para no gastar CPU en todo lo recibido.
class DecodificadorNulo : public webrtc::VideoDecoder {
   public:
    bool Configure(const Settings&) override { return true; }
    int32_t Decode(const webrtc::EncodedImage&, int64_t) override {
        g_descartados.fetch_add(1, std::memory_order_relaxed);
        return WEBRTC_VIDEO_CODEC_OK;
    }
    int32_t RegisterDecodeCompleteCallback(webrtc::DecodedImageCallback*) override { return 0; }
    int32_t Release() override { return 0; }
};

class FabricaDecodificadores : public webrtc::VideoDecoderFactory {
   public:
    explicit FabricaDecodificadores(double pct) : pct_(pct), interna_(decodificadoresDelSistema()) {}
    std::vector<webrtc::SdpVideoFormat> GetSupportedFormats() const override { return interna_->GetSupportedFormats(); }
    std::unique_ptr<webrtc::VideoDecoder> CreateVideoDecoder(const webrtc::SdpVideoFormat& f) override {
        // Reparto parejo: de cada 100 creados, `pct` son reales.
        if (tocaReal(creados_.fetch_add(1), pct_)) return interna_->CreateVideoDecoder(f);
        return std::make_unique<DecodificadorNulo>();
    }

   private:
    double pct_;
    std::unique_ptr<webrtc::VideoDecoderFactory> interna_;
    std::atomic<std::uint64_t> creados_{0};
};

} // namespace

std::unique_ptr<webrtc::VideoEncoderFactory> codificadoresDeVideo() { return codificadoresDelSistema(); }

// ============================================================================
// Fuentes y Emisora
// ============================================================================

void FuenteAudio::entregar(const std::int16_t* pcm, std::size_t muestras) {
    std::lock_guard<std::mutex> l(mu_);
    if (!hablando(indice_, total_, k_, std::chrono::duration_cast<std::chrono::milliseconds>(
                                           std::chrono::system_clock::now().time_since_epoch())
                                           .count())) {
        silencio_.assign(muestras, 0); // calla: silencio digital (el proxy lo reconoce)
        pcm = silencio_.data();
    }
    for (auto* s : sumideros_) s->OnData(pcm, 16, GeneradorAudio::kTasa, 1, muestras);
}

void FuenteAudio::AddSink(webrtc::AudioTrackSinkInterface* s) {
    std::lock_guard<std::mutex> l(mu_);
    if (std::find(sumideros_.begin(), sumideros_.end(), s) == sumideros_.end()) sumideros_.push_back(s);
}

void FuenteAudio::RemoveSink(webrtc::AudioTrackSinkInterface* s) {
    std::lock_guard<std::mutex> l(mu_);
    sumideros_.erase(std::remove(sumideros_.begin(), sumideros_.end(), s), sumideros_.end());
}

rtc::scoped_refptr<webrtc::I420BufferInterface> CuadroVacio::ToI420() {
    auto b = webrtc::I420Buffer::Create(ancho_, alto_);
    webrtc::I420Buffer::SetBlack(b.get());
    return b;
}

rtc::scoped_refptr<webrtc::VideoFrameBuffer> CuadroVacio::CropAndScale(int, int, int, int, int ancho, int alto) {
    return rtc::make_ref_counted<CuadroVacio>(ancho, alto, numero_);
}

const CuadroVacio* CuadroVacio::de(const webrtc::VideoFrame& f) {
    const auto& b = f.video_frame_buffer();
    if (!b || b->type() != webrtc::VideoFrameBuffer::Type::kNative) return nullptr;
    const auto* c = static_cast<const CuadroVacio*>(b.get()); // en modo grabado todos los nativos son estos
    return c->marca_ == kMarca ? c : nullptr;
}

void FuenteVideo::entregar(const webrtc::VideoFrame& f) {
    // Modo grabado: el cuadro vacío de la Emisora es el mismo para todos; cada fuente
    // le pone su número (otro cuadro vacío, sin píxeles) para que su «codificador» elija
    // la variante grabada con ese número.
    if (numero_ >= 0)
        if (const CuadroVacio* v = CuadroVacio::de(f)) {
            webrtc::VideoFrame g = f;
            g.set_video_frame_buffer(rtc::make_ref_counted<CuadroVacio>(v->width(), v->height(), numero_));
            OnFrame(g);
            return;
        }
    OnFrame(f);
}

struct Emisora::Canal {
    int ancho = 0, alto = 0, fps = 30;
    std::unique_ptr<GeneradorVideo> gen;
    std::mutex mu;
    std::vector<std::pair<rtc::scoped_refptr<FuenteVideo>, bool>> fuentes;
    std::thread hilo;
};

Emisora::Emisora(std::string y4m, std::string wav, bool fijo, bool voz) : y4m_(std::move(y4m)), fijo_(fijo) {
    audio_ = std::make_unique<GeneradorAudio>(std::move(wav), voz);
    audio_->ok(&error_);
    if (error_.empty() && !y4m_.empty()) {
        GeneradorVideo prueba(0, 0, y4m_);
        prueba.ok(&error_);
    }
    hiloAudio_ = std::thread([this] {
        std::vector<std::int16_t> pcm(GeneradorAudio::kMuestras10ms);
        auto proximo = Reloj::now();
        while (!parar_) {
            proximo += std::chrono::milliseconds(10);
            audio_->siguiente(pcm.data());
            std::vector<rtc::scoped_refptr<FuenteAudio>> fs;
            {
                std::lock_guard<std::mutex> l(mu_);
                fs = audios_;
            }
            for (auto& f : fs) f->entregar(pcm.data(), pcm.size());
            std::this_thread::sleep_until(proximo);
        }
    });
}

Emisora::~Emisora() { parar(); }

void Emisora::parar() {
    if (parar_.exchange(true)) return;
    if (hiloAudio_.joinable()) hiloAudio_.join();
    std::lock_guard<std::mutex> l(mu_);
    for (auto& c : canales_)
        if (c->hilo.joinable()) c->hilo.join();
}

bool Emisora::ok(std::string& error) const {
    error = error_;
    return error_.empty();
}

Emisora::Canal& Emisora::canal(int ancho, int alto, int fps) {
    std::lock_guard<std::mutex> l(mu_);
    for (auto& c : canales_)
        if (c->ancho == ancho && c->alto == alto && c->fps == fps) return *c;
    auto c = std::make_unique<Canal>();
    c->ancho = ancho;
    c->alto = alto;
    c->fps = std::max(1, fps);
    if (!fijo_) c->gen = std::make_unique<GeneradorVideo>(ancho, alto, y4m_);
    Canal* cp = c.get();
    c->hilo = std::thread([this, cp] {
        CuadroI420 cuadro;
        rtc::scoped_refptr<webrtc::VideoFrameBuffer> fijo; // modo grabado: un cuadro vacío siempre (nadie lo mira)
        if (fijo_) fijo = rtc::make_ref_counted<CuadroVacio>(cp->ancho, cp->alto, -1);
        std::int64_t n = 0;
        const auto periodo = std::chrono::microseconds(1000000 / cp->fps);
        const int cadaPulso = std::max(1, cp->fps / 5); // 5 por segundo
        auto proximo = Reloj::now();
        while (!parar_) {
            proximo += periodo;
            std::vector<std::pair<rtc::scoped_refptr<FuenteVideo>, bool>> fs;
            {
                std::lock_guard<std::mutex> l(cp->mu);
                fs = cp->fuentes;
            }
            std::function<void(int, int, int, const webrtc::VideoFrame&)> oyente;
            {
                std::lock_guard<std::mutex> l(mu_);
                oyente = oyente_;
            }
            if (!fs.empty() || oyente) {
                rtc::scoped_refptr<webrtc::VideoFrameBuffer> buf = fijo;
                if (!buf) {
                    cp->gen->cuadro(n, cuadro);
                    buf = webrtc::I420Buffer::Copy(cuadro.ancho, cuadro.alto, cuadro.y.data(), cuadro.ancho, cuadro.u.data(),
                                                   cuadro.ancho / 2, cuadro.v.data(), cuadro.ancho / 2);
                }
                const webrtc::VideoFrame f = webrtc::VideoFrame::Builder()
                                                 .set_video_frame_buffer(buf)
                                                 .set_timestamp_us(rtc::TimeMicros())
                                                 .set_rotation(webrtc::kVideoRotation_0)
                                                 .build();
                for (auto& [fuente, pulso] : fs)
                    if (!pulso || n % cadaPulso == 0) fuente->entregar(f);
                if (oyente) oyente(cp->ancho, cp->alto, cp->fps, f);
            }
            ++n;
            std::this_thread::sleep_until(proximo);
            if (Reloj::now() > proximo + periodo * 5) proximo = Reloj::now(); // atrasado: no correr para alcanzar
        }
    });
    canales_.push_back(std::move(c));
    return *canales_.back();
}

void Emisora::agregarVideo(int ancho, int alto, int fps, rtc::scoped_refptr<FuenteVideo> f, bool pulso) {
    Canal& c = canal(ancho, alto, fps);
    std::lock_guard<std::mutex> l(c.mu);
    c.fuentes.emplace_back(std::move(f), pulso);
}

void Emisora::quitarVideo(FuenteVideo* f) {
    std::lock_guard<std::mutex> l(mu_);
    for (auto& c : canales_) {
        std::lock_guard<std::mutex> lc(c->mu);
        c->fuentes.erase(std::remove_if(c->fuentes.begin(), c->fuentes.end(), [f](const auto& p) { return p.first.get() == f; }),
                         c->fuentes.end());
    }
}

void Emisora::agregarAudio(rtc::scoped_refptr<FuenteAudio> f) {
    std::lock_guard<std::mutex> l(mu_);
    audios_.push_back(std::move(f));
}

void Emisora::quitarAudio(FuenteAudio* f) {
    std::lock_guard<std::mutex> l(mu_);
    audios_.erase(std::remove_if(audios_.begin(), audios_.end(), [f](const auto& p) { return p.get() == f; }), audios_.end());
}

void Emisora::escuchar(std::function<void(int, int, int, const webrtc::VideoFrame&)> f) {
    std::lock_guard<std::mutex> l(mu_);
    oyente_ = std::move(f);
}

// ============================================================================
// Central (modo compartido)
//
// Video: cada participante tiene un «codificador» Proxy que no codifica: se anota
// en la Central por cada capa (tamaño, fps, bitrate) y la Central tiene UN
// codificador real por capa distinta, alimentado por la Emisora. Lo que sale se
// reparte a todos los Proxy anotados (con su índice de simulcast), en varios
// hilos repartidores (el empaquetado RTP de cada uno corre en el hilo que entrega).
// La pila de cada participante sigue entera (paquetes, retransmisiones, control de
// congestión, dynacast: una capa que el servidor no pide queda sin bitrate y el
// Proxy deja de entregar). A la fuente de cada uno le llegan 5 cuadros por segundo:
// solo para que libwebrtc configure el codificador y pase los pedidos de keyframe.
//
// Audio: lo mismo con Opus: una codificación por formato cada 20 ms, el mismo
// paquete para todos.
// ============================================================================

struct Salida {
    std::mutex mu;
    webrtc::EncodedImageCallback* cb = nullptr;
    int indice = -1; ///< de simulcast (-1: sin simulcast)
    bool activa = true;
    int repartidor = 0;
    /// El último cuadro que libwebrtc le pasó al Proxy: si no pasa ninguno en 1 s, la
    /// capa está pausada (la fuente le manda 5 por segundo).
    std::atomic<std::int64_t> ultimoCuadroMs{0};
    bool entregando(std::int64_t ahora) const { return ahora - ultimoCuadroMs.load(std::memory_order_relaxed) < 1000; }
};

struct Central::Impl : std::enable_shared_from_this<Central::Impl> {
    Emisora& emisora;
    bool rotular = true; ///< --rotulo-capa
    Impl(Emisora& e, bool r) : emisora(e), rotular(r) {}

    // Repartidores: hilos con una cola de entregas.
    struct Repartidor {
        std::mutex mu;
        std::condition_variable cv;
        std::deque<std::function<void()>> cola;
        std::thread hilo;
    };
    std::vector<std::unique_ptr<Repartidor>> repartidores;
    std::atomic<bool> parar{false};
    std::atomic<int> proximoRep{0};

    void arrancarRepartidores() {
        const int n = std::max(2, static_cast<int>(std::thread::hardware_concurrency()) / 2);
        for (int i = 0; i < n; ++i) {
            auto r = std::make_unique<Repartidor>();
            Repartidor* rp = r.get();
            r->hilo = std::thread([this, rp] {
                while (true) {
                    std::function<void()> f;
                    {
                        std::unique_lock<std::mutex> l(rp->mu);
                        rp->cv.wait(l, [&] { return parar || !rp->cola.empty(); });
                        if (parar && rp->cola.empty()) return;
                        f = std::move(rp->cola.front());
                        rp->cola.pop_front();
                    }
                    f();
                }
            });
            repartidores.push_back(std::move(r));
        }
    }

    struct Codificacion {
        std::string clave;
        webrtc::VideoCodecType tipo = webrtc::kVideoCodecVP8;
        webrtc::SdpVideoFormat formato{"VP8"};
        int fuenteAncho = 0, fuenteAlto = 0, fuenteFps = 30;
        int ancho = 0, alto = 0, fps = 30, bps = 0;
        std::unique_ptr<webrtc::VideoEncoder> enc;
        std::mutex mu;
        std::condition_variable cv;
        webrtc::VideoFrame pendiente{webrtc::VideoFrame::Builder().set_video_frame_buffer(webrtc::I420Buffer::Create(2, 2)).build()};
        bool hayPendiente = false;
        std::int64_t entrados = 0, codificados = 0;
        std::atomic<bool> pideClave{true};
        std::int64_t ultimaClaveMs = 0;
        RotuloCapa rotulo; ///< --rotulo-capa: la definición de esta capa en el centro (se arma una vez)
        bool rotuloListo = false;
        std::vector<std::weak_ptr<Salida>> salidas;
        std::thread hilo;
        Impl* central = nullptr;

        struct Cb : webrtc::EncodedImageCallback {
            Codificacion* c = nullptr;
            Result OnEncodedImage(const webrtc::EncodedImage& img, const webrtc::CodecSpecificInfo* info) override {
                c->repartir(img, info);
                return Result(Result::OK);
            }
        } cb;

        void repartir(const webrtc::EncodedImage& img, const webrtc::CodecSpecificInfo* info) {
            std::vector<std::shared_ptr<Salida>> vivas;
            {
                std::lock_guard<std::mutex> l(mu);
                salidas.erase(std::remove_if(salidas.begin(), salidas.end(), [](const auto& w) { return w.expired(); }),
                              salidas.end());
                for (auto& w : salidas)
                    if (auto s = w.lock()) vivas.push_back(std::move(s));
            }
            if (vivas.empty()) return;
            auto imagen = std::make_shared<webrtc::EncodedImage>(img);
            auto inf = std::make_shared<webrtc::CodecSpecificInfo>(info ? *info : webrtc::CodecSpecificInfo{});
            // Por repartidor, una tarea con sus salidas.
            std::vector<std::vector<std::shared_ptr<Salida>>> porRep(central->repartidores.size());
            for (auto& s : vivas) porRep[static_cast<std::size_t>(s->repartidor) % porRep.size()].push_back(std::move(s));
            for (std::size_t i = 0; i < porRep.size(); ++i) {
                if (porRep[i].empty()) continue;
                auto lista = std::make_shared<std::vector<std::shared_ptr<Salida>>>(std::move(porRep[i]));
                Repartidor& r = *central->repartidores[i];
                {
                    std::lock_guard<std::mutex> l(r.mu);
                    r.cola.emplace_back([imagen, inf, lista] {
                        const std::int64_t ahora = rtc::TimeMillis();
                        for (auto& s : *lista) {
                            std::lock_guard<std::mutex> ls(s->mu);
                            if (!s->cb || !s->activa || !s->entregando(ahora)) continue;
                            webrtc::EncodedImage copia = *imagen;
                            copia.capture_time_ms_ = rtc::TimeMillis();
                            if (s->indice >= 0) copia.SetSimulcastIndex(s->indice);
                            s->cb->OnEncodedImage(copia, inf.get());
                        }
                    });
                }
                r.cv.notify_one();
            }
        }

        bool iniciar(webrtc::VideoEncoderFactory& f) {
            enc = f.CreateVideoEncoder(formato);
            if (!enc) return false;
            webrtc::VideoCodec c;
            c.codecType = tipo;
            c.width = static_cast<uint16_t>(ancho);
            c.height = static_cast<uint16_t>(alto);
            c.maxFramerate = static_cast<uint32_t>(fps);
            c.startBitrate = c.maxBitrate = static_cast<unsigned>(bps / 1000);
            c.minBitrate = 30;
            c.qpMax = 56;
            c.numberOfSimulcastStreams = 1;
            c.simulcastStream[0].width = c.width;
            c.simulcastStream[0].height = c.height;
            c.simulcastStream[0].maxFramerate = static_cast<float>(fps);
            c.simulcastStream[0].maxBitrate = c.simulcastStream[0].targetBitrate = c.maxBitrate;
            c.simulcastStream[0].minBitrate = 30;
            c.simulcastStream[0].qpMax = 56;
            c.simulcastStream[0].active = true;
            c.mode = webrtc::VideoCodecMode::kRealtimeVideo;
            if (tipo == webrtc::kVideoCodecVP8) {
                *c.VP8() = webrtc::VideoEncoder::GetDefaultVp8Settings();
                // Como el modo real de libwebrtc con simulcast de VP8: tres capas temporales.
                c.VP8()->numberOfTemporalLayers = 3;
                c.simulcastStream[0].numberOfTemporalLayers = 3;
                c.SetScalabilityMode(webrtc::ScalabilityMode::kL1T3);
            } else if (tipo == webrtc::kVideoCodecH264) {
                c.H264()->numberOfTemporalLayers = 1;
                c.simulcastStream[0].numberOfTemporalLayers = 1;
            }
            const webrtc::VideoEncoder::Settings s(webrtc::VideoEncoder::Capabilities(false), 1, 1200);
            if (enc->InitEncode(&c, s) != WEBRTC_VIDEO_CODEC_OK) return false;
            cb.c = this;
            enc->RegisterEncodeCompleteCallback(&cb);
            webrtc::SimulcastRateAllocator asignador(c);
            const auto alloc = asignador.Allocate(webrtc::VideoBitrateAllocationParameters(static_cast<uint32_t>(bps),
                                                                                            static_cast<double>(fps)));
            enc->SetRates(webrtc::VideoEncoder::RateControlParameters(alloc, static_cast<double>(fps)));
            hilo = std::thread([this] { bucle(); });
            return true;
        }

        /// Un cuadro de la Emisora (a tamaño de la fuente). Se saltean los que
        /// sobran para el fps de la capa.
        void cuadro(const webrtc::VideoFrame& f) {
            ++entrados;
            if (fps < fuenteFps && (entrados * fps / fuenteFps) == ((entrados - 1) * fps / fuenteFps)) return;
            std::lock_guard<std::mutex> l(mu);
            pendiente = f;
            hayPendiente = true;
            cv.notify_one();
        }

        void bucle() {
            while (true) {
                webrtc::VideoFrame f = pendiente;
                {
                    std::unique_lock<std::mutex> l(mu);
                    cv.wait(l, [&] { return central->parar || hayPendiente; });
                    if (central->parar) return;
                    f = pendiente;
                    hayPendiente = false;
                }
                auto buf = f.video_frame_buffer();
                if (central->rotular && buf->type() != webrtc::VideoFrameBuffer::Type::kNative) {
                    // El cuadro de la Emisora lo comparten todas las capas: se achica (o se
                    // copia, si es del mismo tamaño) a uno propio y se le estampa su definición.
                    // Una vez por capa distinta y por cuadro, no por invitado.
                    if (!rotuloListo) {
                        rotulo = RotuloCapa(ancho, alto, RotuloCapa::detalle(ancho, alto, fps));
                        rotuloListo = true;
                    }
                    const auto src = buf->ToI420();
                    rtc::scoped_refptr<webrtc::I420Buffer> propio;
                    if (src->width() != ancho || src->height() != alto) {
                        propio = webrtc::I420Buffer::Create(ancho, alto);
                        propio->ScaleFrom(*src);
                    } else {
                        propio = webrtc::I420Buffer::Copy(*src);
                    }
                    rotulo.estampar(propio->MutableDataY(), propio->StrideY(), propio->MutableDataU(), propio->StrideU(),
                                    propio->MutableDataV(), propio->StrideV());
                    buf = propio;
                } else if (buf->width() != ancho || buf->height() != alto) {
                    buf = buf->Scale(ancho, alto);
                }
                const webrtc::VideoFrame escalado = webrtc::VideoFrame::Builder()
                                                        .set_video_frame_buffer(buf)
                                                        .set_timestamp_us(f.timestamp_us())
                                                        .set_timestamp_rtp(static_cast<uint32_t>(f.timestamp_us() * 90 / 1000))
                                                        .build();
                std::vector<webrtc::VideoFrameType> tipos = {pideClave.exchange(false) ? webrtc::VideoFrameType::kVideoFrameKey
                                                                                   : webrtc::VideoFrameType::kVideoFrameDelta};
                enc->Encode(escalado, &tipos);
                ++codificados;
            }
        }

        void pedirClave() {
            const std::int64_t ahora = rtc::TimeMillis();
            std::lock_guard<std::mutex> l(mu);
            if (ahora - ultimaClaveMs < 1000) return; // muchos pedidos juntos (cada suscriptor nuevo pide uno): uno por segundo
            ultimaClaveMs = ahora;
            pideClave = true;
        }
    };

    std::mutex mu;
    std::map<std::string, std::shared_ptr<Codificacion>> codificaciones;
    std::unique_ptr<webrtc::VideoEncoderFactory> reales = codificadoresDelSistema();

    std::shared_ptr<Codificacion> codificacion(webrtc::VideoCodecType tipo, const webrtc::SdpVideoFormat& formato, int fAncho,
                                               int fAlto, int fFps, int ancho, int alto, int fps, int bps) {
        const std::string clave = formato.ToString() + "|" + std::to_string(fAncho) + "x" + std::to_string(fAlto) + "@" +
                                  std::to_string(fFps) + ">" + std::to_string(ancho) + "x" + std::to_string(alto) + "@" +
                                  std::to_string(fps) + "/" + std::to_string(bps);
        std::lock_guard<std::mutex> l(mu);
        auto& c = codificaciones[clave];
        if (!c) {
            c = std::make_shared<Codificacion>();
            c->clave = clave;
            c->tipo = tipo;
            c->formato = formato;
            c->fuenteAncho = fAncho;
            c->fuenteAlto = fAlto;
            c->fuenteFps = fFps;
            c->ancho = ancho;
            c->alto = alto;
            c->fps = fps;
            c->bps = bps;
            c->central = this;
            if (!c->iniciar(*reales)) {
                codificaciones.erase(clave);
                return nullptr;
            }
        }
        return c;
    }

    void cuadro(int ancho, int alto, int fps, const webrtc::VideoFrame& f) {
        std::vector<std::shared_ptr<Codificacion>> cs;
        {
            std::lock_guard<std::mutex> l(mu);
            for (auto& [k, c] : codificaciones)
                if (c->fuenteAncho == ancho && c->fuenteAlto == alto && c->fuenteFps == fps) cs.push_back(c);
        }
        for (auto& c : cs) c->cuadro(f);
    }

    // --- Audio -----------------------------------------------------------------------
    struct Audio {
        std::mutex mu;
        std::unique_ptr<webrtc::AudioEncoder> enc;
        GeneradorAudio gen;
        std::int64_t ultimoBloque = -1;
        rtc::Buffer paquete;
        int bps = 0;
        std::uint32_t ts = 0;
        std::unique_ptr<webrtc::AudioEncoder> encSilencio; ///< para el paquete de silencio (una vez)
        rtc::Buffer silencio;

        /// El paquete del bloque `bloque` (cada uno de `n10` × 10 ms); `callado`: el de silencio.
        void paqueteDe(std::int64_t bloque, std::size_t n10, bool callado, rtc::Buffer& out) {
            std::lock_guard<std::mutex> l(mu);
            if (callado && encSilencio) {
                if (silencio.size() == 0) {
                    // Opus de silencio digital: medio segundo para que se asiente, y el último.
                    const std::int16_t ceros[GeneradorAudio::kMuestras10ms] = {};
                    std::uint32_t t = 0;
                    rtc::Buffer p;
                    for (int i = 0; i < 50; ++i) {
                        p.Clear();
                        encSilencio->Encode(t, rtc::ArrayView<const int16_t>(ceros, GeneradorAudio::kMuestras10ms), &p);
                        t += GeneradorAudio::kMuestras10ms;
                        if (p.size() > 0) silencio.SetData(p.data(), p.size());
                    }
                }
                out.AppendData(silencio.data(), silencio.size());
                return;
            }
            if (bloque > ultimoBloque) {
                ultimoBloque = bloque;
                paquete.Clear();
                std::int16_t pcm[GeneradorAudio::kMuestras10ms];
                for (std::size_t i = 0; i < n10 * 2 && paquete.size() == 0; ++i) {
                    gen.siguiente(pcm);
                    enc->Encode(ts, rtc::ArrayView<const int16_t>(pcm, GeneradorAudio::kMuestras10ms), &paquete);
                    ts += GeneradorAudio::kMuestras10ms;
                }
            }
            out.AppendData(paquete.data(), paquete.size());
        }
    };
    std::map<std::string, std::shared_ptr<Audio>> audios;
    rtc::scoped_refptr<webrtc::AudioEncoderFactory> audioReal = webrtc::CreateBuiltinAudioEncoderFactory();

    std::shared_ptr<Audio> audio(const webrtc::SdpAudioFormat& f, int pt) {
        const std::string clave = f.name + "/" + std::to_string(f.clockrate_hz) + "/" + std::to_string(f.num_channels);
        std::lock_guard<std::mutex> l(mu);
        auto& a = audios[clave];
        if (!a) {
            a = std::make_shared<Audio>();
            a->enc = audioReal->MakeAudioEncoder(pt, f, absl::nullopt);
            a->encSilencio = audioReal->MakeAudioEncoder(pt, f, absl::nullopt);
            if (!a->enc) {
                audios.erase(clave);
                return nullptr;
            }
            a->enc->OnReceivedTargetAudioBitrate(48000); // AudioPresets.music del SDK
        }
        return a;
    }
};

namespace {

/// El «codificador» de cada participante en modo compartido. Las codificaciones se
/// anotan con el tamaño de los cuadros que de verdad le llegan (la baja del gateway sale
/// de una fuente de 720p achicada a 180p: el tamaño de la capa no es el de la fuente).
/// Una capa sale solo si libwebrtc la tiene prendida: activa en los parámetros, con
/// bitrate y con cuadros llegando (con una sola capa pausada libwebrtc no llama a
/// SetRates con cero: deja de pasar cuadros; sin cuadros en 1 s, la salida se calla).
class ProxyVideo : public webrtc::VideoEncoder {
   public:
    ProxyVideo(std::shared_ptr<Central::Impl> c, webrtc::SdpVideoFormat f) : c_(std::move(c)), formato_(std::move(f)) {
        rep_ = c_->proximoRep.fetch_add(1);
    }
    ~ProxyVideo() override { Release(); }

    int InitEncode(const webrtc::VideoCodec* codec, const Settings&) override {
        Release();
        codec_ = *codec;
        const int n = std::max<int>(1, codec->numberOfSimulcastStreams);
        conRates_.assign(static_cast<std::size_t>(n), true);
        hayCodec_ = true;
        return WEBRTC_VIDEO_CODEC_OK;
    }
    int32_t RegisterEncodeCompleteCallback(webrtc::EncodedImageCallback* cb) override {
        cb_ = cb;
        for (auto& c : capas_) {
            std::lock_guard<std::mutex> l(c.salida->mu);
            c.salida->cb = cb;
        }
        return 0;
    }
    int32_t Release() override {
        for (auto& c : capas_) {
            std::lock_guard<std::mutex> l(c.salida->mu);
            c.salida->cb = nullptr;
        }
        capas_.clear();
        fuenteAncho_ = fuenteAlto_ = 0;
        return 0;
    }
    int32_t Encode(const webrtc::VideoFrame& f, const std::vector<webrtc::VideoFrameType>* tipos) override {
        // El cuadro no se usa (lo que sale lo pone la Central): marca que la capa sigue
        // prendida, da el tamaño de la fuente y trae los pedidos de keyframe.
        if (!hayCodec_) return WEBRTC_VIDEO_CODEC_UNINITIALIZED;
        if (capas_.empty() || f.width() != fuenteAncho_ || f.height() != fuenteAlto_)
            if (!anotar(f.width(), f.height())) return WEBRTC_VIDEO_CODEC_ERROR;
        const std::int64_t ahora = rtc::TimeMillis();
        for (std::size_t i = 0; i < capas_.size(); ++i) {
            Capa& c = capas_[i];
            const bool clave = tipos && i < tipos->size() && (*tipos)[i] == webrtc::VideoFrameType::kVideoFrameKey;
            const bool antes = c.salida->entregando(ahora);
            c.salida->ultimoCuadroMs.store(ahora, std::memory_order_relaxed);
            if (clave || (!antes && c.salida->entregando(ahora))) c.cod->pedirClave();
        }
        return WEBRTC_VIDEO_CODEC_OK;
    }
    void SetRates(const RateControlParameters& p) override {
        // Dynacast y control de congestión: una capa sin bitrate no se entrega.
        for (std::size_t i = 0; i < conRates_.size(); ++i)
            conRates_[i] = p.bitrate.GetSpatialLayerSum(conRates_.size() > 1 ? i : 0) > 0;
        for (std::size_t i = 0; i < capas_.size(); ++i) {
            std::lock_guard<std::mutex> l(capas_[i].salida->mu);
            const bool activa = capas_[i].activaCodec && conRates_[i];
            if (activa && !capas_[i].salida->activa) capas_[i].cod->pedirClave();
            capas_[i].salida->activa = activa;
        }
    }
    EncoderInfo GetEncoderInfo() const override {
        EncoderInfo i;
        i.supports_simulcast = true;
        i.implementation_name = "hinchada-compartido";
        i.is_hardware_accelerated = true; // que libwebrtc no lo achique por «CPU»
        i.scaling_settings = ScalingSettings(ScalingSettings::kOff);
        i.has_trusted_rate_controller = true;
        return i;
    }

   private:
    bool anotar(int fAncho, int fAlto) {
        Release();
        fuenteAncho_ = fAncho;
        fuenteAlto_ = fAlto;
        const webrtc::VideoCodec* codec = &codec_;
        const int n = std::max<int>(1, codec->numberOfSimulcastStreams);
        const bool simul = codec->numberOfSimulcastStreams > 1;
        for (int i = 0; i < n; ++i) {
            const auto& ss = codec->simulcastStream[i];
            const bool hayStream = codec->numberOfSimulcastStreams >= 1;
            const int ancho = hayStream && ss.width ? ss.width : codec->width;
            const int alto = hayStream && ss.height ? ss.height : codec->height;
            const int fps = static_cast<int>(hayStream && ss.maxFramerate > 0 ? ss.maxFramerate : codec->maxFramerate);
            const int bps = static_cast<int>((hayStream && ss.maxBitrate ? ss.maxBitrate : codec->maxBitrate) * 1000);
            auto cod = c_->codificacion(codec->codecType, formato_, fAncho, fAlto, fuenteFps(codec), ancho, alto, std::max(1, fps),
                                        std::max(30000, bps));
            if (!cod) return false;
            auto s = std::make_shared<Salida>();
            s->indice = simul ? i : -1;
            s->repartidor = rep_;
            const bool activaCodec = !hayStream || ss.active; // también con una sola capa (la alta o la baja del gateway)
            s->activa = activaCodec && conRates_[static_cast<std::size_t>(i)];
            s->cb = cb_;
            s->ultimoCuadroMs.store(rtc::TimeMillis());
            {
                std::lock_guard<std::mutex> l(cod->mu);
                cod->salidas.push_back(s);
            }
            cod->pedirClave();
            capas_.push_back({cod, s, activaCodec});
        }
        return true;
    }
    static int fuenteFps(const webrtc::VideoCodec* codec) {
        int f = static_cast<int>(codec->maxFramerate);
        for (int i = 0; i < codec->numberOfSimulcastStreams; ++i)
            f = std::max(f, static_cast<int>(codec->simulcastStream[i].maxFramerate));
        return std::max(1, f);
    }
    struct Capa {
        std::shared_ptr<Central::Impl::Codificacion> cod;
        std::shared_ptr<Salida> salida;
        bool activaCodec = true;
    };
    std::shared_ptr<Central::Impl> c_;
    webrtc::SdpVideoFormat formato_;
    webrtc::EncodedImageCallback* cb_ = nullptr;
    webrtc::VideoCodec codec_;
    bool hayCodec_ = false;
    std::vector<bool> conRates_;
    int fuenteAncho_ = 0, fuenteAlto_ = 0;
    std::vector<Capa> capas_;
    int rep_ = 0;
};

class FabricaProxyVideo : public webrtc::VideoEncoderFactory {
   public:
    explicit FabricaProxyVideo(std::shared_ptr<Central::Impl> c) : c_(std::move(c)) {}
    std::vector<webrtc::SdpVideoFormat> GetSupportedFormats() const override { return c_->reales->GetSupportedFormats(); }
    std::unique_ptr<webrtc::VideoEncoder> CreateVideoEncoder(const webrtc::SdpVideoFormat& f) override {
        return std::make_unique<ProxyVideo>(c_, f);
    }

   private:
    std::shared_ptr<Central::Impl> c_;
};

/// El codificador de audio de cada participante en los modos compartido y grabado: no
/// codifica; cada paquete lo da `paquete` (el mismo para todos en ese bloque de tiempo).
class ProxyAudio : public webrtc::AudioEncoder {
   public:
    ProxyAudio(std::unique_ptr<webrtc::AudioEncoder> propio, PaqueteAudio paquete, int pt)
        : propio_(std::move(propio)), paquete_(std::move(paquete)), pt_(pt) {}
    int SampleRateHz() const override { return propio_->SampleRateHz(); }
    size_t NumChannels() const override { return propio_->NumChannels(); }
    int RtpTimestampRateHz() const override { return propio_->RtpTimestampRateHz(); }
    size_t Num10MsFramesInNextPacket() const override { return propio_->Num10MsFramesInNextPacket(); }
    size_t Max10MsFramesInAPacket() const override { return propio_->Max10MsFramesInAPacket(); }
    int GetTargetBitrate() const override { return propio_->GetTargetBitrate(); }
    void Reset() override { n_ = 0; }
    bool SetFec(bool e) override { return propio_->SetFec(e); }
    bool SetDtx(bool e) override { return propio_->SetDtx(e); }
    bool GetDtx() const override { return propio_->GetDtx(); }
    void OnReceivedUplinkBandwidth(int bps, absl::optional<int64_t> p) override { propio_->OnReceivedUplinkBandwidth(bps, p); }
    void OnReceivedUplinkAllocation(webrtc::BitrateAllocationUpdate u) override { propio_->OnReceivedUplinkAllocation(u); }
    void OnReceivedOverhead(size_t b) override { propio_->OnReceivedOverhead(b); }
    absl::optional<std::pair<webrtc::TimeDelta, webrtc::TimeDelta>> GetFrameLengthRange() const override {
        return propio_->GetFrameLengthRange();
    }

   protected:
    EncodedInfo EncodeImpl(uint32_t ts, rtc::ArrayView<const int16_t> pcm, rtc::Buffer* out) override {
        if (n_ == 0) {
            primerTs_ = ts;
            callado_ = true;
        }
        // Silencio digital = el participante calla (FuenteAudio): va el paquete de silencio.
        for (const int16_t m : pcm)
            if (m != 0) {
                callado_ = false;
                break;
            }
        const std::size_t n10 = std::max<std::size_t>(1, propio_->Num10MsFramesInNextPacket());
        if (++n_ < n10) return {};
        n_ = 0;
        const std::int64_t bloque = rtc::TimeMillis() / static_cast<std::int64_t>(10 * n10);
        const std::size_t antes = out->size();
        paquete_(bloque, n10, callado_, *out);
        EncodedInfo i;
        i.encoded_bytes = out->size() - antes;
        i.encoded_timestamp = primerTs_;
        i.payload_type = pt_;
        i.encoder_type = webrtc::AudioEncoder::CodecType::kOpus;
        i.speech = !callado_;
        return i;
    }

   private:
    std::unique_ptr<webrtc::AudioEncoder> propio_;
    PaqueteAudio paquete_;
    int pt_;
    std::size_t n_ = 0;
    uint32_t primerTs_ = 0;
    bool callado_ = true;
};

class FabricaProxyAudio : public webrtc::AudioEncoderFactory {
   public:
    explicit FabricaProxyAudio(ProveedorAudio p) : p_(std::move(p)), real_(webrtc::CreateBuiltinAudioEncoderFactory()) {}
    std::vector<webrtc::AudioCodecSpec> GetSupportedEncoders() override { return real_->GetSupportedEncoders(); }
    absl::optional<webrtc::AudioCodecInfo> QueryAudioEncoder(const webrtc::SdpAudioFormat& f) override {
        return real_->QueryAudioEncoder(f);
    }
    std::unique_ptr<webrtc::AudioEncoder> MakeAudioEncoder(int pt, const webrtc::SdpAudioFormat& f,
                                                           absl::optional<webrtc::AudioCodecPairId> id) override {
        auto propio = real_->MakeAudioEncoder(pt, f, id);
        if (!propio || f.name != "opus") return propio; // solo Opus se comparte
        auto paquete = p_(f, pt);
        if (!paquete) return propio;
        return std::make_unique<ProxyAudio>(std::move(propio), std::move(paquete), pt);
    }

   private:
    ProveedorAudio p_;
    rtc::scoped_refptr<webrtc::AudioEncoderFactory> real_;
};

} // namespace

Central::Central(Emisora& e, bool rotular) : d_(std::make_shared<Impl>(e, rotular)) {
    d_->arrancarRepartidores();
    std::weak_ptr<Impl> w = d_;
    e.escuchar([w](int ancho, int alto, int fps, const webrtc::VideoFrame& f) {
        if (auto d = w.lock()) d->cuadro(ancho, alto, fps, f);
    });
}

Central::~Central() {
    d_->emisora.escuchar({});
    d_->parar = true;
    for (auto& r : d_->repartidores) {
        r->cv.notify_all();
        r->hilo.join();
    }
    std::lock_guard<std::mutex> l(d_->mu);
    for (auto& [k, c] : d_->codificaciones) {
        c->cv.notify_all();
        if (c->hilo.joinable()) c->hilo.join();
        c->enc->Release();
    }
}

std::unique_ptr<webrtc::VideoEncoderFactory> Central::fabricaVideo() { return std::make_unique<FabricaProxyVideo>(d_); }

rtc::scoped_refptr<webrtc::AudioEncoderFactory> Central::fabricaAudio() {
    std::weak_ptr<Impl> w = d_;
    return fabricaAudioDePaso([w](const webrtc::SdpAudioFormat& f, int pt) -> PaqueteAudio {
        auto d = w.lock();
        auto a = d ? d->audio(f, pt) : nullptr;
        if (!a) return {};
        return [a](std::int64_t bloque, std::size_t n10, bool callado, rtc::Buffer& out) {
            a->paqueteDe(bloque, n10, callado, out);
        };
    });
}

rtc::scoped_refptr<webrtc::AudioEncoderFactory> fabricaAudioDePaso(ProveedorAudio p) {
    return rtc::make_ref_counted<FabricaProxyAudio>(std::move(p));
}

int Central::codificaciones() const {
    std::lock_guard<std::mutex> l(d_->mu);
    return static_cast<int>(d_->codificaciones.size());
}

// ============================================================================
// Fabrica
// ============================================================================

Fabrica::Fabrica(int indice, const AjustesRtc& a, Central* central) : indice_(indice) {
    static std::once_flag ssl;
    std::call_once(ssl, [] {
        rtc::LogMessage::LogToDebug(rtc::LS_NONE);
        rtc::InitializeSSL();
    });
    red_ = rtc::Thread::CreateWithSocketServer();
    trabajo_ = rtc::Thread::Create();
    senal_ = rtc::Thread::Create();
    red_->SetName("hinchada-red-" + std::to_string(indice), nullptr);
    trabajo_->SetName("hinchada-trabajo-" + std::to_string(indice), nullptr);
    senal_->SetName("hinchada-senal-" + std::to_string(indice), nullptr);
    red_->Start();
    trabajo_->Start();
    senal_->Start();
    const bool decodAudio = a.decodificarAudio;
    auto adm = trabajo_->BlockingCall(
        [decodAudio] { return rtc::scoped_refptr<webrtc::AudioDeviceModule>(rtc::make_ref_counted<AdmMudo>(decodAudio)); });
    std::unique_ptr<webrtc::VideoEncoderFactory> codif;
    rtc::scoped_refptr<webrtc::AudioEncoderFactory> codifAudio;
    if (a.grabado) {
        codif = a.grabado->fabricaVideo();
        codifAudio = a.grabado->fabricaAudio();
    } else if (a.compartido && central) {
        codif = central->fabricaVideo();
        codifAudio = central->fabricaAudio();
    } else {
        codif = std::make_unique<FabricaReal>(a.rotuloCapa);
        codifAudio = webrtc::CreateBuiltinAudioEncoderFactory();
    }
    pcf_ = webrtc::CreatePeerConnectionFactory(red_.get(), trabajo_.get(), senal_.get(), adm, codifAudio,
                                               webrtc::CreateBuiltinAudioDecoderFactory(), std::move(codif),
                                               std::make_unique<FabricaDecodificadores>(a.decodificarPct),
                                               rtc::make_ref_counted<MezcladorMuestreo>(a.decodificarAudio ? a.decodificarPct : 0),
                                               nullptr /* sin procesamiento de audio */);
}

Fabrica::~Fabrica() {
    pcf_ = nullptr;
    senal_->Stop();
    trabajo_->Stop();
    red_->Stop();
}

void Fabrica::tarea(std::function<void()> f) { senal_->PostTask([f = std::move(f)] { f(); }); }

void Fabrica::tareaEn(int ms, std::function<void()> f) {
    senal_->PostDelayedTask([f = std::move(f)] { f(); }, webrtc::TimeDelta::Millis(ms));
}

std::uint64_t Fabrica::descartados() { return g_descartados.load(); }

// ============================================================================
// Recepción y estadísticas
// ============================================================================

void SumideroVideo::OnFrame(const webrtc::VideoFrame& f) {
    if (cuadros_.fetch_add(1, std::memory_order_relaxed) == 0)
        primero_.store(std::chrono::steady_clock::now().time_since_epoch().count(), std::memory_order_relaxed);
    ancho_.store(f.width(), std::memory_order_relaxed);
    alto_.store(f.height(), std::memory_order_relaxed);
}

void EstadoStats::leer(const webrtc::RTCStatsReport& r, MuestraParticipante& m,
                       const std::function<std::string(const std::string&, const std::string&)>& pistaDeMid,
                       const std::function<std::string(const std::string&)>& pistaLocal,
                       const std::function<std::int64_t(const std::string&)>& decodificados,
                       const std::function<std::string(const std::string&)>& publicadorDe,
                       const std::function<std::string(const std::string&)>& ridDeMid) {
    const double t = static_cast<double>(r.timestamp().us()) / 1e6;
    const double dt = tPrevio_ > 0 ? t - tPrevio_ : 0;
    tPrevio_ = t;
    const auto delta = [&](const std::string& id, double Previo::*campo, double ahora) {
        Previo& p = previos_[id];
        const double d = ahora - p.*campo;
        p.*campo = ahora;
        return d < 0 ? 0 : d;
    };
    const auto tasa = [&](double d) { return dt > 0 ? d / dt : 0; };
    const bool hayDt = dt > 0.2;
    // El códec negociado de cada stream (el «codec» que apunta cada outbound/inbound-rtp)
    // y los de video de cada sentido (los que ya mandaron o recibieron algo).
    const auto codecDe = [&](const webrtc::RTCStatsReport& rep, const absl::optional<std::string>& id) {
        if (!id) return std::string();
        const auto* c = rep.GetAs<webrtc::RTCCodecStats>(*id);
        return c ? etiquetaCodec(c->mime_type.value_or(""), c->sdp_fmtp_line.value_or("")) : std::string();
    };
    std::set<std::string> subida, bajada;
    // Une los de esta conexión con los que ya tiene la muestra (LiveKit v0: dos conexiones).
    const auto unir = [](std::string& lista, std::set<std::string> nuevos) {
        std::size_t p = 0;
        while (p < lista.size()) {
            const std::size_t fin = std::min(lista.find(" + ", p), lista.size());
            nuevos.insert(lista.substr(p, fin - p));
            p = fin + 3;
        }
        nuevos.erase(std::string());
        lista.clear();
        for (const auto& n : nuevos) lista += (lista.empty() ? "" : " + ") + n;
    };

    // Transporte: lo que entra y sale de verdad (incluye RTCP, retransmisiones, DTLS…).
    for (const auto* tr : r.GetStatsOfType<webrtc::RTCTransportStats>()) {
        const double sb = delta(tr->id() + "/s", &Previo::bytes, static_cast<double>(tr->bytes_sent.value_or(0)));
        const double rb = delta(tr->id() + "/r", &Previo::bytes, static_cast<double>(tr->bytes_received.value_or(0)));
        if (hayDt) {
            m.subidaKbps += tasa(sb) * 8 / 1000;
            m.bajadaKbps += tasa(rb) * 8 / 1000;
        }
        if (tr->selected_candidate_pair_id) {
            if (const auto* par = r.GetAs<webrtc::RTCIceCandidatePairStats>(*tr->selected_candidate_pair_id)) {
                if (par->current_round_trip_time) m.rttMs = std::max(m.rttMs, *par->current_round_trip_time * 1000);
                if (par->available_outgoing_bitrate)
                    m.bweSalidaKbps = std::max(m.bweSalidaKbps, 0.0) + *par->available_outgoing_bitrate / 1000;
                // Por dónde va: el candidato local elegido (relay/udp, relay/tcp, host…).
                if (par->local_candidate_id)
                    if (const auto* lc = r.GetAs<webrtc::RTCLocalIceCandidateStats>(*par->local_candidate_id)) {
                        std::string cam = lc->candidate_type.value_or("");
                        if (cam == "relay" && lc->relay_protocol) cam += "/" + *lc->relay_protocol;
                        if (!cam.empty()) m.camino = cam;
                    }
            }
        }
    }
    // Lo que se manda, por capa.
    for (const auto* o : r.GetStatsOfType<webrtc::RTCOutboundRtpStreamStats>()) {
        StreamSalida s;
        s.tipo = o->kind.value_or("");
        s.rid = o->rid.value_or("");
        if (s.rid.empty() && ridDeMid && o->mid) s.rid = ridDeMid(*o->mid);
        s.activo = o->active.value_or(true);
        std::string track;
        if (o->media_source_id)
            if (const auto* ms = r.GetAs<webrtc::RTCMediaSourceStats>(*o->media_source_id)) track = ms->track_identifier.value_or("");
        s.pista = pistaLocal(track);
        s.codec = codecDe(r, o->codec_id);
        if (s.tipo == "video" && o->bytes_sent.value_or(0) > 0) subida.insert(s.codec);
        const double b = delta(o->id(), &Previo::bytes,
                               static_cast<double>(o->bytes_sent.value_or(0) + o->header_bytes_sent.value_or(0)));
        const double fs = delta(o->id(), &Previo::cuadros, static_cast<double>(o->frames_sent.value_or(0)));
        const double fe = delta(o->id(), &Previo::cuadros2, static_cast<double>(o->frames_encoded.value_or(0)));
        const double pli = delta(o->id(), &Previo::pli, static_cast<double>(o->pli_count.value_or(0)));
        const double nack = delta(o->id(), &Previo::nack, static_cast<double>(o->nack_count.value_or(0)));
        if (!hayDt) continue;
        s.kbps = tasa(b) * 8 / 1000;
        s.fps = tasa(fs);
        s.fpsCodificados = tasa(fe);
        s.ancho = static_cast<int>(o->frame_width.value_or(0));
        s.alto = static_cast<int>(o->frame_height.value_or(0));
        s.limitacion = o->quality_limitation_reason.value_or("");
        if (s.limitacion == "none") s.limitacion.clear();
        s.pli = static_cast<std::uint32_t>(pli);
        s.nack = static_cast<std::uint32_t>(nack);
        if (o->remote_id)
            if (const auto* ri = r.GetAs<webrtc::RTCRemoteInboundRtpStreamStats>(*o->remote_id)) {
                if (ri->round_trip_time) s.rttMs = *ri->round_trip_time * 1000;
                if (ri->fraction_lost) s.perdidaPct = *ri->fraction_lost * 100;
            }
        m.salidas.push_back(std::move(s));
    }
    // Lo que llega, por pista.
    for (const auto* in : r.GetStatsOfType<webrtc::RTCInboundRtpStreamStats>()) {
        StreamEntrada e;
        e.tipo = in->kind.value_or("");
        const std::string track = in->track_identifier.value_or("");
        e.pista = pistaDeMid(in->mid.value_or(""), track);
        e.de = publicadorDe(e.pista);
        e.codec = codecDe(r, in->codec_id);
        if (e.tipo == "video" && in->packets_received.value_or(0) > 0) bajada.insert(e.codec);
        const double b = delta(in->id(), &Previo::bytes,
                               static_cast<double>(in->bytes_received.value_or(0) + in->header_bytes_received.value_or(0)));
        const double pq = delta(in->id(), &Previo::paquetes, static_cast<double>(in->packets_received.value_or(0)));
        const double pe = delta(in->id(), &Previo::perdidos, static_cast<double>(in->packets_lost.value_or(0)));
        const double fr = delta(in->id(), &Previo::cuadros, static_cast<double>(in->frames_received.value_or(0)));
        const double fz = delta(in->id(), &Previo::congel, static_cast<double>(in->freeze_count.value_or(0)));
        const double oc = delta(in->id(), &Previo::ocultas, static_cast<double>(in->concealed_samples.value_or(0)));
        const double mu = delta(in->id(), &Previo::muestras, static_cast<double>(in->total_samples_received.value_or(0)));
        // Los cuadros que salieron del decodificador los cuenta el sumidero (si hay).
        const std::int64_t dec = decodificados(track);
        Previo& pv = previos_[in->id()];
        const double dd = dec >= 0 && pv.decod >= 0 ? static_cast<double>(dec) - pv.decod : 0;
        pv.decod = dec >= 0 ? static_cast<double>(dec) : -1;
        if (!hayDt) continue;
        e.kbps = tasa(b) * 8 / 1000;
        e.paquetes = static_cast<std::int64_t>(pq);
        e.perdidos = static_cast<std::int64_t>(pe);
        if (in->jitter) e.jitterMs = *in->jitter * 1000;
        // La edad de lo que suena (o se ve) ahora: el reloj NTP del que manda (por sus RTCP SR)
        // del cuadro que se reproduce, contra el de esta máquina. Vale con el servidor en la
        // misma máquina (o con los relojes sincronizados): de la captura en el servidor a acá.
        if (in->estimated_playout_timestamp && *in->estimated_playout_timestamp > 0) {
            const double edad = static_cast<double>(webrtc::Clock::GetRealTimeClock()->CurrentNtpInMilliseconds()) -
                                *in->estimated_playout_timestamp;
            if (edad > -1000 && edad < 60000) e.edadMs = edad;
        }
        if (e.tipo == "video") {
            e.fps = tasa(fr);
            e.fpsDecodificados = dec >= 0 ? tasa(std::max(0.0, dd)) : tasa(delta(in->id() + "/d", &Previo::cuadros,
                                                                                static_cast<double>(in->frames_decoded.value_or(0))));
            e.decodifica = dec >= 0 ? true : in->frames_decoded.value_or(0) > 0;
            e.ancho = static_cast<int>(in->frame_width.value_or(0));
            e.alto = static_cast<int>(in->frame_height.value_or(0));
            e.congelamientos = static_cast<std::uint32_t>(fz);
            // Lo que este receptor pidió (retransmisiones, cuadros clave) y cuánto retiene el
            // jitter buffer por cuadro, en el intervalo.
            e.nackEnviados = static_cast<std::uint32_t>(delta(in->id(), &Previo::nack, static_cast<double>(in->nack_count.value_or(0))));
            e.pliEnviados = static_cast<std::uint32_t>(delta(in->id(), &Previo::pli, static_cast<double>(in->pli_count.value_or(0))));
            const double jbd = delta(in->id() + "/jb", &Previo::bytes, in->jitter_buffer_delay.value_or(0));
            const double jbe = delta(in->id() + "/jb", &Previo::paquetes,
                                     static_cast<double>(in->jitter_buffer_emitted_count.value_or(0)));
            if (jbe > 0) e.bufferMs = 1000.0 * jbd / jbe;
            e.cortado = fz > 0 || (e.fps > 1 && e.decodifica && e.fpsDecodificados < 0.5);
        } else {
            if (in->audio_level && *in->audio_level > 0) e.nivelDb = 20 * std::log10(*in->audio_level);
            e.ocultamientoPct = mu > 0 ? 100.0 * oc / mu : 0;
            e.cortado = mu > 0 && oc / mu > 0.5;
        }
        m.entradas.push_back(std::move(e));
    }
    unir(m.codecSubida, std::move(subida));
    unir(m.codecBajada, std::move(bajada));
}

webrtc::PeerConnectionInterface::RTCConfiguration configuracionPc(
    const std::vector<webrtc::PeerConnectionInterface::IceServer>& ice, bool soloRelay) {
    webrtc::PeerConnectionInterface::RTCConfiguration c;
    c.sdp_semantics = webrtc::SdpSemantics::kUnifiedPlan;
    c.bundle_policy = webrtc::PeerConnectionInterface::kBundlePolicyMaxBundle;
    c.rtcp_mux_policy = webrtc::PeerConnectionInterface::kRtcpMuxPolicyRequire;
    c.continual_gathering_policy = webrtc::PeerConnectionInterface::GATHER_CONTINUALLY; // como el SDK
    // Un socket UDP por conexión y por interfaz: con cientos de participantes por
    // proceso, cada descriptor cuenta (en macOS libwebrtc usa select(): tope 1024).
    c.tcp_candidate_policy = webrtc::PeerConnectionInterface::kTcpCandidatePolicyDisabled;
    c.max_ipv6_networks = 0;
    c.servers = ice;
    if (soloRelay) c.type = webrtc::PeerConnectionInterface::kRelay;
    return c;
}

void preferirCodec(webrtc::PeerConnectionFactoryInterface* pcf, webrtc::RtpTransceiverInterface* t, cricket::MediaType tipo,
                   const std::string& codec) {
    const auto caps = pcf->GetRtpSenderCapabilities(tipo);
    std::string buscado = codec;
    std::transform(buscado.begin(), buscado.end(), buscado.begin(), ::tolower);
    const auto nombre = [](const webrtc::RtpCodecCapability& c) {
        std::string n = c.name;
        std::transform(n.begin(), n.end(), n.begin(), ::tolower);
        return n;
    };
    const auto param = [](const webrtc::RtpCodecCapability& c, const char* k) {
        const auto it = c.parameters.find(k);
        return it == c.parameters.end() ? std::string() : it->second;
    };
    // H.264: exactamente «constrained baseline» 42e01f con packetization-mode 1 (el que
    // prefiere el gateway y el del grabado); los otros perfiles van después, con el
    // resto. Si no está ese, cualquier H.264.
    const auto exacto = [&](const webrtc::RtpCodecCapability& c) {
        return buscado != "h264" || (param(c, "profile-level-id") == "42e01f" && param(c, "packetization-mode") == "1");
    };
    bool hayExacto = false;
    for (const auto& c : caps.codecs)
        if (nombre(c) == buscado && exacto(c)) hayExacto = true;
    std::vector<webrtc::RtpCodecCapability> primero, resto;
    for (const auto& c : caps.codecs) (nombre(c) == buscado && (!hayExacto || exacto(c)) ? primero : resto).push_back(c);
    if (primero.empty()) {
        // Sin codificador de ese codec en esta máquina (H.264 en Linux y en Windows, en
        // todos los modos): libwebrtc usa el primero que tenga (VP8). Se avisa una vez.
        static std::atomic<bool> avisado{false};
        if (tipo == cricket::MEDIA_TYPE_VIDEO && !avisado.exchange(true))
            std::fprintf(stderr, "hinchada: no hay codificador %s en esta máquina: el video sale en el que haya (VP8)\n",
                         codec.c_str());
        return;
    }
    primero.insert(primero.end(), resto.begin(), resto.end());
    t->SetCodecPreferences(primero);
}

} // namespace hinchada
