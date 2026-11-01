// ============================================================================
// src/ParticipanteGateway.cpp — un invitado del gateway de BroadcastAppliance
// (se completa con el protocolo del canal /ws unificado).
// ============================================================================
#include "Participantes.hpp"

namespace hinchada {
namespace {

class ParticipanteGateway : public Participante {
   public:
    using Participante::Participante;

   protected:
    void conectar() override {
        fallo("el adaptador del gateway todavía no está");
        etapa("fallido");
    }
    void cerrarTodo() override {}
    std::vector<webrtc::PeerConnectionInterface*> conexiones() override { return {}; }
    void alCandidato(int, const webrtc::IceCandidateInterface*) override {}
    void alPista(int, rtc::scoped_refptr<webrtc::RtpTransceiverInterface>) override {}
    void alEstado(int, webrtc::PeerConnectionInterface::PeerConnectionState) override {}
    std::string pistaRecibida(const std::string&, const std::string& t) override { return t; }
    std::string pistaPropia(const std::string& t) override { return t; }
};

} // namespace

std::shared_ptr<Participante> crearGateway(Contexto& c, Asignado a, Grupo g, Fabrica& f) {
    return std::make_shared<ParticipanteGateway>(c, std::move(a), std::move(g), f);
}

} // namespace hinchada
