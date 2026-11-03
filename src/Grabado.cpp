// ============================================================================
// src/Grabado.cpp — ver Grabado.hpp
// ============================================================================
#include "Grabado.hpp"

#include "Generadores.hpp"
#include "Plataforma.hpp"
#include "Rtc.hpp"

#include "api/audio_codecs/builtin_audio_encoder_factory.h"
#include "api/make_ref_counted.h"
#include "api/video/encoded_image.h"
#include "api/video/i420_buffer.h"
#include "api/video/video_bitrate_allocation.h"
#include "api/video/video_frame.h"
#include "api/video_codecs/video_encoder.h"
#include "modules/video_coding/codecs/interface/common_constants.h"
#include "modules/video_coding/include/video_codec_interface.h"
#include "modules/video_coding/include/video_error_codes.h"
#include "modules/video_coding/utility/simulcast_rate_allocator.h"
#include "rtc_base/time_utils.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <mutex>

namespace hinchada {
namespace {

std::atomic<std::uint64_t> g_saltos{0}, g_cambios{0};
/// El ritmo de lo que se entrega: cuánto se aparta cada intervalo entre cuadros de una
/// capa a fps completo de su período (en ms, 0..500), de todos los participantes.
std::array<std::atomic<std::uint64_t>, 501> g_ritmo{};

bool depurar() {
    static const bool d = std::getenv("HINCHADA_DEPURAR") != nullptr;
    return d;
}

std::string mayus(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

webrtc::VideoCodecType tipoDe(const std::string& codec) {
    const std::string c = mayus(codec);
    if (c == "H264") return webrtc::kVideoCodecH264;
    if (c == "VP9") return webrtc::kVideoCodecVP9;
    if (c == "AV1") return webrtc::kVideoCodecAV1;
    return webrtc::kVideoCodecVP8;
}

/// El formato con que se graba cada codec: VP8 tal cual; H.264 en «constrained
/// baseline» (42e01f, el que ofrecen todos) y packetization-mode 1.
absl::optional<webrtc::SdpVideoFormat> formatoPara(const std::vector<webrtc::SdpVideoFormat>& fs, const std::string& codec) {
    absl::optional<webrtc::SdpVideoFormat> primero;
    for (const auto& f : fs) {
        if (mayus(f.name) != mayus(codec)) continue;
        if (!primero) primero = f;
        if (mayus(codec) != "H264") return f;
        const auto pl = f.parameters.find("profile-level-id");
        const auto pm = f.parameters.find("packetization-mode");
        if (pl != f.parameters.end() && pl->second == "42e01f" && pm != f.parameters.end() && pm->second == "1") return f;
    }
    return primero;
}

// --- Grabar ---------------------------------------------------------------------------

/// Junta lo que sale de un codificador (libvpx lo da adentro de Encode; VideoToolbox, en otro hilo).
struct Junta : webrtc::EncodedImageCallback {
    std::mutex mu;
    std::condition_variable cv;
    std::vector<std::pair<std::vector<std::uint8_t>, bool>> cuadros;
    Result OnEncodedImage(const webrtc::EncodedImage& img, const webrtc::CodecSpecificInfo*) override {
        std::lock_guard<std::mutex> l(mu);
        cuadros.emplace_back(std::vector<std::uint8_t>(img.data(), img.data() + img.size()),
                             img._frameType == webrtc::VideoFrameType::kVideoFrameKey);
        cv.notify_all();
        return Result(Result::OK);
    }
};

bool grabarPista(webrtc::VideoEncoderFactory& fab, const webrtc::SdpVideoFormat& formato, const CapaAGrabar& capa, int kbps,
                 int pedidoKbps, int numero, double claveCadaS, double largoS, Grabacion& g, std::string& error) {
    auto enc = fab.CreateVideoEncoder(formato);
    if (!enc) {
        error = "no hay codificador " + formato.name;
        return false;
    }
    const webrtc::VideoCodecType tipo = tipoDe(formato.name);
    webrtc::VideoCodec c;
    c.codecType = tipo;
    c.width = static_cast<uint16_t>(capa.ancho);
    c.height = static_cast<uint16_t>(capa.alto);
    c.maxFramerate = static_cast<uint32_t>(capa.fps);
    c.startBitrate = c.maxBitrate = static_cast<unsigned>(pedidoKbps);
    c.minBitrate = 30;
    c.qpMax = 56;
    c.numberOfSimulcastStreams = 1;
    auto& ss = c.simulcastStream[0];
    ss.width = c.width;
    ss.height = c.height;
    ss.maxFramerate = static_cast<float>(capa.fps);
    ss.maxBitrate = ss.targetBitrate = c.maxBitrate;
    ss.minBitrate = 30;
    ss.qpMax = 56;
    ss.active = true;
    ss.numberOfTemporalLayers = 1;
    c.mode = webrtc::VideoCodecMode::kRealtimeVideo;
    if (tipo == webrtc::kVideoCodecVP8) {
        *c.VP8() = webrtc::VideoEncoder::GetDefaultVp8Settings();
        c.VP8()->numberOfTemporalLayers = 1;
        c.VP8()->automaticResizeOn = false;
        c.SetFrameDropEnabled(false); // un cuadro por cuadro: el loop tiene el ritmo justo
        c.SetScalabilityMode(webrtc::ScalabilityMode::kL1T1);
    } else if (tipo == webrtc::kVideoCodecH264) {
        c.H264()->numberOfTemporalLayers = 1;
        c.SetFrameDropEnabled(false);
    }
    const webrtc::VideoEncoder::Settings s(webrtc::VideoEncoder::Capabilities(false), 1, 1200);
    if (enc->InitEncode(&c, s) != WEBRTC_VIDEO_CODEC_OK) {
        error = "el codificador " + formato.name + " no arrancó para " + std::to_string(capa.alto) + "p";
        return false;
    }
    Junta junta;
    enc->RegisterEncodeCompleteCallback(&junta);
    webrtc::SimulcastRateAllocator asignador(c);
    enc->SetRates(webrtc::VideoEncoder::RateControlParameters(
        asignador.Allocate(webrtc::VideoBitrateAllocationParameters(static_cast<uint32_t>(pedidoKbps * 1000), capa.fps)), capa.fps));

    const int cadaClave = std::max(1, static_cast<int>(std::lround(claveCadaS * capa.fps)));
    // El loop: un número entero de períodos de cuadro clave (así los clave caen en los
    // mismos lugares en todas las pistas del mismo fps, y el loop vuelve a uno).
    const int n = std::max(cadaClave, static_cast<int>(std::lround(largoS * capa.fps)) / cadaClave * cadaClave);
    GeneradorVideo gen(capa.ancho, capa.alto);
    gen.periodico(n); // sin salto al dar la vuelta
    gen.numero(numero);
    // Su definición en el centro: se ve en la sala qué capa llega a cada celda.
    if (g.rotulo) gen.rotulo(RotuloCapa::detalle(capa.ancho, capa.alto, capa.fps, kbps));
    CuadroI420 cuadro;
    for (int i = 0; i < n; ++i) {
        gen.cuadro(i, cuadro);
        auto buf = webrtc::I420Buffer::Copy(cuadro.ancho, cuadro.alto, cuadro.y.data(), cuadro.ancho, cuadro.u.data(),
                                            cuadro.ancho / 2, cuadro.v.data(), cuadro.ancho / 2);
        const std::int64_t us = static_cast<std::int64_t>(i) * 1000000 / capa.fps;
        const webrtc::VideoFrame f = webrtc::VideoFrame::Builder()
                                         .set_video_frame_buffer(buf)
                                         .set_timestamp_us(us)
                                         .set_timestamp_rtp(static_cast<uint32_t>(static_cast<std::int64_t>(i) * 90000 / capa.fps))
                                         .build();
        std::vector<webrtc::VideoFrameType> tipos = {i % cadaClave == 0 ? webrtc::VideoFrameType::kVideoFrameKey
                                                                         : webrtc::VideoFrameType::kVideoFrameDelta};
        enc->Encode(f, &tipos);
        // VideoToolbox entrega en otro hilo: se espera cada uno (así el orden queda).
        std::unique_lock<std::mutex> l(junta.mu);
        junta.cv.wait_for(l, std::chrono::milliseconds(500), [&] { return static_cast<int>(junta.cuadros.size()) > i; });
    }
    {
        std::unique_lock<std::mutex> l(junta.mu);
        junta.cv.wait_for(l, std::chrono::milliseconds(500), [&] { return static_cast<int>(junta.cuadros.size()) >= n; });
    }
    enc->Release();
    std::lock_guard<std::mutex> l(junta.mu);
    PistaGrabada p;
    p.codec = mayus(formato.name);
    for (const auto& [k, v] : formato.parameters) p.sdp[k] = v;
    p.ancho = capa.ancho;
    p.alto = capa.alto;
    p.fps = capa.fps;
    p.kbps = kbps;
    p.numero = numero;
    bool empezo = false;
    for (auto& [bytes, clave] : junta.cuadros) {
        if (!empezo && !clave) continue; // el loop arranca en un cuadro clave
        empezo = true;
        CuadroGrabado cg;
        cg.desde = static_cast<std::uint32_t>(g.datos.size());
        cg.largo = static_cast<std::uint32_t>(bytes.size());
        cg.clave = clave;
        g.datos.insert(g.datos.end(), bytes.begin(), bytes.end());
        p.cuadros.push_back(cg);
    }
    if (p.cuadros.size() < static_cast<std::size_t>(n) / 2) {
        error = "el codificador " + formato.name + " dio " + std::to_string(p.cuadros.size()) + " de " + std::to_string(n) +
                " cuadros para " + std::to_string(capa.alto) + "p";
        return false;
    }
    g.pistas.push_back(std::move(p));
    return true;
}

/// Agrega a `tabla` los paquetes Opus de `segundos` de lo que da `pcm` (10 ms por llamada).
template <typename F>
void codificarAudio(webrtc::AudioEncoder& enc, double segundos, F pcm, Grabacion& g, std::vector<CuadroGrabado>& tabla) {
    std::int16_t b[GeneradorAudio::kMuestras10ms];
    rtc::Buffer paquete;
    std::uint32_t ts = 0;
    const int bloques = static_cast<int>(std::lround(segundos * 100));
    for (int i = 0; i < bloques; ++i) {
        pcm(b);
        paquete.Clear();
        enc.Encode(ts, rtc::ArrayView<const int16_t>(b, GeneradorAudio::kMuestras10ms), &paquete);
        ts += GeneradorAudio::kMuestras10ms;
        if (paquete.size() == 0) continue;
        CuadroGrabado c;
        c.desde = static_cast<std::uint32_t>(g.datos.size());
        c.largo = static_cast<std::uint32_t>(paquete.size());
        g.datos.insert(g.datos.end(), paquete.data(), paquete.data() + paquete.size());
        tabla.push_back(c);
    }
}

bool grabarAudio(Grabacion& g, std::string& error) {
    auto fab = webrtc::CreateBuiltinAudioEncoderFactory();
    const webrtc::SdpAudioFormat formato("opus", 48000, 2, {{"minptime", "10"}, {"useinbandfec", "1"}});
    auto enc = fab->MakeAudioEncoder(111, formato, absl::nullopt);
    auto encSilencio = fab->MakeAudioEncoder(111, formato, absl::nullopt);
    if (!enc || !encSilencio) {
        error = "no hay codificador Opus";
        return false;
    }
    enc->OnReceivedTargetAudioBitrate(g.audioKbps * 1000);
    encSilencio->OnReceivedTargetAudioBitrate(g.audioKbps * 1000);
    // La voz (GeneradorAudio): un ciclo de cuatro frases con sus respiros, 10,6 s.
    GeneradorAudio voz;
    codificarAudio(*enc, 10.6, [&](std::int16_t* b) { voz.siguiente(b); }, g, g.audio);
    // El silencio: medio segundo de ceros y se queda con los últimos paquetes (asentados).
    std::vector<CuadroGrabado> silencio;
    codificarAudio(*encSilencio, 0.5, [](std::int16_t* b) { std::fill(b, b + GeneradorAudio::kMuestras10ms, 0); }, g, silencio);
    if (silencio.size() > 5) silencio.erase(silencio.begin(), silencio.end() - 5);
    g.silencio = silencio;
    g.audioMs = static_cast<int>(enc->Num10MsFramesInNextPacket() * 10);
    std::printf("  opus %d ms %d kbps: %zu paquetes de voz, %zu de silencio\n", g.audioMs, g.audioKbps, g.audio.size(),
                g.silencio.size());
    return !g.audio.empty();
}

bool contiene(const std::vector<std::string>& v, const std::string& x) {
    for (const auto& e : v)
        if (mayus(e) == mayus(x)) return true;
    return false;
}

} // namespace

std::string rutaGrabado(const Opciones& o) {
    if (!o.grabadoArchivo.empty()) return o.grabadoArchivo;
    return (carpetaPrograma() / "grabado.hgr").string();
}

bool grabar(const Opciones& o, std::string& error) {
    const std::string ruta = rutaGrabado(o);
    auto fab = codificadoresDeVideo();
    const auto formatos = fab->GetSupportedFormats();
    Grabacion g;
    g.claveCadaS = o.claveCadaS;
    g.largoS = o.largoGrabadoS;
    g.numeros = std::max(0, o.numeros);
    g.rotulo = o.rotuloCapa;
    std::printf("hinchada: grabando %s (un cuadro clave cada %.1f s, %.0f s en loop, %d invitados con su número, %s)\n",
                ruta.c_str(), g.claveCadaS, g.largoS, g.numeros,
                g.rotulo ? "cada capa con su definición en el centro" : "sin rótulo de la capa");
    for (const std::string& codec : o.codecsGrabar) {
        const auto f = formatoPara(formatos, codec);
        if (!f) {
            std::printf("  %s: no hay codificador en esta máquina, no se graba\n", mayus(codec).c_str());
            continue;
        }
        const bool conNumeros = g.numeros > 0 && contiene(o.codecsNumeros, codec);
        for (const CapaAGrabar& capa : capasPorDefecto())
            for (std::size_t t = 0; t < capa.kbps.size(); ++t) {
                const int kbps = capa.kbps[t];
                // VideoToolbox se queda corto con el patrón (da ~60 % de lo pedido): se le
                // pide más hasta que lo que sale se acerque a la tasa de la capa.
                int pedido = kbps;
                for (int intento = 0;; ++intento) {
                    const std::size_t bytesAntes = g.datos.size();
                    if (!grabarPista(*fab, *f, capa, kbps, pedido, -1, g.claveCadaS, g.largoS, g, error)) return false;
                    const double reales = g.pistas.back().kbpsReales();
                    if (intento >= 3 || reales >= kbps * 0.85 || pedido >= kbps * 4) break;
                    g.pistas.pop_back();
                    g.datos.resize(bytesAntes);
                    pedido = std::min(kbps * 4, static_cast<int>(pedido * kbps / std::max(1.0, reales) * 1.05));
                }
                const PistaGrabada& p = g.pistas.back();
                std::printf("  %-4s %4dx%-4d %2d cps %5d kbps: %zu cuadros, %.0f kbps reales", p.codec.c_str(), p.ancho, p.alto,
                            p.fps, p.kbps, p.cuadros.size(), p.kbpsReales());
                // La tasa principal de la capa, además, con el número de cada invitado.
                if (conNumeros && static_cast<int>(t) < capa.conNumero) {
                    std::fflush(stdout);
                    for (int numero = 1; numero <= g.numeros; ++numero)
                        if (!grabarPista(*fab, *f, capa, kbps, pedido, numero, g.claveCadaS, g.largoS, g, error)) return false;
                    std::printf(" (+%d con número)", g.numeros);
                }
                std::printf("\n");
            }
    }
    if (g.pistas.empty()) {
        error = "no se grabó ninguna pista de video (--codecs-grabar)";
        return false;
    }
    if (!grabarAudio(g, error)) return false;
    if (!g.guardar(ruta, error)) return false;
    std::printf("hinchada: %s listo (%.1f MB)\n", ruta.c_str(), static_cast<double>(g.datos.size()) / 1e6);
    return true;
}

// ============================================================================
// Reproductor
// ============================================================================

struct Reproductor::Impl {
    Grabacion g; ///< sin los bytes (`datos` se suelta al cargar: están en los búferes)
    std::vector<std::vector<rtc::scoped_refptr<webrtc::EncodedImageBuffer>>> bufs; ///< por pista, por cuadro
    std::vector<std::vector<std::uint8_t>> voz, silencio; ///< paquetes Opus
    std::vector<webrtc::SdpVideoFormat> formatos;

    std::size_t indice(const PistaGrabada* p) const { return static_cast<std::size_t>(p - g.pistas.data()); }
};

namespace {

/// El «codificador» de paso de cada participante. Ver Grabado.hpp.
class CodificadorGrabado : public webrtc::VideoEncoder {
   public:
    CodificadorGrabado(std::shared_ptr<Reproductor::Impl> r, webrtc::SdpVideoFormat f)
        : r_(std::move(r)), formato_(std::move(f)), tipo_(tipoDe(formato_.name)) {}

    int InitEncode(const webrtc::VideoCodec* codec, const Settings&) override {
        const int n = std::max<int>(1, codec->numberOfSimulcastStreams);
        simulcast_ = codec->numberOfSimulcastStreams > 1;
        int fuente = static_cast<int>(codec->maxFramerate);
        for (int i = 0; i < codec->numberOfSimulcastStreams; ++i)
            fuente = std::max(fuente, static_cast<int>(codec->simulcastStream[i].maxFramerate));
        fuenteFps_ = std::max(1, fuente);
        std::vector<Capa> nuevas;
        for (int i = 0; i < n; ++i) {
            const auto& ss = codec->simulcastStream[i];
            const bool hayStream = codec->numberOfSimulcastStreams >= 1;
            Capa c;
            c.alto = hayStream && ss.height ? ss.height : codec->height;
            c.fps = static_cast<int>(hayStream && ss.maxFramerate > 0 ? ss.maxFramerate : codec->maxFramerate);
            c.fps = std::clamp(c.fps, 1, fuenteFps_);
            c.maxKbps = static_cast<int>(hayStream && ss.maxBitrate ? ss.maxBitrate : codec->maxBitrate);
            c.activaCodec = !hayStream || ss.active;
            const PistaGrabada* p = r_->g.elegir(formato_.name, c.alto, c.fps, c.maxKbps > 0 ? c.maxKbps : 1 << 30);
            if (!p) return WEBRTC_VIDEO_CODEC_ERROR;
            c.tasas = r_->g.tasas(*p);
            c.comun = p;
            c.pista = p;
            // Si ya había una capa igual (otra InitEncode por un cambio de parámetros), sigue
            // donde iba, con lo que mandaba (el cambio de tasa espera su cuadro clave).
            if (i < static_cast<int>(capas_.size()) && capas_[i].pista && capas_[i].pista->alto == p->alto &&
                capas_[i].pista->fps == p->fps) {
                c.pista = capas_[i].pista;
                c.pos = capas_[i].pos;
                c.estuvoActiva = capas_[i].estuvoActiva;
                c.ultimoUs = capas_[i].ultimoUs;
            }
            nuevas.push_back(c);
        }
        capas_ = std::move(nuevas);
        return WEBRTC_VIDEO_CODEC_OK;
    }
    int32_t RegisterEncodeCompleteCallback(webrtc::EncodedImageCallback* cb) override {
        cb_ = cb;
        return 0;
    }
    int32_t Release() override {
        capas_.clear();
        return 0;
    }
    void SetRates(const RateControlParameters& p) override {
        for (std::size_t i = 0; i < capas_.size(); ++i)
            capas_[i].asignadoKbps = static_cast<int>(p.bitrate.GetSpatialLayerSum(simulcast_ ? i : 0) / 1000);
    }

    int32_t Encode(const webrtc::VideoFrame& f, const std::vector<webrtc::VideoFrameType>* tipos) override {
        if (!cb_) return WEBRTC_VIDEO_CODEC_UNINITIALIZED;
        // El número del invitado viene en el cuadro vacío de su fuente (FuenteVideo).
        if (numero_ < 0 && r_->g.numeros > 0)
            if (const CuadroVacio* v = CuadroVacio::de(f); v && v->numero() > 0) numero_ = (v->numero() - 1) % r_->g.numeros + 1;
        const std::int64_t ahoraMs = rtc::TimeMillis();
        for (std::size_t i = 0; i < capas_.size(); ++i) {
            Capa& c = capas_[i];
            const bool pideClave = tipos && i < tipos->size() && (*tipos)[i] == webrtc::VideoFrameType::kVideoFrameKey;
            const bool activa = c.activaCodec && c.asignadoKbps != 0;
            if (!activa) {
                c.estuvoActiva = false;
                c.ultimoUs = -1;
                continue;
            }
            // El fps de la capa: de los cuadros que entran, los que le tocan.
            c.credito = std::min(1.5, c.credito + static_cast<double>(c.fps) / fuenteFps_);
            if (c.credito < 1.0 && !pideClave) continue;
            c.credito = std::max(0.0, c.credito - 1.0);
            elegirTasa(i, c, ahoraMs);
            // Lo que hay que mandar: la tasa elegida, con el número del invitado si se grabó.
            const PistaGrabada* objetivo = conNumero(c.comun);
            if (pideClave || !c.estuvoActiva) {
                // Un pedido del servidor (PLI/FIR) o una capa que se prende: hace falta un
                // cuadro clave YA: se salta al próximo del archivo (el único lugar donde se
                // salta contenido; se cuenta). Ahí entra también lo que esperaba su clave.
                c.pista = objetivo;
                c.pos = std::min(c.pos, c.pista->cuadros.size() - 1);
                if (!c.pista->cuadros[c.pos].clave) {
                    c.pos = c.pista->proximaClave(c.pos);
                    g_saltos.fetch_add(1, std::memory_order_relaxed);
                }
                c.ultimoUs = -1; // después de un salto el intervalo no cuenta para el ritmo
            } else if (objetivo != c.pista && c.pos < objetivo->cuadros.size() && objetivo->cuadros[c.pos].clave) {
                // Otra tasa (o la variante con número): entra en su cuadro clave, en el mismo
                // lugar del loop (los clave caen en los mismos cuadros): sin saltar nada.
                c.pista = objetivo;
            }
            c.estuvoActiva = true;
            entregar(i, c, f);
            c.pos = (c.pos + 1) % c.pista->cuadros.size();
        }
        return WEBRTC_VIDEO_CODEC_OK;
    }

    EncoderInfo GetEncoderInfo() const override {
        EncoderInfo i;
        i.supports_simulcast = true;
        i.implementation_name = "hinchada-grabado";
        i.is_hardware_accelerated = true; // que libwebrtc no lo achique por «CPU»
        i.scaling_settings = ScalingSettings(ScalingSettings::kOff);
        i.has_trusted_rate_controller = true;
        i.supports_native_handle = true; // el cuadro no se mira: que no lo convierta
        return i;
    }

   private:
    struct Capa {
        int alto = 0, fps = 30, maxKbps = 0;
        int asignadoKbps = -1; ///< −1: todavía no hubo SetRates
        double promedioKbps = -1;
        bool activaCodec = true, estuvoActiva = false;
        double credito = 1.0;
        const PistaGrabada* comun = nullptr; ///< la tasa elegida (sin número)
        const PistaGrabada* pista = nullptr; ///< la que se está mandando
        std::vector<const PistaGrabada*> tasas;
        std::size_t pos = 0;
        std::int64_t ultimoCambioMs = 0;
        std::int64_t ultimoUs = -1; ///< la última entrega (para el ritmo)
    };

    const PistaGrabada* conNumero(const PistaGrabada* comun) const {
        const PistaGrabada* n = r_->g.numerada(*comun, numero_);
        return n ? n : comun;
    }

    /// La tasa: la más alta grabada que entra en lo que da el control de congestión. Como
    /// un codificador de verdad, que se pasa un poco: sube a la más alta que no pase lo
    /// asignado (suavizado, ~2 s) en más de 15 %; baja si la actual lo pasa en más de 50 %;
    /// como mucho un cambio cada 2 s. El cambio no salta: entra en el próximo cuadro clave.
    void elegirTasa(std::size_t i, Capa& c, std::int64_t ahoraMs) {
        if (c.asignadoKbps > 0)
            c.promedioKbps = c.promedioKbps < 0 ? c.asignadoKbps : c.promedioKbps + (c.asignadoKbps - c.promedioKbps) / (2.0 * c.fps);
        if (c.promedioKbps <= 0 || c.tasas.size() < 2 || ahoraMs - c.ultimoCambioMs < 2000) return;
        const int tope = c.maxKbps > 0 ? c.maxKbps : 1 << 30;
        const PistaGrabada* quiere = c.tasas.back();
        for (const PistaGrabada* t : c.tasas)
            if (t->kbps <= tope && t->kbps <= c.promedioKbps * 1.15) {
                quiere = t;
                break;
            }
        const bool sube = quiere->kbps > c.comun->kbps;
        if (quiere == c.comun || (!sube && c.comun->kbps <= c.promedioKbps * 1.5)) return;
        if (depurar())
            std::fprintf(stderr, "[grabado] capa %zu %dp: %d → %d kbps (asignado %d, promedio %.0f)\n", i, c.alto, c.comun->kbps,
                         quiere->kbps, c.asignadoKbps, c.promedioKbps);
        c.comun = quiere;
        c.ultimoCambioMs = ahoraMs;
        g_cambios.fetch_add(1, std::memory_order_relaxed);
    }

    void entregar(std::size_t i, Capa& c, const webrtc::VideoFrame& f) {
        // El ritmo: en las capas a fps completo, cuánto se aparta el intervalo del período.
        const std::int64_t us = rtc::TimeMicros();
        if (c.fps == fuenteFps_ && c.ultimoUs >= 0) {
            const double desvio = std::abs(static_cast<double>(us - c.ultimoUs) / 1000.0 - 1000.0 / c.fps);
            g_ritmo[std::min<std::size_t>(500, static_cast<std::size_t>(std::lround(desvio)))].fetch_add(1, std::memory_order_relaxed);
        }
        c.ultimoUs = us;
        const CuadroGrabado& cg = c.pista->cuadros[c.pos];
        webrtc::EncodedImage img;
        img.SetEncodedData(r_->bufs[r_->indice(c.pista)][c.pos]);
        img._encodedWidth = static_cast<uint32_t>(c.pista->ancho);
        img._encodedHeight = static_cast<uint32_t>(c.pista->alto);
        img.SetRtpTimestamp(f.timestamp());
        img.capture_time_ms_ = f.render_time_ms();
        img._frameType = cg.clave ? webrtc::VideoFrameType::kVideoFrameKey : webrtc::VideoFrameType::kVideoFrameDelta;
        img.qp_ = 30;
        if (simulcast_) img.SetSimulcastIndex(static_cast<int>(i));
        webrtc::CodecSpecificInfo info;
        info.codecType = tipo_;
        if (tipo_ == webrtc::kVideoCodecVP8) {
            info.codecSpecific.VP8.nonReference = false;
            info.codecSpecific.VP8.temporalIdx = webrtc::kNoTemporalIdx;
            info.codecSpecific.VP8.layerSync = false;
            info.codecSpecific.VP8.keyIdx = webrtc::kNoKeyIdx;
            info.codecSpecific.VP8.useExplicitDependencies = false;
        } else if (tipo_ == webrtc::kVideoCodecH264) {
            info.codecSpecific.H264.packetization_mode = webrtc::H264PacketizationMode::NonInterleaved;
            info.codecSpecific.H264.temporal_idx = webrtc::kNoTemporalIdx;
            info.codecSpecific.H264.base_layer_sync = false;
            info.codecSpecific.H264.idr_frame = cg.clave;
        }
        cb_->OnEncodedImage(img, &info);
    }

    std::shared_ptr<Reproductor::Impl> r_;
    webrtc::SdpVideoFormat formato_;
    webrtc::VideoCodecType tipo_;
    webrtc::EncodedImageCallback* cb_ = nullptr;
    bool simulcast_ = false;
    int fuenteFps_ = 30;
    int numero_ = -1;
    std::vector<Capa> capas_;
};

class FabricaGrabada : public webrtc::VideoEncoderFactory {
   public:
    explicit FabricaGrabada(std::shared_ptr<Reproductor::Impl> r) : r_(std::move(r)) {}
    std::vector<webrtc::SdpVideoFormat> GetSupportedFormats() const override { return r_->formatos; }
    std::unique_ptr<webrtc::VideoEncoder> CreateVideoEncoder(const webrtc::SdpVideoFormat& f) override {
        return std::make_unique<CodificadorGrabado>(r_, f);
    }

   private:
    std::shared_ptr<Reproductor::Impl> r_;
};

} // namespace

namespace {

/// Por qué un grabado ya hecho no sirve para estas opciones (vacío: sirve).
std::string motivoParaRegrabar(const Grabacion& g, const Opciones& o) {
    // Uno grabado antes sin las variantes con número de un codec que se pide con número y
    // que esta máquina sabe grabar (los de antes de 2026-11-02: el número solo en VP8, y
    // ahora va H.264 por omisión).
    if (o.numeros > 0) {
        const auto formatos = codificadoresDeVideo()->GetSupportedFormats();
        std::string falta;
        for (const std::string& codec : o.codecsNumeros) {
            if (!contiene(o.codecsGrabar, codec) || !formatoPara(formatos, codec)) continue;
            bool hay = false;
            for (const auto& p : g.pistas)
                if (p.numero >= 0 && mayus(p.codec) == mayus(codec)) hay = true;
            if (!hay) falta += (falta.empty() ? "" : ", ") + mayus(codec);
        }
        if (!falta.empty()) return "no tiene el número de cada invitado en " + falta;
    }
    // El rótulo de la capa (--rotulo-capa, prendido por omisión) grabado de la otra forma.
    // Los de la versión 2 (sin rótulo) ni llegan acá: no cargan por la versión.
    if (g.rotulo != o.rotuloCapa)
        return g.rotulo ? "está grabado con el rótulo de la capa (y se pidió --rotulo-capa no)"
                        : "está grabado sin el rótulo de la capa";
    return {};
}

} // namespace

bool asegurarGrabado(const Opciones& o, std::string& error) {
    const std::string ruta = rutaGrabado(o);
    std::error_code ec;
    if (!std::filesystem::exists(ruta, ec)) {
        std::printf("hinchada: no está %s: lo grabo una vez (hinchada grabar)\n", ruta.c_str());
        return grabar(o, error);
    }
    Grabacion g;
    std::string motivo;
    if (!g.cargar(ruta, motivo, /*soloIndice=*/true)) {
        // De otra versión (las de antes de la 3 no tienen el rótulo) o roto.
    } else {
        motivo = motivoParaRegrabar(g, o);
        if (motivo.empty()) return true;
        motivo = ruta + " " + motivo;
    }
    std::printf("hinchada: %s; lo grabo de nuevo\n", motivo.c_str());
    return grabar(o, error);
}

std::shared_ptr<Reproductor> Reproductor::abrir(const Opciones& o, std::string& error) {
    const std::string ruta = rutaGrabado(o);
    // Que esté y sirva para estas opciones (versión, números, rótulo); si no, se graba.
    // main() ya lo hizo antes de repartir en procesos: acá solo se lee el índice.
    if (!asegurarGrabado(o, error)) return nullptr;
    auto r = std::make_shared<Reproductor>();
    r->d_ = std::make_shared<Impl>();
    Impl& d = *r->d_;
    if (!d.g.cargar(ruta, error)) {
        // Roto en los bytes: se graba de nuevo, una vez.
        std::printf("hinchada: %s: %s; lo grabo de nuevo\n", ruta.c_str(), error.c_str());
        error.clear();
        d.g = Grabacion();
        if (!grabar(o, error) || !d.g.cargar(ruta, error)) return nullptr;
    }
    for (const auto& p : d.g.pistas) {
        std::vector<rtc::scoped_refptr<webrtc::EncodedImageBuffer>> bs;
        bs.reserve(p.cuadros.size());
        for (const auto& c : p.cuadros) bs.push_back(webrtc::EncodedImageBuffer::Create(d.g.bytes(c), c.largo));
        d.bufs.push_back(std::move(bs));
    }
    for (const auto& c : d.g.audio) d.voz.emplace_back(d.g.bytes(c), d.g.bytes(c) + c.largo);
    for (const auto& c : d.g.silencio) d.silencio.emplace_back(d.g.bytes(c), d.g.bytes(c) + c.largo);
    // Los bytes ya están en los búferes: no tenerlos dos veces en memoria.
    std::vector<std::uint8_t>().swap(d.g.datos);
    // Lo que se ofrece: solo los codecs grabados (H.264 en el perfil grabado).
    const auto reales = codificadoresDeVideo()->GetSupportedFormats();
    for (const auto& f : reales) {
        for (const auto& p : d.g.pistas) {
            if (mayus(p.codec) != mayus(f.name)) continue;
            bool igual = true;
            if (mayus(f.name) == "H264")
                for (const char* k : {"profile-level-id", "packetization-mode"}) {
                    const auto a = f.parameters.find(k);
                    const auto b = p.sdp.find(k);
                    if ((a == f.parameters.end()) != (b == p.sdp.end()) || (a != f.parameters.end() && a->second != b->second))
                        igual = false;
                }
            if (igual) {
                d.formatos.push_back(f);
                break;
            }
        }
    }
    if (d.formatos.empty()) {
        error = ruta + ": no tiene ningún codec que esta máquina sepa ofrecer";
        return nullptr;
    }
    return r;
}

std::unique_ptr<webrtc::VideoEncoderFactory> Reproductor::fabricaVideo() { return std::make_unique<FabricaGrabada>(d_); }

rtc::scoped_refptr<webrtc::AudioEncoderFactory> Reproductor::fabricaAudio() {
    std::shared_ptr<Impl> d = d_;
    return fabricaAudioDePaso([d](const webrtc::SdpAudioFormat&, int) -> PaqueteAudio {
        if (d->voz.empty()) return {};
        return [d](std::int64_t bloque, std::size_t, bool callado, rtc::Buffer& out) {
            const auto& lista = callado && !d->silencio.empty() ? d->silencio : d->voz;
            const auto& p = lista[static_cast<std::size_t>(bloque) % lista.size()];
            out.AppendData(p.data(), p.size());
        };
    });
}

std::uint64_t Reproductor::saltosClave() { return g_saltos.load(); }
std::uint64_t Reproductor::cambiosTasa() { return g_cambios.load(); }

bool Reproductor::ritmo(double& p50, double& p95, double& maximo) {
    std::array<std::uint64_t, 501> h{};
    std::uint64_t total = 0;
    for (std::size_t i = 0; i < h.size(); ++i) {
        h[i] = g_ritmo[i].exchange(0, std::memory_order_relaxed);
        total += h[i];
    }
    if (total == 0) return false;
    p50 = p95 = maximo = -1;
    std::uint64_t acum = 0;
    for (std::size_t i = 0; i < h.size(); ++i) {
        acum += h[i];
        if (p50 < 0 && acum * 2 >= total) p50 = static_cast<double>(i);
        if (p95 < 0 && acum * 100 >= total * 95) p95 = static_cast<double>(i);
        if (h[i] > 0) maximo = static_cast<double>(i);
    }
    return true;
}

} // namespace hinchada
