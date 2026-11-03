// ============================================================================
// src/Informe.hpp — lo que se ve mientras corre y lo que queda al final
//
// Cada segundo: un bloque en la consola (totales, máquina, procesos vigilados,
// servidor y los primeros streams) y una línea en muestras.jsonl. Al terminar:
// informe.json (para comparar corridas: resumen + series) e informe.html (los
// gráficos en SVG hechos acá: sin bibliotecas ni nada de internet; se abre en
// cualquier navegador, también sin red).
// ============================================================================
#pragma once

#include "Metricas.hpp"
#include "Opciones.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace hinchada {

/// Un segundo de la prueba, ya sumado entre trabajadores y máquinas.
struct Instantanea {
    std::int64_t t = 0;         ///< ms desde 1970
    double segundo = 0;         ///< desde el arranque
    std::string fase;           ///< entrando, midiendo, rampa, saliendo
    Totales totales;
    std::vector<MuestraSistema> maquinas;          ///< una por máquina (la del servidor con rol «sonda»)
    std::vector<MuestraParticipante> participantes; ///< de los trabajadores (con streams si llegaron)
    std::map<std::string, double> servidor;        ///< de Prometheus (ya en tasas)
    double rttP95 = -1;
    int trabajadores = 0;
    int trabajadoresAtrasados = 0; ///< que no mandaron muestra en 3 s (se usó la última)
};

class Informe {
   public:
    Informe(const Opciones& o, std::filesystem::path carpeta);
    const std::filesystem::path& carpeta() const { return carpeta_; }

    void muestra(const Instantanea& s);
    /// Un evento para el informe (el límite de la rampa, errores, etc.).
    void nota(const std::string& texto);
    /// Escribe informe.json e informe.html. `extra` se agrega al JSON.
    void terminar(const nlohmann::json& extra = {});

    /// El texto de consola de una instantánea (público para los tests).
    static std::string consola(const Instantanea& s, int mostrar);
    /// El resumen de la parte medida (fase «midiendo»; si no hubo, todo).
    nlohmann::json resumen() const;
    /// Los códecs de video negociados en cada sentido (la clave «codecs» de informe.json):
    /// «pedido» (la opción --codec), «subida» y «bajada» (cuántos participantes en cada
    /// códec) y «porParticipante» (identidad -> {subida, bajada}).
    nlohmann::json codecs() const;
    std::string html() const;

   private:
    struct Punto {
        double s = 0;
        std::string fase;
        Totales tot;
        double cpuLibre = -1;  ///< el mínimo entre las máquinas que prueban
        double cpuServidor = -1; ///< la máquina de la sonda o el proceso vigilado
        double nucleosProbador = 0, rssProbador = 0;
        std::map<std::string, double> procesos; ///< nombre -> núcleos (vigilados)
        std::map<std::string, double> memoria;  ///< nombre -> MB
        std::map<std::string, double> servidor;
        double redEntrada = -1, redSalida = -1;
        double rttP95 = -1;
    };
    Opciones o_;
    std::filesystem::path carpeta_;
    std::vector<Punto> puntos_;
    std::vector<std::pair<double, std::string>> notas_;
    /// El último códec de video visto de cada participante: identidad -> (subida, bajada).
    std::map<std::string, std::pair<std::string, std::string>> codecs_;
    /// --servidor integrantes: la última ficha de cada uno (identidad -> ficha).
    std::map<std::string, nlohmann::json> integrantes_;
    std::int64_t inicio_ = 0;
};

/// Lee el texto de /metrics de Prometheus: nombre (sin etiquetas, sumado) -> valor;
/// además «nombre{etiqueta=valor}» para las etiquetas de `porEtiqueta`.
std::map<std::string, double> leerPrometheus(const std::string& texto,
                                             const std::vector<std::string>& porEtiqueta = {"direction", "type"});

} // namespace hinchada
