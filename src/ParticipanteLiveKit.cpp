// ============================================================================
// src/ParticipanteLiveKit.cpp — un participante de LiveKit, como el SDK oficial
//
// Contra livekit-server 1.13 y el SDK de JavaScript 2.23 (protocolo 17):
//   - Camino v1 (/rtc/v1, una sola PeerConnection, el defecto del SDK 2.x): la
//     oferta inicial va con la unión (JoinRequest.publisher_offer) con los canales
//     de datos y 3+3 secciones recvonly; lo que se recibe llega por esa misma
//     conexión (mid_to_track_id dice qué pista va en cada mid); si el servidor
//     pide más secciones (MediaSectionsRequirement) se agregan y se renegocia.
//   - Camino v0 (/rtc, dos PeerConnection: publicador y suscriptor), para
//     servidores viejos: si /rtc/v1 da 404, se cae a v0 (como el SDK).
//   - Publica con AddTrackRequest + transceptor sendonly; video con las capas de
//     simulcast del SDK (q/h/f) y VP8 por defecto; audio Opus con RED primero.
//   - Dynacast: SubscribedQualityUpdate apaga y prende capas (encodings.active).
//   - Stream adaptativo: por cada video recibido pide su tamaño (UpdateTrackSettings).
//   - Ping/pong según JoinResponse (ping_interval, ping_timeout), Leave, refresh_token.
//   - Si se corta: vuelve a entrar entero (reconexión completa) y lo cuenta.
// ============================================================================
#include "LiveKitProto.hpp"
#include "Participantes.hpp"
#include "Token.hpp"

#include "api/data_channel_interface.h"

#include <algorithm>
#include <atomic>
#include <set>

namespace hinchada {
namespace {

using Pc = rtc::scoped_refptr<webrtc::PeerConnectionInterface>;
constexpr int kPub = 0, kSub = 1;

std::int64_t ahoraMsReloj() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

class ParticipanteLiveKit : public Participante {
   public:
    using Participante::Participante;

   protected:
    void conectar() override {
        v1_ = c_.o.livekitCamino != "v0" && !caerAV0_;
        idOferta_ = 0;
        midAPista_.clear();
        pedidas_.clear();
        pendientesPub_.clear();
        pendientesSub_.clear();
        remotaPub_ = remotaSub_ = false;
        esperandoRespuesta_ = negociarDespues_ = false;
        publicado_ = false;
        ultimoPong_ = Participante::Reloj::now();
        vivo_->store(ultimoPong_.time_since_epoch().count());
        const bool autoSuscribir = g_.suscribir == "todos";
        lk::PedidoUnion u;
        u.autoSuscribir = autoSuscribir;
        u.streamAdaptativo = true;
        u.version = "hinchada";
#if defined(__APPLE__)
        u.so = "macos";
#elif defined(_WIN32)
        u.so = "windows";
#else
        u.so = "linux";
#endif
        std::string base = c_.o.url;
        while (!base.empty() && base.back() == '/') base.pop_back();
        const std::string token = tokenActual();
        if (v1_) {
            // La conexión del publicador antes de la unión, con su oferta inicial.
            std::string err;
            pub_ = crearPc(kPub, configuracionPc({}, false), err);
            if (!pub_) return fallar(err);
            canales(pub_.get());
            for (int i = 0; i < 3; ++i) recibirEn(pub_.get(), cricket::MEDIA_TYPE_AUDIO);
            for (int i = 0; i < 3; ++i) recibirEn(pub_.get(), cricket::MEDIA_TYPE_VIDEO);
            std::weak_ptr<Participante> w = debil();
            const int gen = generacion_;
            ofertar(pub_.get(), [w, u, base, token, gen](std::string sdp, std::string err) mutable {
                auto s = w.lock();
                if (!s) return;
                auto* yo = static_cast<ParticipanteLiveKit*>(s.get());
                yo->fab_.tarea([w, u, base, token, sdp, err, gen]() mutable {
                    auto s2 = w.lock();
                    if (!s2) return;
                    auto* yo2 = static_cast<ParticipanteLiveKit*>(s2.get());
                    if (yo2->generacion_ != gen || yo2->saliendo_) return;
                    if (!err.empty()) return yo2->fallar(err);
                    u.ofertaPublicador = {"offer", sdp, ++yo2->idOferta_, {}};
                    yo2->esperandoRespuesta_ = true;
                    yo2->abrirWs(base + "/rtc/v1?access_token=" + codificarUrl(token) + "&join_request=" + lk::joinRequestBase64(u));
                });
            });
        } else {
            abrirWs(base + "/rtc?access_token=" + codificarUrl(token) + "&" + lk::parametrosV0(u));
        }
    }

    void cerrarTodo() override {
        // El aviso de salida sale antes que el cierre (misma cola del WebSocket).
        if (ws_) c_.red->enviar(ws_, lk::pedidoSalir());
        cerrarConexiones();
    }

    std::vector<webrtc::PeerConnectionInterface*> conexiones() override {
        std::vector<webrtc::PeerConnectionInterface*> v;
        if (pub_) v.push_back(pub_.get());
        if (sub_) v.push_back(sub_.get());
        return v;
    }

    std::string pistaRecibida(const std::string& mid, const std::string& trackId) override {
        if (v1_) {
            const auto it = midAPista_.find(mid);
            if (it != midAPista_.end()) return it->second;
        }
        return trackId;
    }

    std::string pistaPropia(const std::string& trackId) override {
        const auto it = sidPropio_.find(trackId);
        return it == sidPropio_.end() ? trackId : it->second;
    }

    void alCandidato(int cual, const webrtc::IceCandidateInterface* c) override {
        if (!ws_) return;
        std::string s;
        c->ToString(&s);
        c_.red->enviar(ws_, lk::pedidoTrickle(lk::candidatoAJson(s, c->sdp_mid(), c->sdp_mline_index()),
                                              cual == kPub ? lk::kPublicador : lk::kSuscriptor));
    }

    void alPista(int, rtc::scoped_refptr<webrtc::RtpTransceiverInterface> t) override {
        if (saliendo_) return;
        engancharVideo(t);
        auto pista = t->receiver()->track();
        if (!pista || pista->kind() != webrtc::MediaStreamTrackInterface::kVideoKind) return;
        // Stream adaptativo: el tamaño en que se va a ver (o el publicado, si es «auto»).
        const std::string sid = pistaRecibida(t->mid().value_or(""), pista->id());
        depurar("pista recibida mid " + t->mid().value_or("-") + " id " + pista->id() + " -> " + sid);
        if (sid.empty() || sid.rfind("TR_", 0) != 0) return;
        if (pedidas_.insert(sid).second) pedirTamano(sid);
    }

    /// v1: cada respuesta puede asignar pistas a mids que ya existían (OnTrack no
    /// vuelve a avisar): se pide el tamaño de los videos nuevos.
    void revisarMapeo() {
        if (!v1_ || !pub_) return;
        for (const auto& t : pub_->GetTransceivers()) {
            if (t->media_type() != cricket::MEDIA_TYPE_VIDEO || !t->mid()) continue;
            const auto it = midAPista_.find(*t->mid());
            if (it == midAPista_.end() || it->second.rfind("TR_", 0) != 0) continue;
            engancharVideo(t);
            if (pedidas_.insert(it->second).second) pedirTamano(it->second);
        }
    }

    void alEstado(int cual, webrtc::PeerConnectionInterface::PeerConnectionState e) override {
        using S = webrtc::PeerConnectionInterface::PeerConnectionState;
        if (saliendo_) return;
        const bool primaria = v1_ ? cual == kPub : (suscriptorPrimario_ ? cual == kSub : cual == kPub);
        if (e == S::kConnected && primaria) {
            etapa("conectado");
        } else if (e == S::kFailed && (primaria || cual == kPub)) {
            caido("la conexión WebRTC falló (ICE)");
        }
    }

   private:
    // --- Señalización ---------------------------------------------------------------

    void abrirWs(const std::string& url) {
        std::weak_ptr<Participante> w = debil();
        Fabrica* fab = &fab_;
        ws_ = c_.red->abrir(
            url, [] {},
            [w, fab, vivo = vivo_](std::string datos, bool) {
                // La señal está viva aunque este hilo esté atrasado: se anota acá, en el de la red.
                vivo->store(Participante::Reloj::now().time_since_epoch().count());
                fab->tarea([w, d = std::move(datos)] {
                    if (auto s = w.lock()) static_cast<ParticipanteLiveKit*>(s.get())->manejar(d);
                });
            },
            [w, fab](int codigo, const std::string& motivo) {
                fab->tarea([w, codigo, motivo] {
                    if (auto s = w.lock()) static_cast<ParticipanteLiveKit*>(s.get())->wsCerrado(codigo, motivo);
                });
            });
    }

    void wsCerrado(int codigo, const std::string& motivo) {
        ws_ = 0;
        if (saliendo_) return;
        if (v1_ && codigo == 404 && c_.o.livekitCamino == "auto") {
            // Servidor viejo sin /rtc/v1: como el SDK, a v0 (dos conexiones).
            caerAV0_ = true;
            cerrarConexiones();
            conectar();
            return;
        }
        if (codigo == 401 || codigo == 403) {
            // Token rechazado: no tiene sentido reintentar.
            etapa("fallido");
            fallo("el servidor rechazó el token (" + std::to_string(codigo) + "): " + motivo);
            cerrarConexiones();
            return;
        }
        caido(codigo > 0 ? "HTTP " + std::to_string(codigo) + ": " + motivo : motivo);
    }

    void manejar(const std::string& datos) {
        if (saliendo_) return;
        const lk::Respuesta r = lk::leerRespuesta(datos);
        using T = lk::Respuesta::Tipo;
        switch (r.tipo) {
            case T::Union: alUnirse(r.union_); break;
            case T::Respuesta: alRespuesta(r.descripcion); break;
            case T::Oferta: alOferta(r.descripcion); break;
            case T::Trickle: {
                webrtc::PeerConnectionInterface* pc = (v1_ || r.destino == lk::kPublicador) ? pub_.get() : sub_.get();
                const bool lista = (pc == pub_.get()) ? remotaPub_ : remotaSub_;
                if (!pc) break;
                if (lista) agregarCandidato(pc, r.candidato);
                else ((pc == pub_.get()) ? pendientesPub_ : pendientesSub_).push_back(r.candidato);
                break;
            }
            case T::Participantes: participantes(r.participantes); break;
            case T::PistaPublicada:
                sidPropio_[r.cid] = r.pista.sid;
                if (r.pista.tipo == lk::kVideo) sidVideo_ = r.pista.sid;
                break;
            case T::CalidadPedida: dynacast(r.calidad); break;
            case T::Salida:
                if (r.salida.accion == lk::kDesconectar) {
                    etapa("caido");
                    fallo("el servidor lo sacó de la sala (razón " + std::to_string(r.salida.razon) + ")");
                    cerrarConexiones();
                } else {
                    caido("el servidor pidió reconectar");
                }
                break;
            case T::Pong:
                ultimoPong_ = Participante::Reloj::now();
                if (r.pongUltimoPing > 0) senalRttMs_ = static_cast<double>(ahoraMsReloj() - r.pongUltimoPing);
                break;
            case T::TokenNuevo: token_ = r.token; break; // nunca se muestra
            case T::SeccionesMedios:
                if (pub_) {
                    for (std::uint32_t i = 0; i < r.audios; ++i) recibirEn(pub_.get(), cricket::MEDIA_TYPE_AUDIO);
                    for (std::uint32_t i = 0; i < r.videos; ++i) recibirEn(pub_.get(), cricket::MEDIA_TYPE_VIDEO);
                    negociar();
                }
                break;
            case T::RespuestaPedido:
                if (r.razon != 0) fallo("el servidor rechazó un pedido: " + r.error);
                break;
            default: break;
        }
    }

    void alUnirse(const lk::RespuestaUnion& u) {
        if (!u.urlAlternativa.empty()) fallo("el servidor sugiere otra URL: " + u.urlAlternativa);
        suscriptorPrimario_ = u.suscriptorPrimario;
        depurar("unido: servidor " + u.versionServidor + " protocolo " + std::to_string(u.protocoloServidor) +
                (v1_ ? " camino v1" : " camino v0") + (u.suscriptorPrimario ? " suscriptor primario" : "") + ", " +
                std::to_string(u.otros.size()) + " otros");
        version_ = u.versionServidor;
        std::vector<webrtc::PeerConnectionInterface::IceServer> ice;
        for (const lk::ServidorIce& s : u.ice) {
            webrtc::PeerConnectionInterface::IceServer i;
            i.urls = s.urls;
            i.username = s.usuario;
            i.password = s.credencial;
            ice.push_back(i);
        }
        participantes(u.otros);
        const auto conf = configuracionPc(ice, u.soloRelay);
        std::string err;
        if (v1_) {
            if (pub_) pub_->SetConfiguration(conf); // los servidores TURN del servidor
        } else {
            sub_ = crearPc(kSub, conf, err);
            pub_ = crearPc(kPub, conf, err);
            if (!sub_ || !pub_) return fallar(err);
            canales(pub_.get());
        }
        // Ping/pong como el SDK.
        pingIntervalo_ = u.pingIntervalo > 0 ? u.pingIntervalo : 5;
        pingTimeout_ = u.pingTimeout > 0 ? u.pingTimeout : 15;
        programarPing(++generacion_);
        // v0: se publica ya; v1: cuando se aplica la respuesta a la oferta inicial.
        if (!v1_) publicar();
        // Si no conecta en 30 s, se da por fallida esta vuelta.
        const int gen = generacion_;
        enHiloEn(30000, [gen](Participante& p) {
            auto& yo = static_cast<ParticipanteLiveKit&>(p);
            if (yo.generacion_ == gen && yo.etapa_ == "conectando") yo.caido("no conectó en 30 s");
        });
    }

    void alRespuesta(const lk::Descripcion& d) {
        if (!pub_) return;
        if (v1_)
            for (const auto& [mid, sid] : d.midAPista) midAPista_[mid] = sid;
        {
            std::string m;
            for (const auto& [mid, sid] : d.midAPista) m += " " + mid + "=" + sid;
            depurar("respuesta " + std::to_string(d.id) + ":" + m);
        }
        std::weak_ptr<Participante> w = debil();
        const int gen = generacion_;
        remota(pub_.get(), webrtc::SdpType::kAnswer, d.sdp, [w, gen](std::string err) {
            auto s = w.lock();
            if (!s) return;
            auto* yo = static_cast<ParticipanteLiveKit*>(s.get());
            yo->fab_.tarea([w, err, gen] {
                auto s2 = w.lock();
                if (!s2) return;
                auto* y = static_cast<ParticipanteLiveKit*>(s2.get());
                if (y->generacion_ != gen || !y->pub_) return; // de una conexión anterior
                if (!err.empty()) return y->fallo(err);
                y->remotaPub_ = true;
                for (const auto& c : y->pendientesPub_) y->agregarCandidato(y->pub_.get(), c);
                y->pendientesPub_.clear();
                y->esperandoRespuesta_ = false;
                y->revisarMapeo();
                if (y->v1_ && !y->publicado_) y->publicar();
                else if (y->negociarDespues_) y->negociar();
            });
        });
    }

    void alOferta(const lk::Descripcion& d) {
        webrtc::PeerConnectionInterface* pc = sub_ ? sub_.get() : pub_.get();
        if (!pc) return;
        if (v1_)
            for (const auto& [mid, sid] : d.midAPista) midAPista_[mid] = sid;
        const std::uint32_t id = d.id;
        std::weak_ptr<Participante> w = debil();
        rtc::scoped_refptr<webrtc::PeerConnectionInterface> ref(pc);
        const int gen = generacion_;
        remota(pc, webrtc::SdpType::kOffer, d.sdp, [w, id, ref, gen](std::string err) {
            auto s = w.lock();
            if (!s) return;
            s->enHilo([id, ref, err, gen](Participante& p) {
                auto& yo = static_cast<ParticipanteLiveKit&>(p);
                if (yo.generacion_ != gen) return; // de una conexión anterior
                if (!err.empty()) return yo.fallo(err);
                yo.remotaSub_ = true;
                for (const auto& c : yo.pendientesSub_) yo.agregarCandidato(ref.get(), c);
                yo.pendientesSub_.clear();
                std::weak_ptr<Participante> w2 = yo.debil();
                yo.responder(ref.get(), [w2, id](std::string sdp, std::string err2) {
                    auto s2 = w2.lock();
                    if (!s2) return;
                    s2->enHilo([id, sdp, err2](Participante& p2) {
                        auto& y = static_cast<ParticipanteLiveKit&>(p2);
                        if (!err2.empty()) return y.fallo(err2);
                        if (y.ws_) y.c_.red->enviar(y.ws_, lk::pedidoRespuesta({"answer", sdp, id, {}}));
                    });
                });
            });
        });
    }

    void participantes(const std::vector<lk::Participante>& ps) {
        std::vector<std::string> nuevas;
        for (const lk::Participante& p : ps) {
            if (p.estado == lk::kDesconectado) continue;
            for (const lk::Pista& t : p.pistas) {
                publicadorDe_[t.sid] = p.identidad;
                if (t.tipo == lk::kVideo) tamPublicado_[t.sid] = {static_cast<int>(t.ancho), static_cast<int>(t.alto)};
                // Suscripción a un subconjunto: los primeros N que publican.
                if (g_.suscribir != "todos" && g_.suscribir != "ninguno" && !suscriptas_.count(t.sid)) {
                    const int n = std::atoi(g_.suscribir.c_str());
                    if (publicadoresVistos_.count(p.identidad) || static_cast<int>(publicadoresVistos_.size()) < n) {
                        publicadoresVistos_.insert(p.identidad);
                        suscriptas_.insert(t.sid);
                        nuevas.push_back(t.sid);
                    }
                }
            }
        }
        if (!nuevas.empty() && ws_) c_.red->enviar(ws_, lk::pedidoSuscripcion(nuevas, true));
    }

    void pedirTamano(const std::string& sid) {
        if (!ws_) return;
        lk::AjustesPista a;
        a.pistas = {sid};
        a.ancho = static_cast<std::uint32_t>(g_.vistaAncho);
        a.alto = static_cast<std::uint32_t>(g_.vistaAlto);
        if (a.ancho == 0) {
            const auto it = tamPublicado_.find(sid);
            a.ancho = it != tamPublicado_.end() ? static_cast<std::uint32_t>(it->second.first) : 1280;
            a.alto = it != tamPublicado_.end() ? static_cast<std::uint32_t>(it->second.second) : 720;
        }
        depurar("pide " + sid + " a " + std::to_string(a.ancho) + "x" + std::to_string(a.alto));
        c_.red->enviar(ws_, lk::pedidoAjustes(a));
    }

    // --- Publicar y negociar ------------------------------------------------------------

    void canales(webrtc::PeerConnectionInterface* pc) {
        webrtc::DataChannelInit confiable;
        confiable.ordered = true;
        webrtc::DataChannelInit perdible;
        perdible.ordered = true;
        perdible.maxRetransmits = 0;
        auto a = pc->CreateDataChannelOrError("_reliable", &confiable);
        auto b = pc->CreateDataChannelOrError("_lossy", &perdible);
        if (a.ok()) canalesDatos_.push_back(a.MoveValue());
        if (b.ok()) canalesDatos_.push_back(b.MoveValue());
    }

    void recibirEn(webrtc::PeerConnectionInterface* pc, cricket::MediaType tipo) {
        webrtc::RtpTransceiverInit init;
        init.direction = webrtc::RtpTransceiverDirection::kRecvOnly;
        pc->AddTransceiver(tipo, init);
    }

    void publicar() {
        if (publicado_ || !pub_) return;
        publicado_ = true;
        if (!g_.video && !g_.audio) return;
        const auto capas = capasComoElSdk(g_.ancho, g_.alto, g_.fps, g_.simulcast, g_.codec);
        std::vector<webrtc::RtpEncodingParameters> encs;
        for (const CapaPublicada& c : capas) {
            webrtc::RtpEncodingParameters e;
            if (!c.rid.empty() && capas.size() > 1) e.rid = c.rid;
            e.max_bitrate_bps = c.bps;
            e.max_framerate = c.fps;
            e.scale_resolution_down_by = c.escala;
            encs.push_back(e);
        }
        const Pistas p = crearPistas(pub_.get(), {encs}, true);
        video_ = p.video;
        audio_ = p.audio;
        if (p.video) {
            lk::PedidoPista v;
            v.cid = p.cidVideo;
            v.nombre = "camera";
            v.tipo = lk::kVideo;
            v.fuente = lk::kCamara;
            v.ancho = static_cast<std::uint32_t>(g_.ancho);
            v.alto = static_cast<std::uint32_t>(g_.alto);
            v.codec = g_.codec;
            for (const CapaPublicada& c : capas)
                v.capas.push_back({capas.size() > 1 ? lk::calidadDeRid(c.rid) : lk::kAlta, static_cast<std::uint32_t>(c.ancho),
                                   static_cast<std::uint32_t>(c.alto), static_cast<std::uint32_t>(c.bps), 0, 0, ""});
            c_.red->enviar(ws_, lk::pedidoAgregarPista(v));
            capasPublicadas_ = capas;
        }
        if (p.audio) {
            lk::PedidoPista a;
            a.cid = p.cidAudio;
            a.nombre = "microphone";
            a.tipo = lk::kAudio;
            a.fuente = lk::kMicrofono;
            c_.red->enviar(ws_, lk::pedidoAgregarPista(a));
        }
        negociar();
    }

    void negociar() {
        if (!pub_ || !ws_) return;
        if (esperandoRespuesta_) {
            negociarDespues_ = true;
            return;
        }
        negociarDespues_ = false;
        esperandoRespuesta_ = true;
        std::weak_ptr<Participante> w = debil();
        const int gen = generacion_;
        ofertar(pub_.get(), [w, gen](std::string sdp, std::string err) {
            auto s = w.lock();
            if (!s) return;
            s->enHilo([sdp, err, gen](Participante& p) {
                auto& yo = static_cast<ParticipanteLiveKit&>(p);
                if (yo.generacion_ != gen) return;
                if (!err.empty()) {
                    yo.esperandoRespuesta_ = false;
                    return yo.fallo(err);
                }
                if (yo.ws_) yo.c_.red->enviar(yo.ws_, lk::pedidoOferta({"offer", sdp, ++yo.idOferta_, {}}));
            });
        });
    }

    /// Dynacast: el servidor dice qué capas necesita alguien; las demás se apagan.
    void dynacast(const lk::ActualizacionCalidad& q) {
        {
            std::string t = "dynacast " + q.pista + ":";
            for (const auto& c : q.porCodec) {
                t += " " + c.codec;
                for (const auto& x : c.calidades) t += std::string(" ") + lk::nombreCalidad(x.calidad) + (x.habilitada ? "+" : "-");
            }
            depurar(t);
        }
        if (!video_ || q.pista != sidVideo_) return;
        ++dynacast_;
        std::vector<lk::CalidadPedida> cal = q.calidades;
        for (const auto& c : q.porCodec) {
            std::string a = c.codec, b = g_.codec;
            std::transform(a.begin(), a.end(), a.begin(), ::tolower);
            if (a == b || a == "video/" + b) cal = c.calidades;
        }
        if (cal.empty()) return;
        auto params = video_->sender()->GetParameters();
        bool cambio = false;
        for (auto& e : params.encodings) {
            const int calidad = lk::calidadDeRid(e.rid.empty() ? "q" : e.rid);
            for (const auto& c : cal)
                if (c.calidad == calidad && e.active != c.habilitada) {
                    e.active = c.habilitada;
                    cambio = true;
                }
        }
        if (cambio) video_->sender()->SetParameters(params);
    }

    // --- Ping, caídas, reconexión ----------------------------------------------------------

    void programarPing(int gen) {
        enHiloEn(pingIntervalo_ * 1000, [gen](Participante& p) {
            auto& yo = static_cast<ParticipanteLiveKit&>(p);
            if (yo.generacion_ != gen || yo.saliendo_ || !yo.ws_) return;
            const auto ultimo = std::max(yo.ultimoPong_, Participante::Reloj::time_point(Participante::Reloj::duration(yo.vivo_->load())));
            if (Participante::Reloj::now() - ultimo > std::chrono::seconds(yo.pingTimeout_))
                return yo.caido("la señalización no contesta (ping)");
            const std::int64_t ms = ahoraMsReloj();
            yo.c_.red->enviar(yo.ws_, lk::pedidoPingViejo(ms));
            yo.c_.red->enviar(yo.ws_, lk::pedidoPing(ms, yo.senalRttMs_ > 0 ? static_cast<std::int64_t>(yo.senalRttMs_) : 0));
            yo.programarPing(gen);
        });
    }

    void cerrarConexiones() {
        ++generacion_;
        soltarSumideros();
        soltarPistas();
        if (ws_) {
            c_.red->cerrar(ws_);
            ws_ = 0;
        }
        canalesDatos_.clear();
        video_ = audio_ = nullptr;
        if (pub_) pub_->Close();
        if (sub_) sub_->Close();
        pub_ = sub_ = nullptr;
    }

    void caido(const std::string& motivo) {
        if (saliendo_) return;
        fallo(motivo);
        etapa("caido");
        cerrarConexiones();
        // Reconexión completa a los 2 s (el SDK hace lo mismo tras agotar la reanudación).
        enHiloEn(2000, [](Participante& p) {
            auto& yo = static_cast<ParticipanteLiveKit&>(p);
            if (yo.saliendo_ || yo.etapa_ != "caido") return;
            ++yo.reconexiones_;
            yo.etapa("reconectando");
            yo.conectar();
        });
    }

    void fallar(const std::string& error) {
        fallo(error);
        etapa("fallido");
        cerrarConexiones();
    }

    std::string tokenActual() {
        if (!token_.empty()) return token_;
        return a_.token;
    }

    bool v1_ = true, caerAV0_ = false;
    std::uint64_t ws_ = 0;
    Pc pub_, sub_;
    rtc::scoped_refptr<webrtc::RtpTransceiverInterface> video_, audio_;
    std::vector<rtc::scoped_refptr<webrtc::DataChannelInterface>> canalesDatos_;
    std::vector<CapaPublicada> capasPublicadas_;
    bool suscriptorPrimario_ = false, remotaPub_ = false, remotaSub_ = false;
    bool esperandoRespuesta_ = false, negociarDespues_ = false, publicado_ = false;
    std::vector<std::string> pendientesPub_, pendientesSub_;
    std::uint32_t idOferta_ = 0;
    std::map<std::string, std::string> midAPista_, sidPropio_;
    std::string sidVideo_, version_, token_;
    std::map<std::string, std::pair<int, int>> tamPublicado_;
    std::set<std::string> suscriptas_, publicadoresVistos_, pedidas_;
    int pingIntervalo_ = 5, pingTimeout_ = 15;
    int generacion_ = 0;
    Participante::Reloj::time_point ultimoPong_{};
    /// Cuándo llegó el último mensaje (lo escribe el hilo de la red).
    std::shared_ptr<std::atomic<Participante::Reloj::rep>> vivo_ = std::make_shared<std::atomic<Participante::Reloj::rep>>(0);
};

} // namespace

std::shared_ptr<Participante> crearLiveKit(Contexto& c, Asignado a, Grupo g, Fabrica& f) {
    return std::make_shared<ParticipanteLiveKit>(c, std::move(a), std::move(g), f);
}

} // namespace hinchada
