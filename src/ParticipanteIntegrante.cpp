// ============================================================================
// src/ParticipanteIntegrante.cpp — un integrante de la asamblea por la sesión remota
//
// Lo que hace la página del integrante (assets/web/sesion/app.js de broadcast-appliance,
// con el canal web comun/canal.js; el borde es src/gateway/Sesion.hpp), sin depender de
// su código:
//   1. WebSocket a /ws?sesion; primer mensaje {"v":1,"type":"auth","i","t","pin",
//      "registrar":true,"nombre"} (o {"u","clave",…} con usuario y contraseña) → {"type":
//      "auth","ok":true,"nombre","banca","lugar","aparato"}. El token de aparato que da la
//      sala queda acá y las veces siguientes entra con él ({"aparato"} en vez del PIN),
//      como el celular que ya registró el PIN. «esperar»: la sala todavía no tiene las
//      credenciales (se reintenta); «aparato»: se olvida y vuelve el PIN.
//   2. {"type":"hola"}; ping cada 15 s; la foto de su cámara ({"type":"foto","jpeg"}) una
//      por segundo mientras espera y cada 3 s habilitado (con su número: la ve el operador
//      en el Recinto para habilitarlo).
//   3. {"type":"estado","estado":"habilitado"}: lo habilitaron. Abre la «vista» (un WebRTC
//      que solo recibe: el programa, {"type":"vista-oferta","sdp","vista"} / vista-respuesta /
//      vista-ice) y, si le toca, pide la palabra ({"type":"palabra","accion":"pedir"}).
//   4. {"type":"medios","activo":true}: le dieron la palabra (o es el siguiente, «previo»):
//      abre el WebRTC hacia la sala con el micrófono y la cámara en dos capas (alta 720p,
//      baja 180p a 15 cps, como comun/capas.js): {"type":"medios-oferta","sdp","capas"},
//      medios-respuesta, medios-ice; obedece {"type":"capas"}. activo:false lo cierra.
//   5. {"type":"votacion","estado":"abierta",…}: si le toca, vota a los pocos segundos
//      ({"type":"voto","votacion","opcion"}) y espera la confirmación {"type":"voto","ok"}.
//   6. {"type":"cortado"}: la sala lo sacó (expulsado, revocado, entró desde otro lado): no
//      vuelve (la página tampoco). Si se cae el WebSocket, vuelve solo con espera creciente.
//
// El guion (Opciones::Guion) decide qué hace cada uno: si dice estar afuera (solo con
// credenciales de prueba: «lugar_prueba»), si pide la palabra, si vota y qué, si se le corta
// la red una vez (y vuelve con su aparato: ¿la sala lo devuelve habilitado?), si entra
// primero con el PIN errado (con 5, el gateway lo bloquea), si entra con usuario.
// Lo que le pasa queda en su ficha (ficha()), que va en cada muestra y en el informe.
// ============================================================================
#include "Integrantes.hpp"
#include "Participantes.hpp"
#include "Token.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <random>

namespace hinchada {
namespace {

using json = nlohmann::json;

constexpr int kMedios = 1; ///< el WebRTC hacia la sala (con la palabra)
constexpr int kVista = 2;  ///< el que recibe el programa

struct Nivel {
    int alto, bps, fps;
};
constexpr Nivel kAlta{720, 1500000, 0};
constexpr Nivel kBaja{180, 150000, 15};

double msDesde(Participante::Reloj::time_point t) {
    if (t == Participante::Reloj::time_point{}) return -1;
    return std::chrono::duration<double, std::milli>(Participante::Reloj::now() - t).count();
}

class ParticipanteIntegrante : public Participante {
   public:
    ParticipanteIntegrante(Contexto& c, Asignado a, Grupo g, Fabrica& f) : Participante(c, std::move(a), std::move(g), f) {
        credencialDeJson(json::parse(a_.token, nullptr, false), cred_);
        const int total = std::max(1, totalParticipantes(c_.o));
        const Guion& gu = c_.o.guion;
        const int i = a_.indice;
        rol_.afuera = toca(i, total, gu.afueraPct, 0);
        rol_.pidePalabra = toca(i, total, gu.pidenPalabraPct, 1);
        rol_.vota = toca(i, total, gu.votanPct, 2);
        rol_.reconecta = toca(i, total, gu.reconectanPct, 3);
        rol_.pinErrado = toca(i, total, gu.pinErradoPct, 4);
        rol_.conUsuario = cred_.conUsuario() && (!cred_.conLink() || toca(i, total, gu.conUsuarioPct, 5));
        azar_.seed(static_cast<std::uint32_t>(i) * 7919u + 17u);
        if (gu.fotos) foto_ = base64(fotoIntegrante(i + 1, cred_.banca), false, true);
    }

   protected:
    void conectar() override {
        ++gen_;
        abrirCanal();
    }

    void cerrarTodo() override {
        // La página no avisa que se va: se cierra la pestaña.
        cerrarConexiones();
    }

    std::vector<webrtc::PeerConnectionInterface*> conexiones() override {
        std::vector<webrtc::PeerConnectionInterface*> v;
        if (medios_) v.push_back(medios_.get());
        if (vista_) v.push_back(vista_.get());
        return v;
    }
    std::string pistaRecibida(const std::string&, const std::string& t) override { return "programa-" + t.substr(0, 8); }
    std::string pistaPropia(const std::string& t) override { return t; }
    std::string ridDeMid(const std::string& mid) override {
        if (alta_ && alta_->mid() && *alta_->mid() == mid) return "f";
        if (baja_ && baja_->mid() && *baja_->mid() == mid) return "q";
        return {};
    }

    void alCandidato(int cual, const webrtc::IceCandidateInterface* c) override {
        std::string s;
        c->ToString(&s);
        mandar({{"type", cual == kMedios ? "medios-ice" : "vista-ice"},
                {"candidate", {{"candidate", s}, {"sdpMid", c->sdp_mid()}, {"sdpMLineIndex", c->sdp_mline_index()}}}});
    }
    void alPista(int cual, rtc::scoped_refptr<webrtc::RtpTransceiverInterface> t) override {
        if (cual == kVista) engancharVideo(t);
    }
    void alEstado(int cual, webrtc::PeerConnectionInterface::PeerConnectionState e) override {
        using S = webrtc::PeerConnectionInterface::PeerConnectionState;
        if (saliendo_) return;
        if (cual == kMedios) {
            if (e == S::kConnected && mediosMs_ < 0 && mediosPedido_ != Reloj::time_point{}) mediosMs_ = msDesde(mediosPedido_);
            if (e == S::kConnected) aplicarCapas();
            if (e == S::kFailed) {
                // Como la página: a los 2 s, otra.
                fallo("el WebRTC hacia la sala falló: se arma otro");
                const int g = gen_;
                enHiloEn(2000, [g](Participante& p) {
                    auto& yo = static_cast<ParticipanteIntegrante&>(p);
                    if (yo.gen_ == g && yo.medios_ && !yo.saliendo_) yo.iniciarMedios();
                });
            }
        } else if (cual == kVista) {
            if (e == S::kConnected && programaMs_ < 0 && habilitadoEn_ != Reloj::time_point{}) programaMs_ = msDesde(habilitadoEn_);
            if (e == S::kFailed || e == S::kClosed) {
                const int g = gen_;
                enHiloEn(3000, [g](Participante& p) {
                    auto& yo = static_cast<ParticipanteIntegrante&>(p);
                    if (yo.gen_ == g && yo.habilitado_ && !yo.saliendo_) yo.iniciarVista();
                });
            }
        }
    }

    json ficha() const override {
        json votos = json::array();
        for (const Voto& v : votos_) {
            json x{{"numero", v.numero}, {"opcion", v.opcion}, {"trasAperturaMs", std::round(v.trasAperturaMs)}};
            if (v.respondido) {
                x["ok"] = v.ok;
                x["ackMs"] = std::round(v.ackMs);
                if (!v.error.empty()) x["error"] = v.error;
            }
            votos.push_back(x);
        }
        json f{{"id", cred_.id},
               {"nombre", nombre_.empty() ? cred_.nombre : nombre_},
               {"banca", banca_.empty() ? cred_.banca : banca_},
               {"numero", a_.indice + 1},
               {"rol",
                {{"afuera", rol_.afuera},
                 {"pidePalabra", rol_.pidePalabra},
                 {"vota", rol_.vota},
                 {"reconecta", rol_.reconecta},
                 {"pinErrado", rol_.pinErrado},
                 {"conUsuario", rol_.conUsuario}}},
               {"estado", estadoFicha()},
               {"entroMs", std::round(entroMs_)},
               {"authMs", std::round(authMs_)},
               {"lugar", lugar_},
               {"conAparato", !aparato_.empty()},
               {"intentosErrados", errados_},
               {"bloqueado", bloqueado_},
               {"habilitado", habilitado_},
               {"esperaHabilitacionMs", std::round(esperaMs_)},
               {"programaMs", std::round(programaMs_)},
               {"pidioPalabra", pidio_},
               {"turno", turno_},
               {"palabraTrasMs", std::round(palabraTrasMs_)},
               {"palabras", palabras_},
               {"previo", previo_},
               {"mediosMs", std::round(mediosMs_)},
               {"votos", votos},
               {"resultados", resultados_},
               {"cortes", cortes_},
               {"fotos", fotos_},
               {"cortado", cortado_},
               {"error", error_}};
        if (cortes_ > 0 && volvio_ >= 0) f["volvioHabilitado"] = volvio_ == 1;
        if (!rechazos_.empty()) f["rechazos"] = rechazos_;
        return f;
    }

   private:
    struct Rol {
        bool afuera = false, pidePalabra = false, vota = false, reconecta = false, pinErrado = false, conUsuario = false;
    };
    struct Voto {
        int numero = 0;
        std::string opcion, error;
        double trasAperturaMs = -1, ackMs = -1;
        bool respondido = false, ok = false;
        Reloj::time_point enviado{};
    };

    std::string estadoFicha() const {
        if (bloqueado_) return "bloqueado";
        if (!cortado_.empty()) return "cortado";
        if (etapa_ == "fallido") return "fuera";
        if (entroMs_ < 0) return "entrando";
        if (!ws_ || !dentro_) return "desconectado";
        if (palabra_) return "con_palabra";
        return habilitado_ ? "habilitado" : "esperando";
    }

    void mandar(const json& j) {
        if (ws_) c_.red->enviar(ws_, j.dump(), false);
    }

    double uniforme(double a, double b) { return std::uniform_real_distribution<double>(a, std::max(a, b))(azar_); }

    // --- El canal -------------------------------------------------------------------------

    void abrirCanal() {
        std::string base = c_.o.url;
        while (!base.empty() && base.back() == '/') base.pop_back();
        if (base.rfind("https://", 0) == 0) base = "wss://" + base.substr(8);
        else if (base.rfind("http://", 0) == 0) base = "ws://" + base.substr(7);
        std::weak_ptr<Participante> w = debil();
        Fabrica* fab = &fab_;
        const int gen = gen_;
        dentro_ = false;
        ws_ = c_.red->abrir(
            base + "/ws?sesion",
            [] {},
            [w, fab, gen](std::string datos, bool) {
                fab->tarea([w, d = std::move(datos), gen] {
                    if (auto s = w.lock()) {
                        auto& yo = static_cast<ParticipanteIntegrante&>(*s);
                        if (yo.gen_ == gen) yo.manejar(d);
                    }
                });
            },
            [w, fab, gen](int codigo, const std::string& motivo) {
                fab->tarea([w, codigo, motivo, gen] {
                    if (auto s = w.lock()) {
                        auto& yo = static_cast<ParticipanteIntegrante&>(*s);
                        if (yo.gen_ != gen) return;
                        yo.ws_ = 0;
                        yo.caido(codigo > 0 ? "HTTP " + std::to_string(codigo) + ": " + motivo : motivo);
                    }
                });
            });
        json auth{{"v", 1}, {"type", "auth"}};
        if (rol_.conUsuario) auth["u"] = cred_.usuario;
        else {
            auth["i"] = cred_.i;
            auth["t"] = cred_.t;
        }
        mandoErrado_ = false;
        if (!aparato_.empty()) {
            auth["aparato"] = aparato_;
        } else {
            std::string secreto = rol_.conUsuario ? cred_.clave : cred_.pin;
            if (rol_.pinErrado && errados_ < c_.o.guion.pinErradoIntentos) {
                // Un dígito (o letra) cambiado: el PIN de otro, como quien se equivoca al tipear.
                secreto.back() = secreto.back() == '9' ? '0' : static_cast<char>(secreto.back() + 1);
                mandoErrado_ = true;
            }
            auth[rol_.conUsuario ? "clave" : "pin"] = secreto;
            auth["registrar"] = true;
            auth["nombre"] = "hinchada " + a_.identidad;
        }
        // Solo vale con una credencial de prueba (el gateway lo ignora en las reales).
        if (rol_.afuera) auth["lugar_prueba"] = "afuera";
        authEnviado_ = Reloj::now();
        mandar(auth);
        programarPing(gen_);
    }

    void manejar(const std::string& texto) {
        if (saliendo_) return;
        const json m = json::parse(texto, nullptr, false);
        if (!m.is_object()) return;
        const std::string t = m.value("type", "");
        if (t == "auth") return alAuth(m);
        if (!dentro_) return;
        if (t == "estado") {
            const bool hab = m.value("estado", "") == "habilitado";
            if (volvio_ == -2) volvio_ = hab ? 1 : 0; // lo primero que dice la sala al volver
            if (hab && !habilitado_) {
                habilitado_ = true;
                habilitadoEn_ = Reloj::now();
                if (esperaMs_ < 0) esperaMs_ = msDesde(authOk_);
                iniciarVista();
                programarPalabra();
            } else if (!hab && habilitado_) {
                habilitado_ = false;
                cerrarVista();
            }
            programarFotos();
        } else if (t == "fila") {
            turno_ = m.value("turno", 0);
        } else if (t == "palabra") {
            const bool activa = m.value("activa", false);
            if (activa && !palabra_) {
                ++palabras_;
                if (pidio_ && palabraTrasMs_ < 0) palabraTrasMs_ = msDesde(pidioEn_);
            }
            palabra_ = activa;
        } else if (t == "medios") {
            if (m.value("activo", false)) {
                previo_ = previo_ || m.value("previo", false);
                if (!medios_) {
                    mediosPedido_ = Reloj::now();
                    iniciarMedios();
                }
            } else {
                cerrarMedios();
            }
        } else if (t == "medios-respuesta") {
            if (!medios_) return;
            respuesta(kMedios, m.value("sdp", ""));
        } else if (t == "medios-ice") {
            candidato(kMedios, m);
        } else if (t == "capas") {
            capaAlta_ = m.value("alta", true);
            capaBaja_ = m.value("baja", true);
            ++dynacast_;
            aplicarCapas();
        } else if (t == "vistas") {
            vistaElegida_.clear();
            for (const json& v : m.value("lista", json::array()))
                if (v.is_object() && vistaElegida_.empty()) vistaElegida_ = v.value("id", "");
        } else if (t == "vista-respuesta") {
            if (vista_) respuesta(kVista, m.value("sdp", ""));
        } else if (t == "vista-ice") {
            candidato(kVista, m);
        } else if (t == "vista-error") {
            fallo("la sala no le da el programa: " + m.value("error", ""));
        } else if (t == "votacion") {
            alVotacion(m);
        } else if (t == "voto") {
            for (auto it = votos_.rbegin(); it != votos_.rend(); ++it)
                if (!it->respondido) {
                    it->respondido = true;
                    it->ok = m.value("ok", false);
                    it->ackMs = msDesde(it->enviado);
                    if (!it->ok) it->error = m.value("error", "");
                    break;
                }
        } else if (t == "resultado") {
            ++resultados_;
        } else if (t == "cortado") {
            cortado_ = m.value("motivo", "la sala cortó la sesión");
            fallo("la sala lo sacó: " + cortado_);
            etapa("caido");
            cerrarConexiones();
        } else if (t == "pong") {
            if (pingEnviado_ != Reloj::time_point{}) senalRttMs_ = msDesde(pingEnviado_);
        }
    }

    void alAuth(const json& m) {
        if (!m.value("ok", false)) {
            const std::string cod = m.value("error_codigo", "");
            const std::string err = m.value("error", cod);
            if (rechazos_.size() < 8) rechazos_.push_back(err);
            cerrarCanal();
            ++gen_; // el aviso de cierre de este canal (si ya venía en camino) no cuenta
            if (cod == "esperar") return reintentar(2000); // la sala recién arranca
            if (cod == "aparato") {
                aparato_.clear(); // lo revocaron: vuelve el PIN
                return reintentar(1000);
            }
            if (err.find("bloquead") != std::string::npos) {
                bloqueado_ = true;
                fallo("bloqueado por la sala: " + err);
                etapa("fallido");
                return;
            }
            if (mandoErrado_) {
                ++errados_;
                return reintentar(1500); // el siguiente intento (errado o, al final, el bueno)
            }
            if (err.find("Demasiados intentos") != std::string::npos) {
                fallo(err);
                return reintentar(30000);
            }
            fallo("la sala no lo dejó entrar: " + err);
            etapa("fallido");
            return;
        }
        dentro_ = true;
        authOk_ = Reloj::now();
        authMs_ = msDesde(authEnviado_);
        if (entroMs_ < 0) entroMs_ = std::chrono::duration<double, std::milli>(authOk_ - inicio_).count();
        if (m.contains("aparato") && m["aparato"].is_string()) aparato_ = m["aparato"].get<std::string>();
        nombre_ = m.value("nombre", nombre_);
        banca_ = m.value("banca", banca_);
        lugar_ = m.value("lugar", lugar_);
        espera_ = 500;
        error_.clear();
        etapa("conectado");
        mandar({{"type", "hola"}});
        programarFotos();
        // Una vez en la prueba, a los que les toca se les corta la red y vuelven.
        if (rol_.reconecta && cortes_ == 0 && !corteProgramado_) {
            corteProgramado_ = true;
            const double dur = std::max(20.0, c_.o.duracionS);
            const int ms = static_cast<int>(uniforme(0.25, 0.6) * dur * 1000);
            const int g = gen_;
            enHiloEn(ms, [g](Participante& p) {
                auto& yo = static_cast<ParticipanteIntegrante&>(p);
                if (yo.saliendo_ || !yo.cortado_.empty() || yo.bloqueado_) return;
                (void)g;
                yo.simularCorte();
            });
        }
    }

    void reintentar(int ms) {
        etapa("conectando");
        const int g = gen_;
        enHiloEn(ms, [g](Participante& p) {
            auto& yo = static_cast<ParticipanteIntegrante&>(p);
            if (yo.gen_ == g && !yo.saliendo_ && yo.cortado_.empty()) yo.conectar();
        });
    }

    /// Se cayó el WebSocket (no lo cerró la sala con «cortado»): vuelve como BAWs.
    void caido(const std::string& motivo) {
        if (saliendo_ || !cortado_.empty() || bloqueado_ || etapa_ == "fallido") return;
        fallo(motivo);
        const bool estaba = dentro_;
        cerrarConexiones();
        if (estaba) ++reconexiones_;
        etapa("reconectando");
        espera_ = std::min(30000, std::max(1000, espera_ * 2));
        reintentar(espera_);
    }

    /// La red se corta (como un celular que pierde el wifi): todo se cae y a los pocos
    /// segundos vuelve con su aparato. Lo primero que dice la sala al volver es si sigue
    /// habilitado (la gracia de la app) o no.
    void simularCorte() {
        ++cortes_;
        ++reconexiones_;
        volvio_ = habilitado_ ? -2 : -1; // -2: hay que ver qué dice la sala al volver
        cerrarConexiones();
        etapa("reconectando");
        const int ms = static_cast<int>(uniforme(3000, 8000));
        reintentar(ms);
    }

    void cerrarCanal() {
        if (ws_) {
            c_.red->cerrar(ws_);
            ws_ = 0;
        }
        dentro_ = false;
    }

    void cerrarConexiones() {
        ++gen_;
        cerrarMedios();
        cerrarVista();
        cerrarCanal();
        habilitado_ = false;
        palabra_ = false;
    }

    void programarPing(int gen) {
        enHiloEn(15000, [gen](Participante& p) {
            auto& yo = static_cast<ParticipanteIntegrante&>(p);
            if (yo.gen_ != gen || yo.saliendo_ || !yo.ws_) return;
            yo.pingEnviado_ = Reloj::now();
            yo.mandar({{"type", "ping"}});
            yo.programarPing(gen);
        });
    }

    void programarFotos() {
        if (foto_.empty()) return;
        ++genFotos_;
        const int gf = genFotos_, g = gen_;
        enHiloEn(habilitado_ ? 3000 : 1000, [gf, g](Participante& p) {
            auto& yo = static_cast<ParticipanteIntegrante&>(p);
            if (yo.genFotos_ != gf || yo.gen_ != g || yo.saliendo_ || !yo.dentro_) return;
            yo.mandar({{"type", "foto"}, {"jpeg", yo.foto_}});
            ++yo.fotos_;
            yo.programarFotos();
        });
    }

    void programarPalabra() {
        if (!rol_.pidePalabra || pidio_ || palabraProgramada_) return;
        palabraProgramada_ = true;
        const double dur = std::max(20.0, c_.o.duracionS);
        const int ms = static_cast<int>(uniforme(3000, std::max(6000.0, dur * 1000 * 0.4)));
        enHiloEn(ms, [](Participante& p) {
            auto& yo = static_cast<ParticipanteIntegrante&>(p);
            yo.palabraProgramada_ = false;
            if (yo.saliendo_ || yo.pidio_) return;
            if (!yo.habilitado_ || !yo.dentro_) return; // se pide cuando lo vuelvan a habilitar
            yo.mandar({{"type", "palabra"}, {"accion", "pedir"}});
            yo.pidio_ = true;
            yo.pidioEn_ = Reloj::now();
        });
    }

    void alVotacion(const json& m) {
        const std::string estado = m.value("estado", "");
        const int numero = m.value("numero", 0);
        if (estado != "abierta" || !rol_.vota || numero == 0) return;
        if (!m.value("mi_voto", std::string()).empty()) return; // ya votó en esta (volvió y se la reenviaron)
        for (const Voto& v : votos_)
            if (v.numero == numero) return;
        std::vector<std::string> ofrecidas;
        for (const json& o : m.value("opciones", json::array()))
            if (o.is_object() && !o.value("id", "").empty()) ofrecidas.push_back(o.value("id", ""));
        const std::string opcion = elegirVoto(c_.o.guion.voto, ofrecidas, uniforme(0, 1));
        if (opcion.empty()) return;
        // Cuánto le queda (en el reloj de la sala: los dos vienen en el mensaje).
        const std::int64_t hasta = m.value("hasta_ms", std::int64_t(0)), ahora = m.value("ahora_ms", std::int64_t(0));
        double tope = 8000;
        if (hasta > 0 && ahora > 0) tope = std::min(tope, std::max(500.0, static_cast<double>(hasta - ahora) * 0.6));
        const int ms = static_cast<int>(uniforme(std::min(800.0, tope), tope));
        Voto v;
        v.numero = numero;
        v.opcion = opcion;
        votos_.push_back(v);
        const Reloj::time_point abierta = Reloj::now();
        const int g = gen_;
        enHiloEn(ms, [g, numero, abierta](Participante& p) {
            auto& yo = static_cast<ParticipanteIntegrante&>(p);
            if (yo.saliendo_) return;
            for (Voto& x : yo.votos_)
                if (x.numero == numero && x.enviado == Reloj::time_point{}) {
                    if (yo.gen_ != g || !yo.dentro_) {
                        x.error = "se cortó antes de votar";
                        return;
                    }
                    x.enviado = Reloj::now();
                    x.trasAperturaMs = std::chrono::duration<double, std::milli>(x.enviado - abierta).count();
                    yo.mandar({{"type", "voto"}, {"votacion", numero}, {"opcion", x.opcion}});
                    return;
                }
        });
    }

    // --- Los WebRTC ---------------------------------------------------------------------

    void respuesta(int cual, const std::string& sdp) {
        auto* pc = cual == kMedios ? medios_.get() : vista_.get();
        if (!pc) return;
        std::weak_ptr<Participante> w = debil();
        const int g = gen_;
        remota(pc, webrtc::SdpType::kAnswer, sdp, [w, g, cual](std::string err) {
            if (auto s = w.lock())
                s->enHilo([err, g, cual](Participante& p) {
                    auto& yo = static_cast<ParticipanteIntegrante&>(p);
                    if (yo.gen_ != g) return;
                    if (!err.empty()) return yo.fallo(err);
                    auto& lista = cual == kMedios ? yo.pendientesMedios_ : yo.pendientesVista_;
                    (cual == kMedios ? yo.remotaMedios_ : yo.remotaVista_) = true;
                    auto* pc2 = cual == kMedios ? yo.medios_.get() : yo.vista_.get();
                    for (const auto& c : lista) yo.agregarCandidato(pc2, c);
                    lista.clear();
                });
        });
    }

    void candidato(int cual, const json& m) {
        if (!m.contains("candidate")) return;
        json c = m["candidate"];
        if (c.is_string()) c = json{{"candidate", c.get<std::string>()}, {"sdpMLineIndex", 0}};
        auto* pc = cual == kMedios ? medios_.get() : vista_.get();
        if (!pc) return;
        const bool lista = cual == kMedios ? remotaMedios_ : remotaVista_;
        if (lista) agregarCandidato(pc, c.dump());
        else (cual == kMedios ? pendientesMedios_ : pendientesVista_).push_back(c.dump());
    }

    webrtc::RtpEncodingParameters encoding(const Nivel& n, bool activa) const {
        webrtc::RtpEncodingParameters e;
        e.active = activa;
        e.max_bitrate_bps = n.bps;
        e.scale_resolution_down_by = std::max(1.0, static_cast<double>(g_.alto) / n.alto);
        e.max_framerate = n.fps ? n.fps : g_.fps;
        return e;
    }

    void poner(webrtc::RtpTransceiverInterface* t, const Nivel& n, bool activa) {
        if (!t) return;
        auto params = t->sender()->GetParameters();
        if (params.encodings.empty()) return;
        const auto q = encoding(n, activa);
        params.encodings[0].active = q.active;
        params.encodings[0].max_bitrate_bps = q.max_bitrate_bps;
        params.encodings[0].scale_resolution_down_by = q.scale_resolution_down_by;
        params.encodings[0].max_framerate = q.max_framerate;
        t->sender()->SetParameters(params);
    }

    void aplicarCapas() {
        poner(alta_.get(), kAlta, capaAlta_);
        poner(baja_.get(), kBaja, capaBaja_);
    }

    void iniciarMedios() {
        cerrarMedios();
        std::string err;
        medios_ = crearPc(kMedios, configuracionPc({}, false), err);
        if (!medios_) return fallo(err);
        // El micrófono y la cámara en dos capas (comun/capas.js), todo de ida.
        const Pistas p = crearPistas(medios_.get(), {{encoding(kAlta, capaAlta_)}}, false,
                                     webrtc::RtpTransceiverDirection::kSendOnly);
        alta_ = p.video;
        baja_ = alta_ ? otroVideo(medios_.get(), encoding(kBaja, capaBaja_), kBaja.fps) : nullptr;
        std::weak_ptr<Participante> w = debil();
        const int g = gen_;
        ofertar(medios_.get(), [w, g](std::string sdp, std::string err2) {
            if (auto s = w.lock())
                s->enHilo([sdp, err2, g](Participante& q) {
                    auto& yo = static_cast<ParticipanteIntegrante&>(q);
                    if (yo.gen_ != g || !yo.medios_) return;
                    if (!err2.empty()) return yo.fallo(err2);
                    json oferta{{"type", "medios-oferta"}, {"sdp", sdp}};
                    if (yo.alta_ && yo.baja_ && yo.alta_->mid() && yo.baja_->mid())
                        oferta["capas"] = {{"alta", *yo.alta_->mid()}, {"baja", *yo.baja_->mid()}};
                    yo.mandar(oferta);
                });
        });
    }

    void cerrarMedios() {
        if (!medios_) return;
        soltarPistas();
        medios_->Close();
        medios_ = nullptr;
        alta_ = baja_ = nullptr;
        remotaMedios_ = false;
        pendientesMedios_.clear();
    }

    void iniciarVista() {
        if (!c_.o.guion.programa || vista_ || !dentro_) return;
        std::string err;
        vista_ = crearPc(kVista, configuracionPc({}, false), err);
        if (!vista_) return fallo(err);
        webrtc::RtpTransceiverInit solo;
        solo.direction = webrtc::RtpTransceiverDirection::kRecvOnly;
        vista_->AddTransceiver(cricket::MEDIA_TYPE_VIDEO, solo);
        vista_->AddTransceiver(cricket::MEDIA_TYPE_AUDIO, solo);
        std::weak_ptr<Participante> w = debil();
        const int g = gen_;
        ofertar(vista_.get(), [w, g](std::string sdp, std::string err2) {
            if (auto s = w.lock())
                s->enHilo([sdp, err2, g](Participante& q) {
                    auto& yo = static_cast<ParticipanteIntegrante&>(q);
                    if (yo.gen_ != g || !yo.vista_) return;
                    if (!err2.empty()) return yo.fallo(err2);
                    yo.mandar({{"type", "vista-oferta"}, {"sdp", sdp}, {"vista", yo.vistaElegida_}});
                });
        });
    }

    void cerrarVista() {
        if (!vista_) return;
        soltarSumideros();
        vista_->Close();
        vista_ = nullptr;
        remotaVista_ = false;
        pendientesVista_.clear();
    }

    CredencialIntegrante cred_;
    Rol rol_;
    std::mt19937 azar_;
    std::string foto_;        ///< el JPEG de su cámara, en base64 (se arma una vez)
    std::string aparato_;     ///< el token de aparato que dio la sala (después del PIN)
    std::string nombre_, banca_, lugar_, vistaElegida_;
    std::uint64_t ws_ = 0;
    int gen_ = 0, genFotos_ = 0, espera_ = 500;
    bool dentro_ = false, habilitado_ = false, palabra_ = false, pidio_ = false, previo_ = false;
    bool bloqueado_ = false, mandoErrado_ = false, corteProgramado_ = false, palabraProgramada_ = false;
    bool capaAlta_ = true, capaBaja_ = true;
    int errados_ = 0, turno_ = 0, palabras_ = 0, resultados_ = 0, cortes_ = 0, fotos_ = 0;
    int volvio_ = -1; ///< después de un corte: 1 volvió habilitado, 0 no, -2 esperando lo que dice la sala
    double entroMs_ = -1, authMs_ = -1, esperaMs_ = -1, programaMs_ = -1, palabraTrasMs_ = -1, mediosMs_ = -1;
    Reloj::time_point authEnviado_{}, authOk_{}, habilitadoEn_{}, pidioEn_{}, mediosPedido_{}, pingEnviado_{};
    std::string cortado_;
    std::vector<std::string> rechazos_;
    std::vector<Voto> votos_;
    rtc::scoped_refptr<webrtc::PeerConnectionInterface> medios_, vista_;
    rtc::scoped_refptr<webrtc::RtpTransceiverInterface> alta_, baja_;
    bool remotaMedios_ = false, remotaVista_ = false;
    std::vector<std::string> pendientesMedios_, pendientesVista_;
};

} // namespace

std::shared_ptr<Participante> crearIntegrante(Contexto& c, Asignado a, Grupo g, Fabrica& f) {
    return std::make_shared<ParticipanteIntegrante>(c, std::move(a), std::move(g), f);
}

} // namespace hinchada
