// ============================================================================
// src/ParticipanteGateway.cpp — un invitado del gateway de BroadcastAppliance
//
// Como la página del invitado (assets/web/guest/app.js) y el canal web /ws v1
// (docs/arquitectura/06-canal-web.md de broadcast-appliance), sin depender de su
// código:
//   1. POST /api/join {room?, pin} → {ok, token, room} (un token de un solo uso).
//   2. WebSocket a /ws; primer mensaje {"v":1,"type":"auth","token","room","name",
//      "info","contact"} → {"type":"auth","ok":true}; después «hello» {id, key}.
//   3. Con «publish» (o «admitted») arma la PeerConnection: cámara (hasta 720p30,
//      UNA codificación, 1,5 Mbps) y micrófono Opus; recibe el retorno (audio y
//      video que manda la sala). Oferta {"type":"offer","sdp"}, respuesta
//      «answer», candidatos {"type":"ice","candidate":{…}}.
//   4. Obedece «request»: calidad-360p/720p (el operador) y calidad-grilla-*
//      (la sala), con la misma regla de la página: vale la menor de las dos.
//   5. {"type":"ping"} cada 15 s; «media» con el estado de cámara y micrófono;
//      «bye» al salir. Si se corta, vuelve con resume/key.
// El PIN es el secreto: variable de entorno (HINCHADA_PIN o --secreto-env) o el
// almacén cifrado; nunca en la línea de comandos.
// ============================================================================
#include "Participantes.hpp"

#include <nlohmann/json.hpp>

#include <map>
#include <thread>

namespace hinchada {
namespace {

using json = nlohmann::json;

struct Nivel {
    int alto, bps, fps;
};
// Los de la página del invitado (NIVELES en app.js).
const std::map<std::string, Nivel>& niveles() {
    static const std::map<std::string, Nivel> n = {
        {"180p", {180, 250000, 15}}, {"360p", {360, 500000, 0}}, {"720p", {720, 1500000, 0}}};
    return n;
}

class ParticipanteGateway : public Participante {
   public:
    using Participante::Participante;

   protected:
    void conectar() override {
        ++generacion_;
        if (!clave_.empty()) return abrirCanal(); // vuelve con resume/key
        std::string base = c_.o.url;
        while (!base.empty() && base.back() == '/') base.pop_back();
        json pedido = {{"pin", a_.token}};
        if (!c_.o.sala.empty() && c_.o.sala != "carga") pedido["room"] = c_.o.sala;
        const OpcionesTls tls = c_.o.tls;
        std::weak_ptr<Participante> w = debil();
        Fabrica* fab = &fab_;
        const int gen = generacion_;
        // El POST es bloqueante: en su propio hilo, no en el de señalización.
        std::thread([w, fab, base, pedido, tls, gen] {
            std::string cuerpo, err;
            const bool ok = httpPedir("POST", base + "/api/join", pedido.dump(), tls, 10000, cuerpo, err);
            fab->tarea([w, ok, cuerpo, err, gen] {
                auto s = w.lock();
                if (!s) return;
                auto& yo = static_cast<ParticipanteGateway&>(*s);
                if (yo.generacion_ != gen || yo.saliendo_) return;
                const json r = json::parse(cuerpo, nullptr, false);
                if (!ok || !r.is_object() || !r.value("ok", false)) {
                    const std::string motivo = r.is_object() ? r.value("error", err) : err;
                    return yo.caido("no pudo entrar (/api/join): " + (motivo.empty() ? err : motivo), motivo == "pin");
                }
                yo.token_ = r.value("token", "");
                yo.sala_ = r.value("room", "");
                yo.abrirCanal();
            });
        }).detach();
    }

    void cerrarTodo() override {
        if (ws_) c_.red->enviar(ws_, json{{"type", "bye"}}.dump(), false);
        cerrarConexiones();
    }

    std::vector<webrtc::PeerConnectionInterface*> conexiones() override {
        if (pc_) return {pc_.get()};
        return {};
    }
    std::string pistaRecibida(const std::string&, const std::string& t) override { return "retorno-" + t.substr(0, 8); }
    std::string pistaPropia(const std::string& t) override { return t; }

    void alCandidato(int, const webrtc::IceCandidateInterface* c) override {
        if (!ws_) return;
        std::string s;
        c->ToString(&s);
        mandar({{"type", "ice"}, {"candidate", {{"candidate", s}, {"sdpMid", c->sdp_mid()}, {"sdpMLineIndex", c->sdp_mline_index()}}}});
    }
    void alPista(int, rtc::scoped_refptr<webrtc::RtpTransceiverInterface> t) override { engancharVideo(t); }
    void alEstado(int, webrtc::PeerConnectionInterface::PeerConnectionState e) override {
        using S = webrtc::PeerConnectionInterface::PeerConnectionState;
        if (saliendo_) return;
        if (e == S::kConnected) {
            etapa("conectado");
            aplicarCalidad(); // conexión nueva: el codificador arranca de fábrica
        } else if (e == S::kFailed) {
            // Como la página: una conexión nueva con el mismo canal.
            fallo("la conexión WebRTC falló: se arma otra");
            ++reconexiones_;
            armarPc();
        }
    }

   private:
    void mandar(const json& j) {
        if (ws_) c_.red->enviar(ws_, j.dump(), false); // el canal v1 es todo texto
    }

    void abrirCanal() {
        std::string base = c_.o.url;
        while (!base.empty() && base.back() == '/') base.pop_back();
        if (base.rfind("https://", 0) == 0) base = "wss://" + base.substr(8);
        else if (base.rfind("http://", 0) == 0) base = "ws://" + base.substr(7);
        std::weak_ptr<Participante> w = debil();
        Fabrica* fab = &fab_;
        const int gen = generacion_;
        ws_ = c_.red->abrir(
            base + "/ws",
            [] {},
            [w, fab, gen](std::string datos, bool) {
                fab->tarea([w, d = std::move(datos), gen] {
                    if (auto s = w.lock()) {
                        auto& yo = static_cast<ParticipanteGateway&>(*s);
                        if (yo.generacion_ == gen) yo.manejar(d);
                    }
                });
            },
            [w, fab, gen](int codigo, const std::string& motivo) {
                fab->tarea([w, codigo, motivo, gen] {
                    if (auto s = w.lock()) {
                        auto& yo = static_cast<ParticipanteGateway&>(*s);
                        if (yo.generacion_ != gen) return;
                        yo.ws_ = 0;
                        yo.caido(codigo > 0 ? "HTTP " + std::to_string(codigo) + ": " + motivo : motivo, false);
                    }
                });
            });
        json auth = {{"v", 1}, {"type", "auth"}};
        if (!clave_.empty()) {
            auth["resume"] = id_;
            auth["key"] = clave_;
        } else {
            auth["token"] = token_;
            auth["room"] = sala_;
            auth["name"] = a_.identidad;
            auth["info"] = "hinchada";
            auth["contact"] = "";
        }
        mandar(auth);
        programarPing(gen);
    }

    void manejar(const std::string& texto) {
        if (saliendo_) return;
        const json m = json::parse(texto, nullptr, false);
        if (!m.is_object()) return;
        const std::string t = m.value("type", "");
        if (t == "auth") {
            if (!m.value("ok", false)) {
                const std::string cod = m.value("error_codigo", "");
                if (cod == "sesion") {
                    clave_.clear(); // su lugar venció: se entra de nuevo con PIN
                    id_.clear();
                }
                return caido("la sala no lo dejó entrar: " + m.value("error", cod), cod == "token" || cod == "intentos");
            }
            depurar("canal abierto");
        } else if (t == "hello") {
            id_ = m.value("id", id_);
            clave_ = m.value("key", clave_);
            mandar({{"type", "media"}, {"mic", g_.audio}, {"cam", g_.video}, {"screen", false}, {"hand", false}});
        } else if (t == "publish" || t == "admitted") {
            if (!pc_) armarPc();
        } else if (t == "answer") {
            if (!pc_) return;
            std::weak_ptr<Participante> w = debil();
            const int gen = generacion_;
            remota(pc_.get(), webrtc::SdpType::kAnswer, m.value("sdp", ""), [w, gen](std::string err) {
                if (auto s = w.lock())
                    s->enHilo([err, gen](Participante& p) {
                        auto& yo = static_cast<ParticipanteGateway&>(p);
                        if (yo.generacion_ != gen) return;
                        if (!err.empty()) return yo.fallo(err);
                        yo.remota_ = true;
                        for (const auto& c : yo.pendientes_) yo.agregarCandidato(yo.pc_.get(), c);
                        yo.pendientes_.clear();
                    });
            });
        } else if (t == "ice") {
            if (!m.contains("candidate")) return;
            json c = m["candidate"];
            if (c.is_string()) c = json{{"candidate", c.get<std::string>()}, {"sdpMLineIndex", 0}};
            if (remota_) agregarCandidato(pc_.get(), c.dump());
            else pendientes_.push_back(c.dump());
        } else if (t == "request") {
            const std::string que = m.value("what", "");
            if (que.rfind("calidad-grilla-", 0) == 0) calidadGrilla_ = que.substr(15);
            else if (que.rfind("calidad-", 0) == 0) calidadOperador_ = que.substr(8);
            else return;
            ++dynacast_; // un pedido de calidad de la sala (como dynacast en LiveKit)
            aplicarCalidad();
        } else if (t == "rejected" || t == "kicked" || t == "cortado") {
            etapa("caido");
            fallo("la sala lo sacó: " + t + (m.contains("reason") ? " (" + m.value("reason", "") + ")" : ""));
            clave_.clear();
            cerrarConexiones();
        } else if (t == "pong") {
            if (pingEnviado_ != Participante::Reloj::time_point{})
                senalRttMs_ = std::chrono::duration<double, std::milli>(Participante::Reloj::now() - pingEnviado_).count();
        } else if (t == "recargar") {
            caido("la sala pidió recargar", false);
        }
    }

    void armarPc() {
        if (pc_) {
            pc_->Close();
            pc_ = nullptr;
            soltarPistas();
            soltarSumideros();
        }
        remota_ = false;
        pendientes_.clear();
        std::string err;
        pc_ = crearPc(0, configuracionPc({}, false), err);
        if (!pc_) return fallo(err);
        // Una sola codificación (sin simulcast), hasta 1,5 Mbps (la página no le pone tope:
        // el 720p del operador es 1,5 Mbps).
        webrtc::RtpEncodingParameters e;
        e.max_bitrate_bps = 1500000;
        e.max_framerate = g_.fps;
        const Pistas p = crearPistas(pc_.get(), {e}, false);
        video_ = p.video;
        if (!p.video && !p.audio) {
            pc_->AddTransceiver(cricket::MEDIA_TYPE_AUDIO, recvonly());
            pc_->AddTransceiver(cricket::MEDIA_TYPE_VIDEO, recvonly());
        } else {
            // addTrack de la página: transceptores sendrecv (recibe el retorno por ahí).
            for (const auto& t : pc_->GetTransceivers()) t->SetDirectionWithError(webrtc::RtpTransceiverDirection::kSendRecv);
            if (!p.audio) pc_->AddTransceiver(cricket::MEDIA_TYPE_AUDIO, recvonly());
            if (!p.video) pc_->AddTransceiver(cricket::MEDIA_TYPE_VIDEO, recvonly());
        }
        std::weak_ptr<Participante> w = debil();
        const int gen = generacion_;
        ofertar(pc_.get(), [w, gen](std::string sdp, std::string err2) {
            if (auto s = w.lock())
                s->enHilo([sdp, err2, gen](Participante& q) {
                    auto& yo = static_cast<ParticipanteGateway&>(q);
                    if (yo.generacion_ != gen) return;
                    if (!err2.empty()) return yo.fallo(err2);
                    yo.mandar({{"type", "offer"}, {"sdp", sdp}});
                });
        });
    }

    static webrtc::RtpTransceiverInit recvonly() {
        webrtc::RtpTransceiverInit i;
        i.direction = webrtc::RtpTransceiverDirection::kRecvOnly;
        return i;
    }

    /// La menor entre la del operador y la de la grilla (como la página).
    void aplicarCalidad() {
        if (!video_) return;
        const auto& n = niveles();
        const auto a = n.find(calidadOperador_), b = n.find(calidadGrilla_);
        const Nivel* nivel = nullptr;
        if (a != n.end() && b != n.end()) nivel = a->second.alto <= b->second.alto ? &a->second : &b->second;
        else if (a != n.end()) nivel = &a->second;
        else if (b != n.end()) nivel = &b->second;
        auto params = video_->sender()->GetParameters();
        if (params.encodings.empty()) return;
        auto& e = params.encodings[0];
        if (nivel) {
            e.scale_resolution_down_by = std::max(1.0, static_cast<double>(g_.alto) / nivel->alto);
            e.max_bitrate_bps = nivel->bps;
            if (nivel->fps) e.max_framerate = nivel->fps;
            else e.max_framerate = g_.fps;
        } else {
            e.scale_resolution_down_by = 1;
            e.max_bitrate_bps = 1500000;
            e.max_framerate = g_.fps;
        }
        video_->sender()->SetParameters(params);
        depurar("calidad: operador " + calidadOperador_ + ", grilla " + calidadGrilla_);
    }

    void programarPing(int gen) {
        enHiloEn(15000, [gen](Participante& p) {
            auto& yo = static_cast<ParticipanteGateway&>(p);
            if (yo.generacion_ != gen || yo.saliendo_ || !yo.ws_) return;
            yo.pingEnviado_ = Participante::Reloj::now();
            yo.mandar({{"type", "ping"}});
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
        video_ = nullptr;
        if (pc_) pc_->Close();
        pc_ = nullptr;
    }

    void caido(const std::string& motivo, bool definitivo) {
        if (saliendo_) return;
        fallo(motivo);
        cerrarConexiones();
        if (definitivo) {
            etapa("fallido");
            return;
        }
        etapa("caido");
        // Como BAWs: vuelve solo con espera creciente (1 s → 30 s).
        espera_ = std::min(30000, std::max(1000, espera_ * 2));
        enHiloEn(espera_, [](Participante& p) {
            auto& yo = static_cast<ParticipanteGateway&>(p);
            if (yo.saliendo_ || yo.etapa_ != "caido") return;
            ++yo.reconexiones_;
            yo.etapa("reconectando");
            yo.conectar();
        });
    }

    std::uint64_t ws_ = 0;
    rtc::scoped_refptr<webrtc::PeerConnectionInterface> pc_;
    rtc::scoped_refptr<webrtc::RtpTransceiverInterface> video_;
    std::string token_, sala_, id_, clave_;
    std::string calidadOperador_, calidadGrilla_;
    bool remota_ = false;
    std::vector<std::string> pendientes_;
    int generacion_ = 0;
    int espera_ = 500;
    Participante::Reloj::time_point pingEnviado_{};
};

} // namespace

std::shared_ptr<Participante> crearGateway(Contexto& c, Asignado a, Grupo g, Fabrica& f) {
    return std::make_shared<ParticipanteGateway>(c, std::move(a), std::move(g), f);
}

} // namespace hinchada
