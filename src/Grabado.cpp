// ============================================================================
// src/Grabado.cpp — ver Grabado.hpp
// ============================================================================
#include "Grabado.hpp"

#include "Generadores.hpp"
#include "H264Lazo.hpp"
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
#include "third_party/libvpx/source/libvpx/vpx/vp8cx.h"
#include "third_party/libvpx/source/libvpx/vpx/vpx_encoder.h"
#include "third_party/opus/src/include/opus.h"

#ifdef __APPLE__
#include "CodecsMac.hpp"
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <thread>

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
//
// Cada pista es un LOOP de n cuadros sin cuadro clave adentro, más las ENTRADAS: un
// cuadro clave cada `entradaCada` cuadros de fase (el de la fase 0 es el de entrada; los
// otros, para responder un PLI/FIR sin esperar la vuelta). Ver Grabacion.hpp.

enum class TipoCuadro { Clave, P, Costura };

/// VP8 con libvpx directo (no el envoltorio de libwebrtc): las banderas por cuadro
/// eligen las referencias. Los P usan solo el cuadro anterior; la costura, solo el golden
/// (el clave de entrada, que ningún P toca). Nada actualiza las probabilidades para los
/// cuadros que siguen (NO_UPD_ENTROPY): cada cuadro se lee igual venga de donde venga.
/// Los claves se acotan con max-intra-bitrate (en % del cuadro promedio): topeClave().
class Vp8Lazo {
   public:
    ~Vp8Lazo() {
        if (abierto_) vpx_codec_destroy(&ctx_);
        if (img_) vpx_img_free(img_);
    }
    bool abrir(int ancho, int alto, int fps, int kbps, double claveMax, std::string& error) {
        vpx_codec_enc_cfg_t cfg;
        if (vpx_codec_enc_config_default(vpx_codec_vp8_cx(), &cfg, 0) != VPX_CODEC_OK) {
            error = "libvpx: sin configuración de VP8";
            return false;
        }
        cfg.g_w = static_cast<unsigned>(ancho);
        cfg.g_h = static_cast<unsigned>(alto);
        cfg.g_timebase = {1, fps};
        cfg.g_threads = 1;
        cfg.g_lag_in_frames = 0;
        cfg.g_error_resilient = 0;
        cfg.g_pass = VPX_RC_ONE_PASS;
        cfg.rc_end_usage = VPX_CBR;
        cfg.rc_target_bitrate = static_cast<unsigned>(kbps);
        cfg.rc_min_quantizer = 2;
        cfg.rc_max_quantizer = 56;
        cfg.rc_undershoot_pct = 100;
        cfg.rc_overshoot_pct = 15;
        cfg.rc_buf_initial_sz = 500;
        cfg.rc_buf_optimal_sz = 600;
        cfg.rc_buf_sz = 1000;
        cfg.rc_dropframe_thresh = 0; // ningún cuadro descartado: el loop tiene todos
        cfg.rc_resize_allowed = 0;
        cfg.kf_mode = VPX_KF_DISABLED; // claves solo cuando se piden
        cfg_ = cfg;
        if (vpx_codec_enc_init(&ctx_, vpx_codec_vp8_cx(), &cfg, 0) != VPX_CODEC_OK) {
            error = "libvpx no arrancó VP8 para " + std::to_string(alto) + "p";
            return false;
        }
        abierto_ = true;
        vpx_codec_control(&ctx_, VP8E_SET_CPUUSED, -6);
        vpx_codec_control(&ctx_, VP8E_SET_NOISE_SENSITIVITY, 0u);
        vpx_codec_control(&ctx_, VP8E_SET_STATIC_THRESHOLD, 1u);
        vpx_codec_control(&ctx_, VP8E_SET_TOKEN_PARTITIONS, static_cast<int>(VP8_ONE_TOKENPARTITION));
        topeClave(0);
        img_ = vpx_img_alloc(nullptr, VPX_IMG_FMT_I420, static_cast<unsigned>(ancho), static_cast<unsigned>(alto), 1);
        return img_ != nullptr;
    }
    /// El tope de los claves que siguen, en veces el cuadro promedio (0: sin tope).
    void topeClave(double veces) {
        vpx_codec_control(&ctx_, VP8E_SET_MAX_INTRA_BITRATE_PCT, static_cast<unsigned>(std::max(0.0, veces) * 100));
    }
    /// Cuantizador fijo (0..63) para los cuadros que siguen: calidad constante.
    bool cuantizador(int q) {
        cfg_.rc_min_quantizer = cfg_.rc_max_quantizer = static_cast<unsigned>(std::clamp(q, 0, 63));
        return vpx_codec_enc_config_set(&ctx_, &cfg_) == VPX_CODEC_OK;
    }
    bool codificar(const CuadroI420& c, std::int64_t i, TipoCuadro tipo, std::vector<std::uint8_t>& out, bool& clave,
                   std::string& error) {
        for (int f = 0; f < c.alto; ++f)
            std::memcpy(img_->planes[0] + static_cast<std::size_t>(f) * img_->stride[0], &c.y[static_cast<std::size_t>(f) * c.ancho],
                        static_cast<std::size_t>(c.ancho));
        for (int f = 0; f < c.alto / 2; ++f) {
            std::memcpy(img_->planes[1] + static_cast<std::size_t>(f) * img_->stride[1],
                        &c.u[static_cast<std::size_t>(f) * (c.ancho / 2)], static_cast<std::size_t>(c.ancho / 2));
            std::memcpy(img_->planes[2] + static_cast<std::size_t>(f) * img_->stride[2],
                        &c.v[static_cast<std::size_t>(f) * (c.ancho / 2)], static_cast<std::size_t>(c.ancho / 2));
        }
        vpx_enc_frame_flags_t fl = VP8_EFLAG_NO_UPD_ENTROPY;
        if (tipo == TipoCuadro::Clave) fl |= VPX_EFLAG_FORCE_KF;
        else if (tipo == TipoCuadro::P) fl |= VP8_EFLAG_NO_REF_GF | VP8_EFLAG_NO_REF_ARF | VP8_EFLAG_NO_UPD_GF | VP8_EFLAG_NO_UPD_ARF;
        else fl |= VP8_EFLAG_NO_REF_LAST | VP8_EFLAG_NO_REF_ARF | VP8_EFLAG_NO_UPD_GF | VP8_EFLAG_NO_UPD_ARF;
        if (vpx_codec_encode(&ctx_, img_, i, 1, fl, VPX_DL_REALTIME) != VPX_CODEC_OK) {
            error = "libvpx no codificó el cuadro " + std::to_string(i);
            return false;
        }
        out.clear();
        vpx_codec_iter_t it = nullptr;
        while (const vpx_codec_cx_pkt_t* p = vpx_codec_get_cx_data(&ctx_, &it))
            if (p->kind == VPX_CODEC_CX_FRAME_PKT) {
                const auto* b = static_cast<const std::uint8_t*>(p->data.frame.buf);
                out.insert(out.end(), b, b + p->data.frame.sz);
                clave = (p->data.frame.flags & VPX_FRAME_IS_KEY) != 0;
            }
        if (out.empty()) {
            error = "libvpx no entregó el cuadro " + std::to_string(i);
            return false;
        }
        return true;
    }

   private:
    vpx_codec_enc_cfg_t cfg_{};
    vpx_codec_ctx_t ctx_{};
    vpx_image_t* img_ = nullptr;
    bool abierto_ = false;
};

CuadroGrabado agregar(Grabacion& g, const std::vector<std::uint8_t>& bytes, bool clave) {
    CuadroGrabado cg;
    cg.desde = static_cast<std::uint32_t>(g.datos.size());
    cg.largo = static_cast<std::uint32_t>(bytes.size());
    cg.clave = clave;
    g.datos.insert(g.datos.end(), bytes.begin(), bytes.end());
    return cg;
}

/// Busca el QP (o cuantizador) con el que `codificar(q)` da `objetivo` kbps: el loop se
/// graba a calidad CONSTANTE (como los «ladrillos» normalizados): el clave de entrada y
/// los P con el mismo QP, así la vuelta no tiene un cuadro que pese más por arrancar de
/// otra calidad. `paso`: cuánto sube el QP para que la tasa baje a la mitad.
template <typename F>
bool buscarQp(int& q, int qMin, int qMax, double paso, double objetivo, F codificar, std::string& error) {
    int mejorQ = q;
    double mejorErr = 1e9;
    std::vector<int> probados;
    for (int intento = 0; intento < 7; ++intento) {
        double kbps = 0;
        if (!codificar(q, kbps, error)) return false;
        probados.push_back(q);
        const double err = std::abs(std::log2(std::max(1.0, kbps) / objetivo));
        if (err < mejorErr) {
            mejorErr = err;
            mejorQ = q;
        }
        if (err < 0.06) break; // ±4 %
        int siguiente = std::clamp(q + static_cast<int>(std::lround(paso * std::log2(kbps / objetivo))), qMin, qMax);
        if (siguiente == q) siguiente = std::clamp(q + (kbps > objetivo ? 1 : -1), qMin, qMax);
        if (std::find(probados.begin(), probados.end(), siguiente) != probados.end()) break;
        q = siguiente;
    }
    if (q != mejorQ) {
        q = mejorQ;
        double kbps = 0;
        if (!codificar(q, kbps, error)) return false;
    }
    return true;
}

/// Graba una pista: el loop (costura + P) y las entradas. Ver el comentario de arriba.
/// `qp`: de dónde empezar a buscar (y el que quedó): las variantes con número arrancan del
/// de su tasa común.
bool grabarPista(const webrtc::SdpVideoFormat& formato, const CapaAGrabar& capa, int kbps, int numero, double claveMax,
                 int& qp, Grabacion& g, std::string& error) {
    const webrtc::VideoCodecType tipo = tipoDe(formato.name);
    const int n = static_cast<int>(std::lround(g.largoS * capa.fps));
    const int cada = std::clamp(static_cast<int>(std::lround(g.entradaCadaS * capa.fps)), 1, n);
    GeneradorVideo gen(capa.ancho, capa.alto);
    gen.periodico(n); // sin salto al dar la vuelta
    gen.numero(numero);
    gen.sincronia(g.sincronia);
    // Su definición en el centro: se ve en la sala qué capa llega a cada celda.
    if (g.rotulo) gen.rotulo(RotuloCapa::detalle(capa.ancho, capa.alto, capa.fps, kbps));
    // Los cuadros de la fuente, una vez (se codifican varias veces buscando el QP).
    std::vector<CuadroI420> fuente(static_cast<std::size_t>(n));
    for (int k = 0; k < n; ++k) gen.cuadro(k, fuente[static_cast<std::size_t>(k)]);
    PistaGrabada p;
    p.codec = mayus(formato.name);
    for (const auto& [k, v] : formato.parameters) p.sdp[k] = v;
    p.ancho = capa.ancho;
    p.alto = capa.alto;
    p.fps = capa.fps;
    p.kbps = kbps;
    p.numero = numero;
    p.entradaCada = cada;
    // El tope de las entradas de otras fases (las de los PLI): `claveMax` cuadros promedio.
    const double tope = claveMax > 0 ? claveMax * kbps * 1000.0 / 8 / capa.fps : 0;
    const std::string donde = " (" + p.codec + " " + std::to_string(capa.alto) + "p)";
    auto kbpsDe = [&](const std::vector<std::vector<std::uint8_t>>& loop) {
        double bytes = 0;
        for (const auto& c : loop) bytes += static_cast<double>(c.size());
        return bytes * 8 / 1000 / (static_cast<double>(n) / capa.fps);
    };
    std::vector<std::uint8_t> entrada0;               // el clave de la fase 0
    std::vector<std::vector<std::uint8_t>> loop;      // costura + P
    std::vector<std::vector<std::uint8_t>> entradas;  // las de las otras fases
    bool clave = false;
    std::vector<std::uint8_t> b;
    if (tipo == webrtc::kVideoCodecVP8) {
        // libvpx: vuelta 1, el clave de entrada y los P (que no se guardan: dejan al
        // codificador como queda al final de una vuelta). Vuelta 2: la costura (solo mira
        // el golden = el clave de entrada) y los P contra ella: el loop de régimen.
        std::unique_ptr<Vp8Lazo> enc;
        auto vuelta = [&](int q, double& kb, std::string& err) -> bool {
            enc = std::make_unique<Vp8Lazo>();
            if (!enc->abrir(capa.ancho, capa.alto, capa.fps, kbps, 0, err) || !enc->cuantizador(q)) return false;
            std::int64_t t = 0;
            if (!enc->codificar(fuente[0], t++, TipoCuadro::Clave, entrada0, clave, err)) return false;
            if (!clave) {
                err = "libvpx no dio un clave al pedirlo" + donde;
                return false;
            }
            for (int k = 1; k < n; ++k)
                if (!enc->codificar(fuente[static_cast<std::size_t>(k)], t++, TipoCuadro::P, b, clave, err)) return false;
            loop.clear();
            for (int k = 0; k < n; ++k) {
                if (!enc->codificar(fuente[static_cast<std::size_t>(k)], t++, k == 0 ? TipoCuadro::Costura : TipoCuadro::P, b,
                                    clave, err))
                    return false;
                if (clave) {
                    err = "libvpx metió un clave en el loop" + donde;
                    return false;
                }
                loop.push_back(b);
            }
            kb = kbpsDe(loop);
            return true;
        };
        if (qp < 0) qp = 30;
        if (!buscarQp(qp, 4, 63, 10, kbps, vuelta, error)) return false;
        // Las entradas de otras fases: claves sueltos (no tocan el loop), con el mismo
        // cuantizador o el que haga falta para que entren en el tope.
        int qe = qp;
        for (int k = cada; k < n; k += cada) {
            for (;; qe = std::min(63, qe + 4)) {
                if (!enc->cuantizador(qe) ||
                    !enc->codificar(fuente[static_cast<std::size_t>(k)], 1000 + k, TipoCuadro::Clave, b, clave, error))
                    return false;
                if (tope <= 0 || static_cast<double>(b.size()) <= tope || qe >= 63) break;
            }
            entradas.push_back(b);
        }
    } else if (tipo == webrtc::kVideoCodecH264) {
#ifdef __APPLE__
        // VideoToolbox a QP fijo: el IDR de entrada abre la sesión y los P salen de su
        // reconstrucción; la costura es el P «todo salteado» que lo copia (H264Lazo.hpp).
        h264::Normalizador nz;
        std::vector<std::uint8_t> norm;
        auto vuelta = [&](int q, double& kb, std::string& err) -> bool {
            H264VT enc;
            if (!enc.abrir(capa.ancho, capa.alto, capa.fps, err)) return false;
            nz = h264::Normalizador();
            if (!enc.codificar(fuente[0], 0, true, q, b, clave, err)) return false;
            if (!clave) {
                err = "VideoToolbox no dio un IDR al pedirlo" + donde;
                return false;
            }
            if (!nz.normalizar(b.data(), b.size(), h264::Rol::Entrada, 0, entrada0, err)) {
                err += donde;
                return false;
            }
            loop.assign(1, nz.costura());
            for (int k = 1; k < n; ++k) {
                if (!enc.codificar(fuente[static_cast<std::size_t>(k)], k, false, q, b, clave, err)) return false;
                if (clave) {
                    err = "VideoToolbox metió un IDR en el loop (cuadro " + std::to_string(k) + ")" + donde;
                    return false;
                }
                if (!nz.normalizar(b.data(), b.size(), h264::Rol::P, 0, norm, err)) {
                    err += donde;
                    return false;
                }
                loop.push_back(norm);
            }
            kb = kbpsDe(loop);
            return true;
        };
        if (qp < 0) qp = 30;
        if (!buscarQp(qp, 12, 51, 6, kbps, vuelta, error)) return false;
        // Las entradas de otras fases: cada una abre su propia sesión (un IDR a mitad de
        // sesión arrastra el estado del control de tasa), con el QP del loop o el que
        // haga falta para entrar en el tope. El PPS tiene que ser el mismo (lo mira nz).
        int qe = qp;
        for (int k = cada, id = 1; k < n; k += cada, ++id) {
            for (;; qe = std::min(51, qe + 3)) {
                H264VT una;
                if (!una.abrir(capa.ancho, capa.alto, capa.fps, error) ||
                    !una.codificar(fuente[static_cast<std::size_t>(k)], 0, true, qe, b, clave, error))
                    return false;
                if (tope <= 0 || static_cast<double>(b.size()) <= tope || qe >= 51) break;
            }
            if (!clave || !nz.normalizar(b.data(), b.size(), h264::Rol::EntradaFase, id, norm, error)) {
                if (error.empty()) error = "VideoToolbox no dio un IDR al pedirlo";
                error += donde;
                return false;
            }
            entradas.push_back(norm);
        }
#else
        error = "H.264 se graba solo en macOS (VideoToolbox)";
        return false;
#endif
    } else {
        error = "no se graba " + formato.name;
        return false;
    }
    p.entradas.push_back(agregar(g, entrada0, true));
    for (const auto& e : entradas) p.entradas.push_back(agregar(g, e, true));
    for (const auto& c : loop) p.cuadros.push_back(agregar(g, c, false));
    p.qp = qp;
    g.pistas.push_back(std::move(p));
    return true;
}

/// El retardo de Opus a 48 kHz (2,5 ms de anticipación + 4 ms de compensación): lo que
/// entra en la muestra t sale decodificado en la t + 312.
constexpr int kRetardoOpus = 312;

/// Codifica el loop `pcm` (periódico, de `pcm.size()` muestras) en paquetes de régimen:
/// dos vueltas seguidas y se guarda la segunda (el codificador arranca cada vuelta con el
/// estado del final de la anterior, como en el aire). La entrada va adelantada el retardo
/// de Opus: lo decodificado del paquete k es el loop desde la muestra k·20 ms, y la vuelta
/// del audio cae justo con la del video.
bool codificarLoop(webrtc::AudioEncoder& enc, const std::vector<std::int16_t>& pcm, int retardo, Grabacion& g,
                   std::vector<CuadroGrabado>& tabla, std::string& error) {
    constexpr int k10 = GeneradorAudio::kMuestras10ms;
    const std::size_t n = pcm.size();
    std::int16_t b[k10];
    rtc::Buffer paquete;
    std::uint32_t ts = 0;
    std::vector<std::vector<std::uint8_t>> segunda;
    for (int vuelta = 0; vuelta < 2; ++vuelta)
        for (std::size_t bloque = 0; bloque < n / k10; ++bloque) {
            for (int s = 0; s < k10; ++s)
                b[s] = pcm[(bloque * k10 + static_cast<std::size_t>(s) + static_cast<std::size_t>(retardo) + n) % n];
            paquete.Clear();
            enc.Encode(ts, rtc::ArrayView<const int16_t>(b, k10), &paquete);
            ts += k10;
            if (vuelta == 1 && paquete.size() > 0) segunda.emplace_back(paquete.data(), paquete.data() + paquete.size());
        }
    const std::size_t esperados = n / (static_cast<std::size_t>(g.audioMs) * GeneradorAudio::kTasa / 1000);
    if (segunda.size() != esperados) {
        error = "Opus dio " + std::to_string(segunda.size()) + " paquetes por vuelta (se esperaban " + std::to_string(esperados) + ")";
        return false;
    }
    for (const auto& p : segunda) tabla.push_back(agregar(g, p, false));
    return true;
}

/// Decodifica dos vueltas de `tabla` y busca el pitido en la segunda: la muestra (desde
/// el comienzo del paquete 0) donde mejor encaja. −1 si no hay decodificador.
int dondeEstaElPitido(const Grabacion& g, const std::vector<CuadroGrabado>& tabla) {
    int err = 0;
    OpusDecoder* dec = opus_decoder_create(GeneradorAudio::kTasa, 1, &err);
    if (!dec || err != OPUS_OK) return -1;
    std::vector<std::int16_t> pcm;
    std::vector<opus_int16> b(5760);
    for (int vuelta = 0; vuelta < 2; ++vuelta)
        for (const auto& c : tabla) {
            const int m = opus_decode(dec, g.bytes(c), static_cast<opus_int32>(c.largo), b.data(), 5760, 0);
            if (m > 0) pcm.insert(pcm.end(), b.begin(), b.begin() + m);
        }
    opus_decoder_destroy(dec);
    const std::int64_t vuelta = static_cast<std::int64_t>(pcm.size() / 2);
    const std::int64_t largo = static_cast<std::int64_t>(GeneradorAudio::kTasa) * GeneradorAudio::kPitidoMs / 1000;
    // Filtro adaptado en cuadratura (seno y coseno con la envolvente del pitido): no
    // depende de la fase, así que no confunde un período del tono con otro.
    constexpr double kPi = 3.14159265358979323846;
    std::vector<double> s(static_cast<std::size_t>(largo)), c(static_cast<std::size_t>(largo));
    for (std::int64_t k = 0; k < largo; ++k) {
        const double w = 2 * kPi * GeneradorAudio::kPitidoHz * static_cast<double>(k) / GeneradorAudio::kTasa;
        s[static_cast<std::size_t>(k)] = GeneradorAudio::pitidoEnvolvente(k) * std::sin(w);
        c[static_cast<std::size_t>(k)] = GeneradorAudio::pitidoEnvolvente(k) * std::cos(w);
    }
    std::int64_t mejor = 0;
    double max = -1;
    for (std::int64_t d = -2400; d <= 2400; ++d) {
        double a = 0, b = 0;
        for (std::int64_t k = 0; k < largo; ++k) {
            const double x = pcm[static_cast<std::size_t>(vuelta + d + k)];
            a += s[static_cast<std::size_t>(k)] * x;
            b += c[static_cast<std::size_t>(k)] * x;
        }
        if (a * a + b * b > max) {
            max = a * a + b * b;
            mejor = d;
        }
    }
    return static_cast<int>(mejor);
}

bool grabarAudio(Grabacion& g, std::string& error) {
    auto fab = webrtc::CreateBuiltinAudioEncoderFactory();
    const webrtc::SdpAudioFormat formato("opus", 48000, 2, {{"minptime", "10"}, {"useinbandfec", "1"}});
    auto enc = fab->MakeAudioEncoder(111, formato, absl::nullopt);
    if (!enc) {
        error = "no hay codificador Opus";
        return false;
    }
    g.audioMs = static_cast<int>(enc->Num10MsFramesInNextPacket() * 10);
    // El audio dura EXACTAMENTE lo que el loop de video (la guía de los «ladrillos»: un
    // audio más corto o más largo que el video corre la sincronía en cada vuelta).
    const std::size_t n = static_cast<std::size_t>(std::llround(g.largoS * GeneradorAudio::kTasa));
    if (n % (static_cast<std::size_t>(g.audioMs) * GeneradorAudio::kTasa / 1000) != 0) {
        error = "el loop no es un múltiplo de " + std::to_string(g.audioMs) + " ms (--largo-grabado)";
        return false;
    }
    std::vector<std::int16_t> pcm(n);
    GeneradorAudio voz;
    voz.periodico(static_cast<std::int64_t>(n), g.sincronia);
    for (std::size_t i = 0; i < n; i += GeneradorAudio::kMuestras10ms) voz.siguiente(&pcm[i]);
    // Con sincronía, el pitido decodificado tiene que caer en la muestra 0 del paquete 0:
    // el retardo de Opus no es siempre el mismo (con poco contenido va en SILK, ~2 ms más),
    // así que se mide decodificando y se codifica de nuevo corrido lo que falte.
    auto codificar = [&](const webrtc::SdpAudioFormat& fmt, const std::vector<std::int16_t>& x,
                         std::vector<CuadroGrabado>& tabla, int& pitido) {
        int retardo = kRetardoOpus;
        for (int intento = 0;; ++intento) {
            auto e = fab->MakeAudioEncoder(111, fmt, absl::nullopt);
            e->OnReceivedTargetAudioBitrate(g.audioKbps * 1000);
            const std::size_t bytesAntes = g.datos.size();
            tabla.clear();
            if (!codificarLoop(*e, x, retardo, g, tabla, error)) return false;
            pitido = g.sincronia ? dondeEstaElPitido(g, tabla) : 0;
            if (pitido == 0 || pitido < -2400 || intento >= 2) return true;
            g.datos.resize(bytesAntes);
            retardo += pitido;
        }
    };
    int pitidoVoz = 0, pitidoSilencio = 0;
    if (!codificar(formato, pcm, g.audio, pitidoVoz)) return false;
    // El silencio (cuando el invitado calla): del mismo largo, con el pitido si hay sincronía.
    for (std::size_t i = 0; i < n; ++i)
        pcm[i] = static_cast<std::int16_t>(std::lround((g.sincronia ? GeneradorAudio::pitido(static_cast<std::int64_t>(i)) : 0.0) * 32767));
    if (!codificar(formato, pcm, g.silencio, pitidoSilencio)) return false;
    std::printf("  opus %d ms %d kbps: %zu paquetes de voz y %zu de silencio (%.2f s, lo mismo que el video)\n", g.audioMs,
                g.audioKbps, g.audio.size(), g.silencio.size(), static_cast<double>(n) / GeneradorAudio::kTasa);
    if (g.sincronia)
        std::printf("  sincronía: el pitido decodificado empieza en la muestra %d (voz) y %d (silencio) del paquete 0 "
                    "(0 = justo con el destello)\n",
                    pitidoVoz, pitidoSilencio);
    return !g.audio.empty();
}
bool contiene(const std::vector<std::string>& v, const std::string& x) {
    for (const auto& e : v)
        if (mayus(e) == mayus(x)) return true;
    return false;
}

} // namespace

namespace {

/// Las variantes con número de una tasa (1..g.numeros), en paralelo: cada hilo graba en su
/// propia Grabacion (sesiones de VideoToolbox y codificadores de libvpx independientes) y
/// después se juntan en orden (los desplazamientos se corren). Antes, en un solo hilo, el
/// grabado entero tardaba más de 20 minutos.
bool grabarNumeros(const webrtc::SdpVideoFormat& f, const CapaAGrabar& capa, int kbps, int qp, Grabacion& g,
                   std::string& error) {
    const int n = g.numeros;
    std::vector<Grabacion> partes(static_cast<std::size_t>(n));
    std::vector<std::string> errores(static_cast<std::size_t>(n));
    std::vector<char> bien(static_cast<std::size_t>(n), 0);
    for (auto& p : partes) {
        p.largoS = g.largoS;
        p.entradaCadaS = g.entradaCadaS;
        p.sincronia = g.sincronia;
        p.rotulo = g.rotulo;
        p.claveMax = g.claveMax;
        p.numeros = g.numeros;
    }
    std::atomic<int> siguiente{0};
    const int hilos = std::clamp(static_cast<int>(std::thread::hardware_concurrency()) / 2, 1, n);
    std::vector<std::thread> ts;
    for (int h = 0; h < hilos; ++h)
        ts.emplace_back([&] {
            for (int i; (i = siguiente.fetch_add(1)) < n;) {
                int qn = qp;
                const auto k = static_cast<std::size_t>(i);
                bien[k] = grabarPista(f, capa, kbps, i + 1, g.claveMax, qn, partes[k], errores[k]) ? 1 : 0;
            }
        });
    for (auto& t : ts) t.join();
    for (std::size_t k = 0; k < partes.size(); ++k) {
        if (!bien[k]) {
            error = errores[k];
            return false;
        }
        const auto corrido = static_cast<std::uint32_t>(g.datos.size());
        g.datos.insert(g.datos.end(), partes[k].datos.begin(), partes[k].datos.end());
        for (auto& p : partes[k].pistas) {
            for (auto& c : p.cuadros) c.desde += corrido;
            for (auto& c : p.entradas) c.desde += corrido;
            g.pistas.push_back(std::move(p));
        }
        std::vector<std::uint8_t>().swap(partes[k].datos);
    }
    return true;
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
    g.entradaCadaS = o.entradaCadaS;
    g.largoS = o.largoGrabadoS;
    g.numeros = std::max(0, o.numeros);
    g.rotulo = o.rotuloCapa;
    g.sincronia = o.sincronia;
    g.claveMax = o.claveMax;
    std::printf("hinchada: grabando %s (loop de %.1f s sin cuadros clave adentro, entradas cada %.2f s, clave de hasta "
                "%.1f cuadros promedio, %d invitados con su número, %s%s)\n",
                ruta.c_str(), g.largoS, g.entradaCadaS, g.claveMax, g.numeros,
                g.rotulo ? "cada capa con su definición en el centro" : "sin rótulo de la capa",
                g.sincronia ? ", destello y pitido de sincronía" : "");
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
                // A calidad constante: el QP que da la tasa (lo busca grabarPista).
                int qp = -1;
                if (!grabarPista(*f, capa, kbps, -1, g.claveMax, qp, g, error)) return false;
                const PistaGrabada& p = g.pistas.back();
                double maxLoop = 0;
                for (std::size_t k = 1; k < p.cuadros.size(); ++k) maxLoop = std::max(maxLoop, static_cast<double>(p.cuadros[k].largo));
                double maxOtras = 0;
                for (std::size_t k = 1; k < p.entradas.size(); ++k)
                    maxOtras = std::max(maxOtras, static_cast<double>(p.entradas[k].largo));
                std::printf("  %-4s %4dx%-4d %2d cps %5d kbps: QP %2d, %.0f kbps reales; en veces el cuadro promedio: costura "
                            "%.1f, el mayor del loop %.1f, entrada %.1f, las de PLI hasta %.1f",
                            p.codec.c_str(), p.ancho, p.alto, p.fps, p.kbps, p.qp, p.kbpsReales(),
                            p.cuadros[0].largo / p.promedioBytes(), maxLoop / p.promedioBytes(),
                            p.entradas[0].largo / p.promedioBytes(), maxOtras / p.promedioBytes());
                // La tasa principal de la capa, además, con el número de cada invitado.
                if (conNumeros && static_cast<int>(t) < capa.conNumero) {
                    std::fflush(stdout);
                    if (!grabarNumeros(*f, capa, kbps, qp, g, error)) return false;
                    std::printf(" (+%d con número)", g.numeros);
                }
                std::printf("\n");
                std::fflush(stdout);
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
    std::vector<std::vector<rtc::scoped_refptr<webrtc::EncodedImageBuffer>>> bufs;         ///< por pista, el loop
    std::vector<std::vector<rtc::scoped_refptr<webrtc::EncodedImageBuffer>>> bufsEntradas; ///< por pista, las entradas
    std::vector<std::vector<std::uint8_t>> voz, silencio; ///< paquetes Opus
    std::vector<webrtc::SdpVideoFormat> formatos;

    std::size_t indice(const PistaGrabada* p) const { return static_cast<std::size_t>(p - g.pistas.data()); }
};

namespace {

/// La fase del loop (0..n−1) que le toca al instante `us` (reloj de libwebrtc, el mismo
/// en todos los procesos): el cuadro 0 en los múltiplos del largo del loop.
std::size_t faseDelReloj(std::int64_t us, int fps, std::size_t n) {
    if (n == 0 || fps <= 0) return 0;
    const std::int64_t cuadro = (us * fps + 500000) / 1000000;
    return static_cast<std::size_t>(cuadro % static_cast<std::int64_t>(n));
}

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
            // El ritmo de la capa es el de lo grabado (si la fuente da para tanto): el loop
            // avanza un cuadro por cuadro entregado y va en fase con el reloj.
            c.fps = std::clamp(p->fps, 1, fuenteFps_);
            c.tasas = r_->g.tasas(*p);
            c.comun = p;
            c.pista = p;
            // Si ya había una capa igual (otra InitEncode por un cambio de parámetros), sigue
            // donde iba, con lo que mandaba (el cambio de tasa espera una entrada).
            if (i < static_cast<int>(capas_.size()) && capas_[i].pista && capas_[i].pista->alto == p->alto &&
                capas_[i].pista->fps == p->fps) {
                const Capa& v = capas_[i];
                c.pista = v.pista;
                c.pos = v.pos;
                c.estuvoActiva = v.estuvoActiva;
                c.ultimoUs = v.ultimoUs;
                c.ultimoCuadro = v.ultimoCuadro;
                c.largoValido = v.largoValido;
                c.frameNum = v.frameNum;
                c.pendiente = v.pendiente;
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
        const std::int64_t tUs = f.timestamp_us() > 0 ? f.timestamp_us() : rtc::TimeMicros();
        for (std::size_t i = 0; i < capas_.size(); ++i) {
            Capa& c = capas_[i];
            const bool pideClave = tipos && i < tipos->size() && (*tipos)[i] == webrtc::VideoFrameType::kVideoFrameKey;
            const bool activa = c.activaCodec && c.asignadoKbps != 0;
            if (!activa) {
                c.estuvoActiva = false;
                c.ultimoUs = -1;
                continue;
            }
            // El fps de la capa: los cuadros de la capa van en SU grilla del reloj. Se manda el
            // cuadro de la fuente en que cambia round(t·fps) (el más cercano a cada k/fps), y su
            // contenido es la fase de ese k (faseDelReloj): el cuadro k de la capa sale en k/fps
            // (± medio cuadro de la fuente) en TODOS los invitados. Antes se mandaba uno de cada
            // tantos contados desde que la capa arrancó (un crédito): una capa de 15 sobre una
            // fuente de 30 caía en los cuadros pares o en los impares según cada invitado, y la de
            // los impares mandaba cada contenido 33 ms antes o después (o, con la fase redondeada
            // del otro lado y la tolerancia de 1 cuadro, 66 ms tarde para siempre): un receptor
            // que muestra por la hora de llegada/captura veía los destellos 66 ms corridos.
            if (pideClave) c.pendiente = true;
            const std::int64_t cuadroCapa = (tUs * c.fps + 500000) / 1000000;
            if (cuadroCapa == c.ultimoCuadro) continue;
            c.ultimoCuadro = cuadroCapa;
            elegirTasa(i, c, ahoraMs);
            // Lo que hay que mandar: la tasa elegida, con el número del invitado si se grabó.
            const PistaGrabada* objetivo = conNumero(c.comun);
            const std::size_t n = objetivo->cuadros.size();
            // La fase del loop la da el reloj (el mismo en todos los procesos de la máquina):
            // el cuadro 0 (el destello) sale en los múltiplos del largo del loop, y el audio
            // usa el mismo reloj (el pitido cae con el destello). Ver README: Sincronía.
            const std::size_t fase = faseDelReloj(tUs, objetivo->fps, n);
            if (pideClave || !c.estuvoActiva) c.pendiente = true;
            if (c.estuvoActiva && n == c.pista->cuadros.size()) {
                // Corrido del reloj (cuadros que libwebrtc no le pasó, una fuente atrasada): se
                // vuelve a poner en fase en la próxima entrada. Con la capa en su grilla, un
                // cuadro corrido ya es un corrimiento (antes se toleraba uno: 66 ms en 15 cps).
                std::int64_t d = static_cast<std::int64_t>(c.pos) - static_cast<std::int64_t>(fase);
                const std::int64_t nn = static_cast<std::int64_t>(n);
                d = ((d % nn) + nn + nn / 2) % nn - nn / 2;
                if (d != 0 && objetivo->fps <= fuenteFps_) c.pendiente = true;
            }
            if (c.pendiente || objetivo != c.pista) {
                // Una entrada: la de ESTA fase del reloj (la capa va en su grilla: pasa por
                // todas). Antes también la del cuadro anterior, que dejaba el contenido un
                // cuadro atrás de su hora.
                const std::size_t faseE = fase;
                const int e = objetivo->entradaEn(fase);
                if (e >= 0) {
                    c.pista = objetivo;
                    c.pos = faseE;
                    c.pendiente = false;
                    c.estuvoActiva = true;
                    c.largoValido = e == 0;
                    c.frameNum = 0;
                    c.ultimoUs = -1; // después de una entrada el intervalo no cuenta para el ritmo
                    g_saltos.fetch_add(1, std::memory_order_relaxed);
                    entregar(i, c, f, r_->bufsEntradas[r_->indice(c.pista)][static_cast<std::size_t>(e)], true);
                    c.pos = (c.pos + 1) % n;
                    continue;
                }
                // Sin nada que mostrar todavía: espera su entrada (a lo sumo --clave-cada).
                // Si ya mandaba, sigue con lo suyo mientras tanto (los demás que lo miran
                // no necesitan el clave).
                if (!c.estuvoActiva) continue;
            }
            const std::size_t idx = r_->indice(c.pista);
            if (c.pos == 0 && !c.largoValido) {
                // La costura copia el clave de entrada de la fase 0; si se entró por otra
                // fase, ese no está: va el clave de entrada en su lugar (una vez).
                c.largoValido = true;
                c.frameNum = 0;
                g_saltos.fetch_add(1, std::memory_order_relaxed);
                entregar(i, c, f, r_->bufsEntradas[idx][0], true);
            } else {
                c.frameNum = (c.frameNum + 1) % 16;
                entregar(i, c, f, r_->bufs[idx][c.pos], false);
            }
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
        std::int64_t ultimoCuadro = -1; ///< el último cuadro de su grilla (round(t·fps)) que mandó
        const PistaGrabada* comun = nullptr; ///< la tasa elegida (sin número)
        const PistaGrabada* pista = nullptr; ///< la que se está mandando
        std::vector<const PistaGrabada*> tasas;
        std::size_t pos = 0;     ///< el cuadro del loop que sigue
        bool pendiente = false;  ///< hace falta una entrada (PLI/FIR, capa que se prende, fuera de fase)
        bool largoValido = false; ///< el decodificador tiene el clave de la fase 0 (la costura lo copia)
        int frameNum = 0;        ///< H.264: el frame_num del último cuadro (0 en el IDR)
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

    void entregar(std::size_t i, Capa& c, const webrtc::VideoFrame& f, const rtc::scoped_refptr<webrtc::EncodedImageBuffer>& buf,
                  bool clave) {
        // El ritmo: en las capas a fps completo, cuánto se aparta el intervalo del período.
        const std::int64_t us = rtc::TimeMicros();
        if (c.fps == fuenteFps_ && c.ultimoUs >= 0) {
            const double desvio = std::abs(static_cast<double>(us - c.ultimoUs) / 1000.0 - 1000.0 / c.fps);
            g_ritmo[std::min<std::size_t>(500, static_cast<std::size_t>(std::lround(desvio)))].fetch_add(1, std::memory_order_relaxed);
        }
        c.ultimoUs = us;
        webrtc::EncodedImage img;
        if (tipo_ == webrtc::kVideoCodecH264 && !clave) {
            // El frame_num corrido desde el último IDR (un byte; ver H264Lazo.hpp). Los
            // búferes son de todos: se manda una copia.
            auto copia = webrtc::EncodedImageBuffer::Create(buf->data(), buf->size());
            h264::ponerFrameNum(copia->data(), copia->size(), c.frameNum);
            img.SetEncodedData(copia);
        } else {
            img.SetEncodedData(buf);
        }
        img._encodedWidth = static_cast<uint32_t>(c.pista->ancho);
        img._encodedHeight = static_cast<uint32_t>(c.pista->alto);
        img.SetRtpTimestamp(f.timestamp());
        img.capture_time_ms_ = f.render_time_ms();
        img._frameType = clave ? webrtc::VideoFrameType::kVideoFrameKey : webrtc::VideoFrameType::kVideoFrameDelta;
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
            info.codecSpecific.H264.idr_frame = clave;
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
    if (g.sincronia != o.sincronia)
        return g.sincronia ? "está grabado con destello y pitido (y se pidió --sincronia no)"
                           : "está grabado sin destello ni pitido (--sincronia si)";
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
        std::vector<rtc::scoped_refptr<webrtc::EncodedImageBuffer>> es;
        for (const auto& c : p.entradas) es.push_back(webrtc::EncodedImageBuffer::Create(d.g.bytes(c), c.largo));
        d.bufsEntradas.push_back(std::move(es));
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
        return [d](std::int64_t bloque, std::size_t n10, bool callado, rtc::Buffer& out) {
            // La fase del audio, del mismo reloj que la del video: el paquete que sale en el
            // bloque `bloque` (de 20 ms) trae los 20 ms anteriores, o sea el paquete
            // bloque − 1 del loop (voz y silencio duran lo mismo que el video). Con paquetes
            // de 20 ms grabados, otro ptime negociado igual manda uno por bloque.
            const auto& lista = callado && !d->silencio.empty() ? d->silencio : d->voz;
            const std::int64_t ms = bloque * static_cast<std::int64_t>(10 * n10);
            const std::int64_t k = ms / std::max(1, d->g.audioMs) - 1;
            const std::int64_t n = static_cast<std::int64_t>(lista.size());
            const auto& p = lista[static_cast<std::size_t>(((k % n) + n) % n)];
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
