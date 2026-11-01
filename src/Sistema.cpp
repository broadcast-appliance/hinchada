// ============================================================================
// src/Sistema.cpp — ver Sistema.hpp
// ============================================================================
#include "Sistema.hpp"

#include "Plataforma.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <sstream>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2ipdef.h>
#include <iphlpapi.h>
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>
#elif defined(__APPLE__)
#include <libproc.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <net/if.h>
#include <net/route.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <unistd.h>
#elif defined(__linux__)
#include <dirent.h>
#include <unistd.h>
#endif

namespace hinchada {
namespace {

/// Interfaces que no son red de verdad (loopback, túneles del sistema, puentes).
bool ignorarInterfaz(const std::string& n) {
    for (const char* p : {"lo", "gif", "stf", "anpi", "awdl", "llw", "ap", "utun", "bridge", "docker", "veth", "Loopback"})
        if (n.rfind(p, 0) == 0) return true;
    return false;
}

std::string minus(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

} // namespace

Sistema::Sistema(std::vector<std::string> vigilar, std::string rol) : vigilar_(std::move(vigilar)), rol_(std::move(rol)) {}

// --- Por sistema -------------------------------------------------------------------

#if defined(__APPLE__)

bool Sistema::leerCpu(Crudo& c) {
    host_cpu_load_info_data_t info;
    mach_msg_type_number_t n = HOST_CPU_LOAD_INFO_COUNT;
    if (host_statistics(mach_host_self(), HOST_CPU_LOAD_INFO, reinterpret_cast<host_info_t>(&info), &n) != KERN_SUCCESS)
        return false;
    const std::uint64_t u = info.cpu_ticks[CPU_STATE_USER], s = info.cpu_ticks[CPU_STATE_SYSTEM],
                        ni = info.cpu_ticks[CPU_STATE_NICE], id = info.cpu_ticks[CPU_STATE_IDLE];
    c.ocupado = u + s + ni;
    c.total = u + s + ni + id;
    return true;
}

void Sistema::leerRam(MuestraSistema& m) {
    std::uint64_t total = 0;
    std::size_t len = sizeof total;
    if (sysctlbyname("hw.memsize", &total, &len, nullptr, 0) == 0) m.ramTotalMb = static_cast<double>(total) / 1048576.0;
    vm_statistics64_data_t vm;
    mach_msg_type_number_t n = HOST_VM_INFO64_COUNT;
    if (host_statistics64(mach_host_self(), HOST_VM_INFO64, reinterpret_cast<host_info64_t>(&vm), &n) == KERN_SUCCESS) {
        const double pagina = static_cast<double>(vm_kernel_page_size);
        // «Usada» como la cuenta el Monitor de Actividad: app + cableada + comprimida.
        const double usada = (static_cast<double>(vm.internal_page_count) - static_cast<double>(vm.purgeable_count) +
                              static_cast<double>(vm.wire_count) + static_cast<double>(vm.compressor_page_count)) *
                             pagina;
        m.ramUsadaMb = usada / 1048576.0;
    }
}

bool Sistema::leerRed(Crudo& c) {
    int mib[6] = {CTL_NET, PF_ROUTE, 0, 0, NET_RT_IFLIST2, 0};
    std::size_t len = 0;
    if (sysctl(mib, 6, nullptr, &len, nullptr, 0) != 0) return false;
    std::vector<char> buf(len);
    if (sysctl(mib, 6, buf.data(), &len, nullptr, 0) != 0) return false;
    for (std::size_t p = 0; p < len;) {
        const auto* h = reinterpret_cast<const if_msghdr*>(buf.data() + p);
        if (h->ifm_msglen == 0) break;
        if (h->ifm_type == RTM_IFINFO2) {
            const auto* h2 = reinterpret_cast<const if_msghdr2*>(h);
            char nombre[IF_NAMESIZE] = {0};
            if_indextoname(h2->ifm_index, nombre);
            c.red[nombre] = {h2->ifm_data.ifi_ibytes, h2->ifm_data.ifi_obytes};
        }
        p += h->ifm_msglen;
    }
    return true;
}

bool Sistema::leerProceso(std::uint32_t pid, double& cpuS, double& rssMb) {
    proc_taskinfo ti{};
    if (proc_pidinfo(static_cast<int>(pid), PROC_PIDTASKINFO, 0, &ti, sizeof ti) != sizeof ti) return false;
    static mach_timebase_info_data_t tb = [] {
        mach_timebase_info_data_t t{};
        mach_timebase_info(&t);
        return t;
    }();
    // En Apple Silicon los tiempos vienen en unidades de mach, no en nanosegundos.
    const double ns = static_cast<double>(ti.pti_total_user + ti.pti_total_system) * tb.numer / tb.denom;
    cpuS = ns / 1e9;
    rssMb = static_cast<double>(ti.pti_resident_size) / 1048576.0;
    return true;
}

std::vector<std::uint32_t> Sistema::pidsDe(const std::string& nombre) {
    std::vector<std::uint32_t> out;
    const int n = proc_listallpids(nullptr, 0);
    if (n <= 0) return out;
    std::vector<pid_t> pids(static_cast<std::size_t>(n) + 64);
    const int m = proc_listallpids(pids.data(), static_cast<int>(pids.size() * sizeof(pid_t)));
    const std::string buscado = minus(nombre);
    for (int i = 0; i < m; ++i) {
        char nom[2 * MAXCOMLEN + 1] = {0};
        if (proc_name(pids[static_cast<std::size_t>(i)], nom, sizeof nom) <= 0) continue;
        const std::string s = minus(nom);
        if (s == buscado || (s.size() >= 15 && buscado.rfind(s, 0) == 0) || s.rfind(buscado, 0) == 0)
            out.push_back(static_cast<std::uint32_t>(pids[static_cast<std::size_t>(i)]));
    }
    return out;
}

#elif defined(__linux__)

bool Sistema::leerCpu(Crudo& c) {
    std::ifstream f("/proc/stat");
    std::string cpu;
    std::uint64_t v[8] = {0};
    if (!(f >> cpu) || cpu != "cpu") return false;
    for (auto& x : v) f >> x;
    const std::uint64_t idle = v[3] + v[4];
    c.total = v[0] + v[1] + v[2] + v[3] + v[4] + v[5] + v[6] + v[7];
    c.ocupado = c.total - idle;
    return true;
}

void Sistema::leerRam(MuestraSistema& m) {
    std::ifstream f("/proc/meminfo");
    std::string k;
    double v = 0, total = -1, disponible = -1;
    std::string unidad;
    while (f >> k >> v >> unidad) {
        if (k == "MemTotal:") total = v / 1024.0;
        else if (k == "MemAvailable:") disponible = v / 1024.0;
    }
    m.ramTotalMb = total;
    if (total > 0 && disponible >= 0) m.ramUsadaMb = total - disponible;
}

bool Sistema::leerRed(Crudo& c) {
    std::ifstream f("/proc/net/dev");
    std::string linea;
    std::getline(f, linea);
    std::getline(f, linea);
    while (std::getline(f, linea)) {
        const auto dos = linea.find(':');
        if (dos == std::string::npos) continue;
        std::string nom = linea.substr(0, dos);
        nom.erase(0, nom.find_first_not_of(' '));
        std::istringstream ss(linea.substr(dos + 1));
        std::uint64_t v[16] = {0};
        for (auto& x : v) ss >> x;
        c.red[nom] = {v[0], v[8]};
    }
    return true;
}

bool Sistema::leerProceso(std::uint32_t pid, double& cpuS, double& rssMb) {
    std::ifstream f("/proc/" + std::to_string(pid) + "/stat");
    std::string todo;
    if (!std::getline(f, todo)) return false;
    const auto cierre = todo.rfind(')');
    if (cierre == std::string::npos) return false;
    std::istringstream ss(todo.substr(cierre + 2));
    std::string campo;
    std::vector<std::string> c;
    while (ss >> campo) c.push_back(campo);
    if (c.size() < 22) return false;
    const double tick = static_cast<double>(sysconf(_SC_CLK_TCK));
    cpuS = (std::stod(c[11]) + std::stod(c[12])) / tick;
    rssMb = std::stod(c[21]) * static_cast<double>(sysconf(_SC_PAGESIZE)) / 1048576.0;
    return true;
}

std::vector<std::uint32_t> Sistema::pidsDe(const std::string& nombre) {
    std::vector<std::uint32_t> out;
    const std::string buscado = minus(nombre);
    DIR* d = opendir("/proc");
    if (!d) return out;
    while (dirent* e = readdir(d)) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        std::ifstream f(std::string("/proc/") + e->d_name + "/comm");
        std::string s;
        std::getline(f, s);
        s = minus(s);
        // comm se corta a 15 caracteres («livekit-server» entra justo).
        if (s == buscado || (s.size() == 15 && buscado.rfind(s, 0) == 0) || s.rfind(buscado, 0) == 0)
            out.push_back(static_cast<std::uint32_t>(std::atoi(e->d_name)));
    }
    closedir(d);
    return out;
}

#elif defined(_WIN32)

namespace {
std::uint64_t ft(const FILETIME& f) { return (static_cast<std::uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime; }
} // namespace

bool Sistema::leerCpu(Crudo& c) {
    FILETIME idle, kernel, user;
    if (!GetSystemTimes(&idle, &kernel, &user)) return false;
    c.total = ft(kernel) + ft(user); // kernel incluye idle
    c.ocupado = c.total - ft(idle);
    return true;
}

void Sistema::leerRam(MuestraSistema& m) {
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof ms;
    if (!GlobalMemoryStatusEx(&ms)) return;
    m.ramTotalMb = static_cast<double>(ms.ullTotalPhys) / 1048576.0;
    m.ramUsadaMb = static_cast<double>(ms.ullTotalPhys - ms.ullAvailPhys) / 1048576.0;
}

bool Sistema::leerRed(Crudo& c) {
    MIB_IF_TABLE2* t = nullptr;
    if (GetIfTable2(&t) != NO_ERROR || t == nullptr) return false;
    for (ULONG i = 0; i < t->NumEntries; ++i) {
        const MIB_IF_ROW2& r = t->Table[i];
        if (r.Type == IF_TYPE_SOFTWARE_LOOPBACK || !r.InterfaceAndOperStatusFlags.HardwareInterface) continue;
        char nom[256] = {0};
        WideCharToMultiByte(CP_UTF8, 0, r.Alias, -1, nom, sizeof nom, nullptr, nullptr);
        c.red[nom] = {r.InOctets, r.OutOctets};
    }
    FreeMibTable(t);
    return true;
}

bool Sistema::leerProceso(std::uint32_t pid, double& cpuS, double& rssMb) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    if (!h) h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    FILETIME a, b, k, u;
    bool ok = GetProcessTimes(h, &a, &b, &k, &u) != 0;
    if (ok) cpuS = static_cast<double>(ft(k) + ft(u)) / 1e7;
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(h, &pmc, sizeof pmc)) rssMb = static_cast<double>(pmc.WorkingSetSize) / 1048576.0;
    CloseHandle(h);
    return ok;
}

std::vector<std::uint32_t> Sistema::pidsDe(const std::string& nombre) {
    std::vector<std::uint32_t> out;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    const std::string buscado = minus(nombre);
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof pe;
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        char nom[MAX_PATH] = {0};
        WideCharToMultiByte(CP_UTF8, 0, pe.szExeFile, -1, nom, sizeof nom, nullptr, nullptr);
        std::string s = minus(nom);
        if (s.size() > 4 && s.compare(s.size() - 4, 4, ".exe") == 0) s.resize(s.size() - 4);
        if (s == buscado || s.rfind(buscado, 0) == 0) out.push_back(pe.th32ProcessID);
    }
    CloseHandle(snap);
    return out;
}

#endif

// --- Común --------------------------------------------------------------------------

MuestraSistema Sistema::medir() {
    MuestraSistema m;
    m.maquina = nombreHost();
    m.rol = rol_;
    m.nucleos = static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
    leerRam(m);
    Crudo c;
    const bool cpuOk = leerCpu(c);
    const bool redOk = leerRed(c);
    const auto t = std::chrono::steady_clock::now();
    const double dt = hayPrevio_ ? std::chrono::duration<double>(t - tPrevio_).count() : 0;
    if (hayPrevio_ && dt > 0.05) {
        if (cpuOk && c.total > previo_.total)
            m.cpuPct = std::clamp(static_cast<double>(c.ocupado - std::min(c.ocupado, previo_.ocupado)) /
                                      static_cast<double>(c.total - previo_.total) * 100.0,
                                  0.0, 100.0);
        if (redOk) {
            double ent = 0, sal = 0;
            for (const auto& [nom, v] : c.red) {
                const auto it = previo_.red.find(nom);
                if (it == previo_.red.end() || ignorarInterfaz(nom)) continue;
                const double e = v.first >= it->second.first ? static_cast<double>(v.first - it->second.first) * 8 / dt / 1e6 : 0;
                const double s = v.second >= it->second.second ? static_cast<double>(v.second - it->second.second) * 8 / dt / 1e6 : 0;
                ent += e;
                sal += s;
                if (e > 0.001 || s > 0.001) m.interfaces.push_back({nom, e, s});
            }
            // El loopback aparte: con el servidor en la misma máquina, todo pasa por ahí.
            for (const auto& [nom, v] : c.red) {
                if (nom.rfind("lo", 0) != 0) continue;
                const auto it = previo_.red.find(nom);
                if (it == previo_.red.end()) continue;
                const double e = v.first >= it->second.first ? static_cast<double>(v.first - it->second.first) * 8 / dt / 1e6 : 0;
                const double s = v.second >= it->second.second ? static_cast<double>(v.second - it->second.second) * 8 / dt / 1e6 : 0;
                if (e > 0.001 || s > 0.001) m.interfaces.push_back({nom, e, s});
            }
            m.redEntradaMbps = ent;
            m.redSalidaMbps = sal;
            std::sort(m.interfaces.begin(), m.interfaces.end(),
                      [](const Interfaz& a, const Interfaz& b) { return a.entradaMbps + a.salidaMbps > b.entradaMbps + b.salidaMbps; });
        }
    }
    // Procesos: el propio y los vigilados (se vuelven a buscar cada 5 s).
    if (t - ultimaBusqueda_ > std::chrono::seconds(5)) {
        ultimaBusqueda_ = t;
        pids_.clear();
        for (const std::string& n : vigilar_)
            for (std::uint32_t pid : pidsDe(n))
                if (pid != pidPropio()) pids_.emplace_back(n, pid);
    }
    std::vector<std::pair<std::string, std::uint32_t>> todos = {{rol_ == "sonda" ? "sonda" : "hinchada", pidPropio()}};
    todos.insert(todos.end(), pids_.begin(), pids_.end());
    std::map<std::uint32_t, double> cpuAhora;
    for (const auto& [nom, pid] : todos) {
        ProcesoVigilado p;
        p.nombre = nom;
        p.pid = pid;
        double cpuS = -1, rss = -1;
        if (leerProceso(pid, cpuS, rss)) {
            p.rssMb = rss;
            cpuAhora[pid] = cpuS;
            const auto it = cpuPrevia_.find(pid);
            if (it != cpuPrevia_.end() && dt > 0.05) {
                p.nucleos = std::max(0.0, (cpuS - it->second) / dt);
                p.cpuPct = p.nucleos / m.nucleos * 100.0;
            }
        }
        m.procesos.push_back(p);
    }
    cpuPrevia_ = std::move(cpuAhora);
    previo_ = std::move(c);
    hayPrevio_ = true;
    tPrevio_ = t;
    return m;
}

} // namespace hinchada
