// ============================================================================
// src/Participantes.hpp — un participante de la prueba (lo común a LiveKit y al gateway)
//
// Todo lo de un participante corre en el hilo de señalización de SU fábrica: los
// mensajes del WebSocket, los avisos de libwebrtc y las mediciones se pasan ahí.
// Así no hay candados por participante y cientos de ellos comparten pocos hilos.
// ============================================================================
#pragma once

#include "Coordinacion.hpp"
#include "Opciones.hpp"
#include "Rtc.hpp"
#include "Simulcast.hpp"
#include "Ws.hpp"

#include "api/jsep.h"
#include "api/peer_connection_interface.h"
#include "api/set_local_description_observer_interface.h"
#include "api/set_remote_description_observer_interface.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace hinchada {

struct Contexto {
    Opciones o;
    RedWs* red = nullptr;
    Emisora* emisora = nullptr;
    bool compartido = false;
    bool grabado = false;
};

class Participante : public std::enable_shared_from_this<Participante> {
   public:
    using Reloj = std::chrono::steady_clock;

    Participante(Contexto& c, Asignado a, Grupo g, Fabrica& f);
    virtual ~Participante();

    /// Empieza a entrar (vuelve enseguida).
    void arrancar();
    /// Sale (avisa al servidor y cierra todo). `listo` se llama en su hilo al terminar.
    void salir(std::function<void()> listo);
    /// Una muestra (getStats de sus conexiones). `listo` se llama en su hilo.
    void medir(std::function<void(MuestraParticipante)> listo);
    const std::string& identidad() const { return a_.identidad; }
    std::weak_ptr<Participante> debil() { return weak_from_this(); }
    /// Corre `f` en el hilo de señalización si el participante sigue vivo.
    void enHilo(std::function<void(Participante&)> f);
    void enHiloEn(int ms, std::function<void(Participante&)> f);

   protected:
    // En el hilo de señalización.
    virtual void conectar() = 0;
    virtual void cerrarTodo() = 0;
    virtual std::vector<webrtc::PeerConnectionInterface*> conexiones() = 0;
    virtual void alCandidato(int pc, const webrtc::IceCandidateInterface* c) = 0;
    virtual void alPista(int pc, rtc::scoped_refptr<webrtc::RtpTransceiverInterface> t) = 0;
    virtual void alEstado(int pc, webrtc::PeerConnectionInterface::PeerConnectionState s) = 0;
    /// El sid de lo que se recibe (por mid o id de pista) y de lo que se manda.
    virtual std::string pistaRecibida(const std::string& mid, const std::string& trackId) = 0;
    virtual std::string pistaPropia(const std::string& trackId) = 0;

    /// Una PeerConnection con su observador (que vive lo mismo que el participante).
    rtc::scoped_refptr<webrtc::PeerConnectionInterface> crearPc(int cual,
                                                                const webrtc::PeerConnectionInterface::RTCConfiguration& c,
                                                                std::string& error);
    /// Publica las pistas propias del grupo (video y/o audio) en `pc`.
    struct Pistas {
        rtc::scoped_refptr<webrtc::RtpTransceiverInterface> video, audio; ///< video: el primero
        std::vector<rtc::scoped_refptr<webrtc::RtpTransceiverInterface>> videos;
        std::string cidVideo, cidAudio;
    };
    /// `videos`: un transceptor por elemento (con sus encodings), todos con la misma pista.
    Pistas crearPistas(webrtc::PeerConnectionInterface* pc,
                       const std::vector<std::vector<webrtc::RtpEncodingParameters>>& videos, bool red,
                       webrtc::RtpTransceiverDirection dir = webrtc::RtpTransceiverDirection::kSendOnly);
    /// Otro video de la misma cámara con su propia fuente a `fps` (como Chrome, donde cada
    /// sender recorta los cuadros por su lado: en libwebrtc una pista compartida entrega a
    /// todos el fps del más lento). Mismo stream; sendonly.
    rtc::scoped_refptr<webrtc::RtpTransceiverInterface> otroVideo(webrtc::PeerConnectionInterface* pc,
                                                                  const webrtc::RtpEncodingParameters& e, int fps);
    /// El rid con que se cuenta una salida que no tiene (las capas del gateway van por mid).
    virtual std::string ridDeMid(const std::string&) { return {}; }
    /// Lo propio de cada tipo para la muestra (los integrantes: su ficha). null = nada.
    virtual nlohmann::json ficha() const { return nullptr; }
    void soltarPistas();
    /// Engancha un sumidero (cuenta lo decodificado) a un video recibido.
    void engancharVideo(rtc::scoped_refptr<webrtc::RtpTransceiverInterface> t);
    void soltarSumideros();
    /// Cambia la etapa (conectando, conectado, caido…) y anota cuánto tardó la primera vez.
    void etapa(const std::string& e);
    void fallo(const std::string& error) {
        error_ = error;
        depurar("error: " + error);
    }
    /// Con HINCHADA_DEPURAR=1, lo que pasa en la señalización (a stderr).
    void depurar(const std::string& texto) const;

    // Ayudas de libwebrtc con lambdas.
    void ofertar(webrtc::PeerConnectionInterface* pc, std::function<void(std::string sdp, std::string error)> listo);
    void responder(webrtc::PeerConnectionInterface* pc, std::function<void(std::string sdp, std::string error)> listo);
    void remota(webrtc::PeerConnectionInterface* pc, webrtc::SdpType tipo, const std::string& sdp,
                std::function<void(std::string error)> listo);
    void agregarCandidato(webrtc::PeerConnectionInterface* pc, const std::string& json);


    Contexto& c_;
    Asignado a_;
    Grupo g_;
    Fabrica& fab_;
    Reloj::time_point inicio_{};
    std::string etapa_ = "esperando";
    std::string error_;
    std::uint32_t reconexiones_ = 0;
    double unionMs_ = -1;
    std::uint32_t dynacast_ = 0; ///< desde la última muestra
    double senalRttMs_ = -1;
    bool saliendo_ = false;
    std::map<std::string, std::string> publicadorDe_; ///< sid de pista -> identidad
    std::atomic<bool> midiendo_{false};

   private:
    struct Observador;
    std::vector<std::unique_ptr<Observador>> observadores_;
    rtc::scoped_refptr<FuenteVideo> fuenteVideo_;
    rtc::scoped_refptr<FuenteAudio> fuenteAudio_;
    std::vector<rtc::scoped_refptr<FuenteVideo>> otrasFuentes_;
    struct Sumidero {
        rtc::scoped_refptr<webrtc::VideoTrackInterface> pista;
        std::unique_ptr<SumideroVideo> s;
    };
    std::map<std::string, Sumidero> sumideros_; ///< por id de pista
    std::map<webrtc::PeerConnectionInterface*, std::unique_ptr<EstadoStats>> stats_;
};

std::shared_ptr<Participante> crearLiveKit(Contexto& c, Asignado a, Grupo g, Fabrica& f);
std::shared_ptr<Participante> crearGateway(Contexto& c, Asignado a, Grupo g, Fabrica& f);
/// Un integrante de la asamblea por la sesión remota del gateway (ParticipanteIntegrante.cpp).
std::shared_ptr<Participante> crearIntegrante(Contexto& c, Asignado a, Grupo g, Fabrica& f);

} // namespace hinchada
