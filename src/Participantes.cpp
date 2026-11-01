// ============================================================================
// src/Participantes.cpp — ver Participantes.hpp
// ============================================================================
#include "Participantes.hpp"

#include "LiveKitProto.hpp"

#include "api/make_ref_counted.h"
#include "api/stats/rtc_stats_collector_callback.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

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

class CbCrear : public webrtc::CreateSessionDescriptionObserver {
   public:
    explicit CbCrear(std::function<void(webrtc::SessionDescriptionInterface*, std::string)> f) : f_(std::move(f)) {}
    void OnSuccess(webrtc::SessionDescriptionInterface* d) override { f_(d, {}); }
    void OnFailure(webrtc::RTCError e) override { f_(nullptr, e.message()); }

   private:
    std::function<void(webrtc::SessionDescriptionInterface*, std::string)> f_;
};

class CbLocal : public webrtc::SetLocalDescriptionObserverInterface {
   public:
    explicit CbLocal(std::function<void(std::string)> f) : f_(std::move(f)) {}
    void OnSetLocalDescriptionComplete(webrtc::RTCError e) override { f_(e.ok() ? std::string() : std::string(e.message())); }

   private:
    std::function<void(std::string)> f_;
};

class CbRemota : public webrtc::SetRemoteDescriptionObserverInterface {
   public:
    explicit CbRemota(std::function<void(std::string)> f) : f_(std::move(f)) {}
    void OnSetRemoteDescriptionComplete(webrtc::RTCError e) override { f_(e.ok() ? std::string() : std::string(e.message())); }

   private:
    std::function<void(std::string)> f_;
};

class CbStats : public webrtc::RTCStatsCollectorCallback {
   public:
    explicit CbStats(std::function<void(const rtc::scoped_refptr<const webrtc::RTCStatsReport>&)> f) : f_(std::move(f)) {}
    void OnStatsDelivered(const rtc::scoped_refptr<const webrtc::RTCStatsReport>& r) override { f_(r); }

   private:
    std::function<void(const rtc::scoped_refptr<const webrtc::RTCStatsReport>&)> f_;
};

} // namespace

struct Participante::Observador : webrtc::PeerConnectionObserver {
    std::weak_ptr<Participante> p;
    int cual = 0;
    void OnSignalingChange(webrtc::PeerConnectionInterface::SignalingState) override {}
    void OnDataChannel(rtc::scoped_refptr<webrtc::DataChannelInterface>) override {}
    void OnIceGatheringChange(webrtc::PeerConnectionInterface::IceGatheringState) override {}
    void OnIceCandidate(const webrtc::IceCandidateInterface* c) override {
        if (auto s = p.lock()) s->alCandidato(cual, c);
    }
    void OnTrack(rtc::scoped_refptr<webrtc::RtpTransceiverInterface> t) override {
        if (auto s = p.lock()) s->alPista(cual, t);
    }
    void OnConnectionChange(webrtc::PeerConnectionInterface::PeerConnectionState e) override {
        if (auto s = p.lock()) s->alEstado(cual, e);
    }
};

void Participante::depurar(const std::string& texto) const {
    static const bool activo = std::getenv("HINCHADA_DEPURAR") != nullptr;
    if (activo) std::fprintf(stderr, "[%s] %s\n", a_.identidad.c_str(), texto.c_str());
}

Participante::Participante(Contexto& c, Asignado a, Grupo g, Fabrica& f)
    : c_(c), a_(std::move(a)), g_(std::move(g)), fab_(f) {}

Participante::~Participante() = default;

void Participante::enHilo(std::function<void(Participante&)> f) {
    std::weak_ptr<Participante> w = weak_from_this();
    fab_.tarea([w, f = std::move(f)] {
        if (auto s = w.lock()) f(*s);
    });
}

void Participante::enHiloEn(int ms, std::function<void(Participante&)> f) {
    std::weak_ptr<Participante> w = weak_from_this();
    fab_.tareaEn(ms, [w, f = std::move(f)] {
        if (auto s = w.lock()) f(*s);
    });
}

void Participante::arrancar() {
    enHilo([](Participante& p) {
        p.inicio_ = Reloj::now();
        p.etapa("conectando");
        p.conectar();
    });
}

void Participante::salir(std::function<void()> listo) {
    auto yo = shared_from_this(); // vive hasta salir
    fab_.tarea([yo, listo = std::move(listo)] {
        yo->saliendo_ = true;
        yo->cerrarTodo();
        yo->soltarSumideros();
        yo->soltarPistas();
        yo->etapa("terminado");
        if (listo) listo();
    });
}

void Participante::etapa(const std::string& e) {
    if (e == "conectado" && unionMs_ < 0)
        unionMs_ = std::chrono::duration<double, std::milli>(Reloj::now() - inicio_).count();
    etapa_ = e;
}

rtc::scoped_refptr<webrtc::PeerConnectionInterface> Participante::crearPc(
    int cual, const webrtc::PeerConnectionInterface::RTCConfiguration& c, std::string& error) {
    auto obs = std::make_unique<Observador>();
    obs->p = weak_from_this();
    obs->cual = cual;
    webrtc::PeerConnectionDependencies deps(obs.get());
    auto r = fab_.pcf()->CreatePeerConnectionOrError(c, std::move(deps));
    if (!r.ok()) {
        error = std::string("no se pudo crear la PeerConnection: ") + r.error().message();
        return nullptr;
    }
    observadores_.push_back(std::move(obs)); // vive lo mismo que el participante
    auto pc = r.MoveValue();
    stats_[pc.get()] = std::make_unique<EstadoStats>();
    return pc;
}

Participante::Pistas Participante::crearPistas(webrtc::PeerConnectionInterface* pc,
                                               const std::vector<webrtc::RtpEncodingParameters>& capas, bool red) {
    Pistas p;
    const std::string stream = a_.identidad;
    if (g_.video) {
        fuenteVideo_ = rtc::make_ref_counted<FuenteVideo>();
        p.cidVideo = a_.identidad + "-camara";
        auto pista = fab_.pcf()->CreateVideoTrack(fuenteVideo_, p.cidVideo);
        webrtc::RtpTransceiverInit init;
        init.direction = webrtc::RtpTransceiverDirection::kSendOnly;
        init.stream_ids = {stream};
        init.send_encodings = capas;
        auto r = pc->AddTransceiver(pista, init);
        if (r.ok()) {
            p.video = r.MoveValue();
            preferirCodec(fab_.pcf(), p.video.get(), cricket::MEDIA_TYPE_VIDEO, g_.codec);
            c_.emisora->agregarVideo(g_.ancho, g_.alto, g_.fps, fuenteVideo_, c_.compartido);
        } else {
            fallo(std::string("no se pudo agregar el video: ") + r.error().message());
        }
    }
    if (g_.audio) {
        fuenteAudio_ = rtc::make_ref_counted<FuenteAudio>();
        p.cidAudio = a_.identidad + "-microfono";
        auto pista = fab_.pcf()->CreateAudioTrack(p.cidAudio, fuenteAudio_.get());
        webrtc::RtpTransceiverInit init;
        init.direction = webrtc::RtpTransceiverDirection::kSendOnly;
        init.stream_ids = {stream};
        webrtc::RtpEncodingParameters e;
        e.max_bitrate_bps = 48000; // AudioPresets.music, el defecto del SDK
        e.network_priority = webrtc::Priority::kHigh;
        e.bitrate_priority = 4.0; // «high»
        init.send_encodings = {e};
        auto r = pc->AddTransceiver(pista, init);
        if (r.ok()) {
            p.audio = r.MoveValue();
            // El SDK manda RED (Opus redundante) por defecto: va primero.
            preferirCodec(fab_.pcf(), p.audio.get(), cricket::MEDIA_TYPE_AUDIO, red ? "red" : "opus");
            c_.emisora->agregarAudio(fuenteAudio_);
        } else {
            fallo(std::string("no se pudo agregar el audio: ") + r.error().message());
        }
    }
    return p;
}

void Participante::soltarPistas() {
    if (fuenteVideo_) c_.emisora->quitarVideo(fuenteVideo_.get());
    if (fuenteAudio_) c_.emisora->quitarAudio(fuenteAudio_.get());
    fuenteVideo_ = nullptr;
    fuenteAudio_ = nullptr;
}

void Participante::engancharVideo(rtc::scoped_refptr<webrtc::RtpTransceiverInterface> t) {
    auto pista = t->receiver()->track();
    if (!pista || pista->kind() != webrtc::MediaStreamTrackInterface::kVideoKind) return;
    auto video = rtc::scoped_refptr<webrtc::VideoTrackInterface>(static_cast<webrtc::VideoTrackInterface*>(pista.get()));
    const std::string id = pista->id();
    if (sumideros_.count(id)) return;
    Sumidero s{video, std::make_unique<SumideroVideo>()};
    video->AddOrUpdateSink(s.s.get(), rtc::VideoSinkWants());
    sumideros_[id] = std::move(s);
}

void Participante::soltarSumideros() {
    for (auto& [id, s] : sumideros_) s.pista->RemoveSink(s.s.get());
    sumideros_.clear();
}

void Participante::ofertar(webrtc::PeerConnectionInterface* pc, std::function<void(std::string, std::string)> listo) {
    rtc::scoped_refptr<webrtc::PeerConnectionInterface> ref(pc);
    std::weak_ptr<Participante> w = weak_from_this();
    pc->CreateOffer(rtc::make_ref_counted<CbCrear>([ref, w, listo](webrtc::SessionDescriptionInterface* d, std::string err) {
                        if (!d) {
                            listo({}, "createOffer: " + err);
                            return;
                        }
                        std::string sdp;
                        d->ToString(&sdp);
                        ref->SetLocalDescription(std::unique_ptr<webrtc::SessionDescriptionInterface>(d),
                                                 rtc::make_ref_counted<CbLocal>([listo, sdp](std::string e) {
                                                     listo(e.empty() ? sdp : std::string(), e.empty() ? e : "setLocal: " + e);
                                                 }));
                    }).get(),
                    webrtc::PeerConnectionInterface::RTCOfferAnswerOptions());
}

void Participante::responder(webrtc::PeerConnectionInterface* pc, std::function<void(std::string, std::string)> listo) {
    rtc::scoped_refptr<webrtc::PeerConnectionInterface> ref(pc);
    pc->CreateAnswer(rtc::make_ref_counted<CbCrear>([ref, listo](webrtc::SessionDescriptionInterface* d, std::string err) {
                         if (!d) {
                             listo({}, "createAnswer: " + err);
                             return;
                         }
                         std::string sdp;
                         d->ToString(&sdp);
                         ref->SetLocalDescription(std::unique_ptr<webrtc::SessionDescriptionInterface>(d),
                                                  rtc::make_ref_counted<CbLocal>([listo, sdp](std::string e) {
                                                      listo(e.empty() ? sdp : std::string(), e.empty() ? e : "setLocal: " + e);
                                                  }));
                     }).get(),
                     webrtc::PeerConnectionInterface::RTCOfferAnswerOptions());
}

void Participante::remota(webrtc::PeerConnectionInterface* pc, webrtc::SdpType tipo, const std::string& sdp,
                          std::function<void(std::string)> listo) {
    webrtc::SdpParseError err;
    auto d = webrtc::CreateSessionDescription(tipo, sdp, &err);
    if (!d) {
        listo("SDP del servidor no válido: " + err.description);
        return;
    }
    pc->SetRemoteDescription(std::move(d), rtc::make_ref_counted<CbRemota>(std::move(listo)));
}

void Participante::agregarCandidato(webrtc::PeerConnectionInterface* pc, const std::string& json) {
    if (!pc) return;
    std::string cand, mid;
    int idx = 0;
    if (!lk::candidatoDeJson(json, cand, mid, idx) || cand.empty()) return;
    webrtc::SdpParseError err;
    std::unique_ptr<webrtc::IceCandidateInterface> c(webrtc::CreateIceCandidate(mid, idx, cand, &err));
    if (c) pc->AddIceCandidate(std::move(c), [](webrtc::RTCError) {});
}

void Participante::medir(std::function<void(MuestraParticipante)> listo) {
    // Una sola medición en vuelo: si el hilo está atrasado no se apilan pedidos.
    if (midiendo_.exchange(true)) return;
    listo = [w = weak_from_this(), f = std::move(listo)](MuestraParticipante m) {
        if (auto s = w.lock()) s->midiendo_ = false;
        f(std::move(m));
    };
    enHilo([listo = std::move(listo)](Participante& p) {
        auto m = std::make_shared<MuestraParticipante>();
        m->identidad = p.a_.identidad;
        m->grupo = p.a_.grupo;
        m->estado = p.etapa_;
        m->error = p.error_;
        m->reconexiones = p.reconexiones_;
        m->unionMs = p.unionMs_;
        m->dynacast = p.dynacast_;
        m->senalRttMs = p.senalRttMs_;
        p.dynacast_ = 0;
        const auto pcs = p.conexiones();
        if (pcs.empty() || p.saliendo_) {
            listo(*m);
            return;
        }
        auto faltan = std::make_shared<int>(static_cast<int>(pcs.size()));
        std::weak_ptr<Participante> w = p.weak_from_this();
        for (auto* pc : pcs) {
            pc->GetStats(rtc::make_ref_counted<CbStats>([w, pc, m, faltan, listo](const rtc::scoped_refptr<const webrtc::RTCStatsReport>& r) {
                             auto s = w.lock();
                             if (s && r) {
                                 auto it = s->stats_.find(pc);
                                 if (it != s->stats_.end()) {
                                     Participante* yo = s.get();
                                     it->second->leer(
                                         *r, *m, [yo](const std::string& mid, const std::string& t) { return yo->pistaRecibida(mid, t); },
                                         [yo](const std::string& t) { return yo->pistaPropia(t); },
                                         [yo](const std::string& t) -> std::int64_t {
                                             const auto it2 = yo->sumideros_.find(t);
                                             return it2 == yo->sumideros_.end() ? -1 : static_cast<std::int64_t>(it2->second.s->cuadros());
                                         },
                                         [yo](const std::string& sid) {
                                             const auto it2 = yo->publicadorDe_.find(sid);
                                             return it2 == yo->publicadorDe_.end() ? std::string() : it2->second;
                                         });
                                 }
                             }
                             if (--*faltan == 0) listo(*m);
                         }).get());
        }
    });
}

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
