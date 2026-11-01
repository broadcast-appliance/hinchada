// ============================================================================
// src/Sistema.hpp — CPU, memoria y red de la máquina, y de procesos elegidos
//
// Una medición por llamada, contra la anterior (la primera no tiene CPU ni red).
// Solo con lo que trae el sistema:
//   macOS: host_statistics, sysctl NET_RT_IFLIST2 (contadores de 64 bits),
//          proc_pidinfo;
//   Linux: /proc/stat, /proc/meminfo, /proc/net/dev, /proc/<pid>/stat;
//   Windows: GetSystemTimes, GlobalMemoryStatusEx, GetIfTable2, GetProcessTimes.
// Los procesos a vigilar se buscan por nombre (livekit-server, ba-gateway…) y se
// vuelven a buscar cada pocos segundos (si se reinician, cambian de pid).
// ============================================================================
#pragma once

#include "Metricas.hpp"

#include <chrono>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace hinchada {

class Sistema {
   public:
    /// `vigilar`: nombres de procesos; `rol`: «probador» o «sonda».
    Sistema(std::vector<std::string> vigilar, std::string rol);
    MuestraSistema medir();

    /// Los pids cuyo nombre coincide (o empieza con) `nombre`. Público para los tests.
    static std::vector<std::uint32_t> pidsDe(const std::string& nombre);

   private:
    struct Crudo {
        std::uint64_t ocupado = 0, total = 0;
        std::map<std::string, std::pair<std::uint64_t, std::uint64_t>> red; ///< entrada, salida (bytes)
    };
    struct Proc {
        std::string nombre;
        std::uint32_t pid = 0;
        double cpuS = -1; ///< segundos de CPU acumulados
        double rssMb = -1;
    };
    static bool leerCpu(Crudo& c);
    static bool leerRed(Crudo& c);
    static void leerRam(MuestraSistema& m);
    static bool leerProceso(std::uint32_t pid, double& cpuS, double& rssMb);

    std::vector<std::string> vigilar_;
    std::string rol_;
    Crudo previo_;
    bool hayPrevio_ = false;
    std::chrono::steady_clock::time_point tPrevio_;
    std::map<std::uint32_t, double> cpuPrevia_; ///< pid -> segundos de CPU
    std::vector<std::pair<std::string, std::uint32_t>> pids_;
    std::chrono::steady_clock::time_point ultimaBusqueda_{};
};

} // namespace hinchada
