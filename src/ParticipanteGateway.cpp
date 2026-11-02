// ============================================================================
// src/ParticipanteGateway.cpp — un invitado del gateway de BroadcastAppliance
//
// Como la página del invitado (assets/web/guest/app.js) y el canal web /ws v1
// (docs/arquitectura/06-canal-web.md de broadcast-appliance), sin depender de su
// código:
//   1. POST /api/join {room?, pin} → {ok, token, room} (un token de un solo uso).
//   2. WebSocket a /ws; primer mensaje {"v":1,"type":"auth","token","room","name",
//      "info","contact"} → {"type":"auth","ok":true}; después «hello» {id, key}.
//   3. Con «publish» (o «admitted») arma la PeerConnection: micrófono Opus y la
//      cámara en DOS capas (§7, comun/capas.js): la misma pista en dos
//      transceptores, alta hasta 720p a 1,5 Mbps (sendrecv: recibe el retorno) y
//      baja 180p a 15 cps y 150 kbps. Oferta {"type":"offer","sdp","capas":{alta,
//      baja}}, respuesta «answer», candidatos {"type":"ice","candidate":{…}}.
//   4. Obedece {"type":"capas",alta,baja} (prende y pausa cada capa) y «request»:
//      calidad-360p/720p/max (el operador) y calidad-grilla-* (la sala), un tope
//      sobre la alta: vale el menor de los dos.
//   5. {"type":"ping"} cada 15 s; «media» con el estado de cámara y micrófono;
//      «bye» al salir. Si se corta, vuelve con resume/key.
//   6. Con --turn (udp|tcp|mezcla:PCT): como un invitado que viene por pinggy
//      (assets/web/comun/ice.js), pide GET /api/ice y entra SOLO por relay en el
//      TURN de la caja, por UDP o por TCP (en la mezcla, PCT % por TCP, repartidos
//      parejo por número de invitado). --turn-host cambia el host de esas URL.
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
        const bool conTurn = !c_.o.turn.empty();
        // El POST es bloqueante: en su propio hilo, no en el de señalización.
        std::thread([w, fab, base, pedido, tls, gen, conTurn] {
            std::string cuerpo, err;
            const bool ok = httpPedir("POST", base + "/api/join", pedido.dump(), tls, 10000, cuerpo, err);
            // Como ice.js: los servidores ICE se piden antes de armar la conexión.
            std::string ice, errIce;
            const bool okIce = !conTurn || httpPedir("GET", base + "/api/ice", "", tls, 10000, ice, errIce);
            fab->tarea([w, ok, cuerpo, err, gen, conTurn, okIce, ice, errIce] {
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
                if (conTurn) {
                    if (!okIce) return yo.caido("no pudo pedir /api/ice: " + errIce, false);
                    std::string e2;
                    if (!yo.leerIce(ice, e2)) return yo.caido(e2, true);
                }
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
    /// --turn: de la respuesta de /api/ice, las URL del transporte de este invitado (con
    /// --turn-host, otro host) y política relay. false con `error` si no hay ninguna.
    bool leerIce(const std::string& cuerpo, std::string& error) {
        ice_.clear();
        const json r = json::parse(cuerpo, nullptr, false);
        const std::string& modo = c_.o.turn;
        bool tcp = modo == "tcp";
        if (modo.rfind("mezcla:", 0) == 0) {
            // PCT % por TCP, repartidos parejo: el i-ésimo va por TCP si al sumarlo el
            // redondeo hacia abajo de i·PCT/100 cambia.
            const long pct = std::atol(modo.c_str() + 7);
            const long i = a_.indice;
            tcp = ((i + 1) * pct) / 100 > (i * pct) / 100;
        }
        transporte_ = tcp ? "tcp" : "udp";
        if (!r.is_object() || !r.contains("iceServers") || !r["iceServers"].is_array())
            return (error = "/api/ice no contestó un JSON con iceServers"), false;
        for (const json& s : r["iceServers"]) {
            webrtc::PeerConnectionInterface::IceServer is;
            is.username = s.value("username", "");
            is.password = s.value("credential", "");
            std::vector<std::string> urls;
            if (s.contains("urls") && s["urls"].is_array())
                for (const json& u : s["urls"]) urls.push_back(u.get<std::string>());
            else if (s.contains("urls") && s["urls"].is_string()) urls.push_back(s["urls"].get<std::string>());
            for (std::string u : urls) {
                const bool esTcp = u.find("transport=tcp") != std::string::npos || u.rfind("turns:", 0) == 0;
                if (esTcp != tcp || u.rfind("turn", 0) != 0) continue;
                if (!c_.o.turnHost.empty()) {
                    // turn[s]:HOST:PUERTO?…: se cambia HOST.
                    const std::size_t dos = u.find(':');
                    const std::size_t fin = u.find(':', dos + 1);
                    if (dos != std::string::npos && fin != std::string::npos)
                        u = u.substr(0, dos + 1) + c_.o.turnHost + u.substr(fin);
                }
                is.urls.push_back(u);
            }
            if (!is.urls.empty()) ice_.push_back(is);
        }
        if (ice_.empty())
            return (error = "/api/ice no da un TURN por " + transporte_ +
                            " (¿pinggy y «TURN por el túnel» prendidos? ¿«turnUdp» para UDP?): " + cuerpo.substr(0, 300)),
                   false;
        depurar("TURN por " + transporte_ + ": " + ice_.front().urls.front());
        return true;
    }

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
        } else if (t == "busy") {
            // La sala no le da lugar para su video (los lugares de vista previa del lobby
            // son pocos): queda en la sala sin medios hasta que haya.
            fallo("la sala no tiene lugar para su video ahora (busy): espera en el lobby");
        } else if (t == "lobby") {
            depurar("en el lobby, posición " + std::to_string(m.value("position", 0)));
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
            else if (que.rfind("calidad-", 0) == 0) calidadOperador_ = que.substr(8); // «max»: sin tope
            else return;
            ++dynacast_; // un pedido de calidad de la sala (como dynacast en LiveKit)
            aplicarCalidad();
        } else if (t == "capas") {
            // La sala dice qué capa prender (canal web §7).
            capas_.alta = m.value("alta", true);
            capas_.baja = m.value("baja", true);
            ++dynacast_;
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
        pc_ = crearPc(0, configuracionPc(ice_, !ice_.empty()), err);
        if (!pc_) return fallo(err);
        // La cámara en dos capas (canal web §7, comun/capas.js): la MISMA pista en dos
        // transceptores, una encoding cada uno. Alta hasta 720p a 1,5 Mbps (sendrecv: por
        // ahí baja el retorno) y baja a 180p, 15 cps, 150 kbps. Las dos prendidas al empezar.
        const Pistas p = crearPistas(pc_.get(), {{encoding(nivelAlta(), capas_.alta)}}, false,
                                     webrtc::RtpTransceiverDirection::kSendRecv);
        alta_ = p.video;
        // La baja a 15 cps con su propia fuente (ver otroVideo): con la misma pista,
        // libwebrtc le bajaría también la alta a 15.
        baja_ = alta_ ? otroVideo(pc_.get(), encoding(kBaja, capas_.baja), kBaja.fps) : nullptr;
        if (!p.audio) pc_->AddTransceiver(cricket::MEDIA_TYPE_AUDIO, recvonly());
        if (!alta_) pc_->AddTransceiver(cricket::MEDIA_TYPE_VIDEO, recvonly());
        std::weak_ptr<Participante> w = debil();
        const int gen = generacion_;
        ofertar(pc_.get(), [w, gen](std::string sdp, std::string err2) {
            if (auto s = w.lock())
                s->enHilo([sdp, err2, gen](Participante& q) {
                    auto& yo = static_cast<ParticipanteGateway&>(q);
                    if (yo.generacion_ != gen) return;
                    if (!err2.empty()) return yo.fallo(err2);
                    json oferta = {{"type", "offer"}, {"sdp", sdp}};
                    if (yo.alta_ && yo.baja_ && yo.alta_->mid() && yo.baja_->mid())
                        oferta["capas"] = {{"alta", *yo.alta_->mid()}, {"baja", *yo.baja_->mid()}};
                    yo.mandar(oferta);
                });
        });
    }

    static webrtc::RtpTransceiverInit recvonly() {
        webrtc::RtpTransceiverInit i;
        i.direction = webrtc::RtpTransceiverDirection::kRecvOnly;
        return i;
    }

    struct Capas {
        bool alta = true, baja = true;
    };
    static constexpr Nivel kAlta{720, 1500000, 0};
    static constexpr Nivel kBaja{180, 150000, 15};

    webrtc::RtpEncodingParameters encoding(const Nivel& n, bool activa) const {
        webrtc::RtpEncodingParameters e;
        e.active = activa;
        e.max_bitrate_bps = n.bps;
        e.scale_resolution_down_by = std::max(1.0, static_cast<double>(g_.alto) / n.alto);
        e.max_framerate = n.fps ? n.fps : g_.fps;
        return e;
    }

    /// El tope sobre la alta: el menor entre el del operador y el de la grilla (como la
    /// página); nunca la agranda.
    Nivel nivelAlta() const {
        const auto& n = niveles();
        const auto a = n.find(calidadOperador_), b = n.find(calidadGrilla_);
        const Nivel* tope = nullptr;
        if (a != n.end() && b != n.end()) tope = a->second.alto <= b->second.alto ? &a->second : &b->second;
        else if (a != n.end()) tope = &a->second;
        else if (b != n.end()) tope = &b->second;
        if (!tope || tope->alto >= kAlta.alto) return kAlta;
        return {tope->alto, std::min(tope->bps, kAlta.bps), tope->fps};
    }

    void poner(webrtc::RtpTransceiverInterface* t, const Nivel& n, bool activa) {
        if (!t) return;
        auto params = t->sender()->GetParameters();
        if (params.encodings.empty()) return;
        const auto q = encoding(n, activa);
        auto& e = params.encodings[0];
        e.active = q.active;
        e.max_bitrate_bps = q.max_bitrate_bps;
        e.scale_resolution_down_by = q.scale_resolution_down_by;
        e.max_framerate = q.max_framerate;
        t->sender()->SetParameters(params);
    }

    void aplicarCalidad() {
        poner(alta_.get(), nivelAlta(), capas_.alta);
        poner(baja_.get(), kBaja, capas_.baja);
        depurar(std::string("capas: alta ") + (capas_.alta ? "sí" : "no") + ", baja " + (capas_.baja ? "sí" : "no") +
                "; tope operador " + calidadOperador_ + ", grilla " + calidadGrilla_);
    }

    std::string ridDeMid(const std::string& mid) override {
        // Para contar las capas como las de simulcast: la alta como «f», la baja como «q».
        if (alta_ && alta_->mid() && *alta_->mid() == mid) return "f";
        if (baja_ && baja_->mid() && *baja_->mid() == mid) return "q";
        return {};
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
        alta_ = baja_ = nullptr;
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
    std::vector<webrtc::PeerConnectionInterface::IceServer> ice_; ///< --turn: el TURN de /api/ice
    std::string transporte_;                                       ///< --turn: «udp» o «tcp»
    rtc::scoped_refptr<webrtc::PeerConnectionInterface> pc_;
    rtc::scoped_refptr<webrtc::RtpTransceiverInterface> alta_, baja_;
    Capas capas_;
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
