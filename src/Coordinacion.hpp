// ============================================================================
// src/Coordinacion.hpp — un coordinador, N trabajadores (en esta u otras máquinas) y sondas
//
// El Director arma la prueba: reparte los participantes entre los trabajadores
// (cada uno hasta su capacidad), firma los tokens (el secreto no sale de su
// proceso), suelta las entradas de a una (o en escalones si hay rampa), y cada
// segundo junta lo que mandan, lo suma y se lo da al Informe.
//
// Por la red: TCP, un JSON por línea.
//   trabajador → {"tipo":"hola","rol":"trabajador","nombre":…,"capacidad":N,"clave":…}
//   director   → {"tipo":"opciones","opciones":{…}}
//   director   → {"tipo":"agregar","participantes":[{"indice","identidad","grupo","token"}…]}
//   trabajador → {"tipo":"muestra", …MuestraTrabajador}      (cada segundo)
//   director   → {"tipo":"terminar"}
//   sonda      → {"tipo":"hola","rol":"sonda",…} y después {"tipo":"sistema", …MuestraSistema}
// HINCHADA_CLAVE (si está) tiene que coincidir: que no se sume cualquiera.
//
// Un trabajador del mismo proceso (el caso común: una sola máquina, pocos
// participantes) es un Motor que el Director llama directo.
// ============================================================================
#pragma once

#include "Informe.hpp"
#include "Metricas.hpp"
#include "Opciones.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace hinchada {

struct Asignado {
    int indice = 0;
    std::string identidad, grupo, token;
};
nlohmann::json aJson(const Asignado& a);
Asignado asignadoDeJson(const nlohmann::json& j);

/// Lo que corre los participantes (Carga, con libwebrtc).
class Motor {
   public:
    virtual ~Motor() = default;
    virtual bool preparar(const Opciones& o, std::string& error) = 0;
    virtual void agregar(const std::vector<Asignado>& a) = 0;
    virtual MuestraTrabajador medir() = 0;
    virtual void terminar() = 0;
};

/// Una línea JSON por TCP (bloqueante; un hilo lee).
class CanalJson {
   public:
    CanalJson() = default;
    explicit CanalJson(std::intptr_t socket) : s_(socket) {}
    ~CanalJson();
    CanalJson(const CanalJson&) = delete;
    CanalJson& operator=(const CanalJson&) = delete;
    bool conectar(const std::string& hostPuerto, std::string& error);
    bool enviar(const nlohmann::json& j);
    /// Bloquea hasta una línea. false si se cortó.
    bool recibir(nlohmann::json& j);
    void cerrar();

   private:
    std::intptr_t s_ = -1;
    std::string buf_;
    std::mutex escribir_;
};

class Director {
   public:
    Director(const Opciones& o, const std::string& secreto, Informe& informe);
    ~Director();
    /// --servidor integrantes: la credencial de cada uno, en orden (el i-ésimo la recibe en su token).
    void ponerIntegrantes(std::vector<nlohmann::json> lista);
    /// Un motor en este mismo proceso (con su capacidad).
    void agregarLocal(Motor* m, int capacidad);
    /// Escucha trabajadores y sondas en `puerto` (0 = uno libre). Devuelve el puerto o -1.
    int escuchar(int puerto, bool soloLocal);
    /// Espera a `cuantos` trabajadores remotos (con tope de tiempo).
    bool esperarTrabajadores(int cuantos, double segundos);
    /// Corre la prueba entera. Devuelve el código de salida.
    int correr();
    /// Para desde otro hilo (Ctrl+C).
    void pedirFin() { fin_ = true; }

   private:
    struct Impl;
    std::unique_ptr<Impl> d_;
    std::atomic<bool> fin_{false};
};

/// Cuántas PeerConnectionFactory para `participantes` (lo define Carga).
int fabricasAuto(int participantes);

/// `hinchada trabajar`: se conecta al coordinador y corre lo que le asignan.
int trabajar(const Opciones& o, Motor& m, const std::atomic<bool>& fin);
/// `hinchada sonda`: manda la CPU/red/memoria de esta máquina (y de --vigilar).
int sonda(const Opciones& o, const std::atomic<bool>& fin);

/// Las identidades: prefijo-0001…
std::string identidad(const std::string& prefijo, int indice);

/// Lanza un proceso hijo (este mismo programa). Devuelve el pid o 0.
std::uint32_t lanzarHijo(const std::vector<std::string>& args, const std::vector<std::pair<std::string, std::string>>& entorno);
void terminarHijo(std::uint32_t pid);

} // namespace hinchada
