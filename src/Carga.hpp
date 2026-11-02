// ============================================================================
// src/Carga.hpp — los participantes de este proceso (el Motor de un trabajador)
//
// Arma lo compartido (red de WebSockets, emisora, fábricas, central del modo
// compartido), crea los participantes que le asignan, junta sus muestras cada
// segundo y, al final, los saca a todos en orden (primero los participantes,
// después las fábricas: libwebrtc exige soltar sus objetos con los hilos vivos).
// ============================================================================
#pragma once

#include "Coordinacion.hpp"
#include "Participantes.hpp"
#include "Sistema.hpp"

#include <map>
#include <memory>
#include <mutex>
#include <vector>

namespace hinchada {

class Carga : public Motor {
   public:
    /// `medirSistema`: un trabajador remoto mide su máquina; el local no (ya lo hace el Director).
    explicit Carga(bool medirSistema);
    ~Carga() override;
    bool preparar(const Opciones& o, std::string& error) override;
    void agregar(const std::vector<Asignado>& a) override;
    MuestraTrabajador medir() override;
    void terminar() override;
    /// Cuántas PeerConnectionFactory conviene para `participantes` en este proceso.
    static int fabricasPara(int participantes);

   private:
    Contexto ctx_;
    bool medirSistema_;
    std::unique_ptr<Sistema> sistema_;
    std::unique_ptr<RedWs> red_;
    std::unique_ptr<Emisora> emisora_;
    std::unique_ptr<Central> central_;
    std::shared_ptr<Reproductor> reproductor_;
    std::vector<std::unique_ptr<Fabrica>> fabricas_;
    std::mutex mu_;
    std::vector<std::shared_ptr<Participante>> participantes_;
    std::uint64_t senalEntrada_ = 0, senalSalida_ = 0, descartados_ = 0, saltos_ = 0, cambios_ = 0;
    std::chrono::steady_clock::time_point tSenal_{};
    bool terminado_ = false;
    std::map<std::string, MuestraParticipante> ultimas_;
    std::size_t ronda_ = 0;
};

} // namespace hinchada
