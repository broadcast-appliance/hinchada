// ============================================================================
// src/Coordinacion.cpp — ver Coordinacion.hpp
// ============================================================================
#include "Coordinacion.hpp"

#include "Plataforma.hpp"
#include "Sistema.hpp"
#include "Token.hpp"
#include "Ws.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
using socklen_t = int;
static void cerrarSocket(std::intptr_t s) { closesocket(static_cast<SOCKET>(s)); }
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
static void cerrarSocket(std::intptr_t s) { ::close(static_cast<int>(s)); }
#endif

namespace hinchada {
namespace {

using json = nlohmann::json;
using Reloj = std::chrono::steady_clock;

std::int64_t ahoraMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

void iniciarRed() {
#if defined(_WIN32)
    static std::once_flag f;
    std::call_once(f, [] {
        WSADATA w;
        WSAStartup(MAKEWORD(2, 2), &w);
    });
#else
    signal(SIGPIPE, SIG_IGN);
#endif
}

} // namespace

json aJson(const Asignado& a) {
    return {{"indice", a.indice}, {"identidad", a.identidad}, {"grupo", a.grupo}, {"token", a.token}};
}

Asignado asignadoDeJson(const json& j) {
    Asignado a;
    a.indice = j.value("indice", 0);
    a.identidad = j.value("identidad", "");
    a.grupo = j.value("grupo", "");
    a.token = j.value("token", "");
    return a;
}

std::string identidad(const std::string& prefijo, int indice) {
    char b[32];
    std::snprintf(b, sizeof b, "%04d", indice + 1);
    return prefijo + "-" + b;
}

// --- CanalJson ----------------------------------------------------------------------

CanalJson::~CanalJson() { cerrar(); }

bool CanalJson::conectar(const std::string& hostPuerto, std::string& error) {
    iniciarRed();
    const std::size_t dos = hostPuerto.rfind(':');
    if (dos == std::string::npos) {
        error = "coordinador: host:puerto";
        return false;
    }
    const std::string host = hostPuerto.substr(0, dos), puerto = hostPuerto.substr(dos + 1);
    addrinfo pista{}, *res = nullptr;
    pista.ai_socktype = SOCK_STREAM;
    pista.ai_family = AF_UNSPEC;
    if (getaddrinfo(host.c_str(), puerto.c_str(), &pista, &res) != 0 || res == nullptr) {
        error = "no se encuentra " + host;
        return false;
    }
    for (addrinfo* a = res; a; a = a->ai_next) {
        const auto s = static_cast<std::intptr_t>(::socket(a->ai_family, a->ai_socktype, a->ai_protocol));
        if (s < 0) continue;
        if (::connect(static_cast<int>(s), a->ai_addr, static_cast<socklen_t>(a->ai_addrlen)) == 0) {
            s_ = s;
            break;
        }
        cerrarSocket(s);
    }
    freeaddrinfo(res);
    if (s_ < 0) error = "no se pudo conectar a " + hostPuerto;
    return s_ >= 0;
}

bool CanalJson::enviar(const json& j) {
    const std::string l = j.dump() + "\n";
    std::lock_guard<std::mutex> g(escribir_);
    std::size_t n = 0;
    while (n < l.size()) {
        const auto r = ::send(static_cast<int>(s_), l.data() + n, static_cast<int>(l.size() - n), 0);
        if (r <= 0) return false;
        n += static_cast<std::size_t>(r);
    }
    return true;
}

bool CanalJson::recibir(json& j) {
    while (true) {
        const std::size_t fin = buf_.find('\n');
        if (fin != std::string::npos) {
            const std::string linea = buf_.substr(0, fin);
            buf_.erase(0, fin + 1);
            j = json::parse(linea, nullptr, false);
            if (j.is_discarded()) continue;
            return true;
        }
        char tmp[65536];
        const auto r = ::recv(static_cast<int>(s_), tmp, sizeof tmp, 0);
        if (r <= 0) return false;
        buf_.append(tmp, static_cast<std::size_t>(r));
        if (buf_.size() > (64u << 20)) return false;
    }
}

void CanalJson::cerrar() {
    if (s_ >= 0) {
#if defined(_WIN32)
        shutdown(static_cast<SOCKET>(s_), SD_BOTH);
#else
        shutdown(static_cast<int>(s_), SHUT_RDWR);
#endif
        cerrarSocket(s_);
        s_ = -1;
    }
}

// --- Procesos hijos -------------------------------------------------------------------

std::uint32_t lanzarHijo(const std::vector<std::string>& args, const std::vector<std::pair<std::string, std::string>>& entorno) {
    const std::string exe = rutaPrograma().string();
#if defined(_WIN32)
    std::string linea = "\"" + exe + "\"";
    for (const auto& a : args) linea += " \"" + a + "\"";
    for (const auto& [k, v] : entorno) SetEnvironmentVariableA(k.c_str(), v.c_str());
    STARTUPINFOA si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessA(nullptr, linea.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return 0;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    for (const auto& [k, v] : entorno) SetEnvironmentVariableA(k.c_str(), nullptr);
    return pi.dwProcessId;
#else
    std::vector<std::string> todos = {exe};
    todos.insert(todos.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (auto& a : todos) argv.push_back(a.data());
    argv.push_back(nullptr);
    std::vector<std::string> env;
    for (char** e = environ; *e; ++e) env.emplace_back(*e);
    for (const auto& [k, v] : entorno) env.push_back(k + "=" + v);
    std::vector<char*> envp;
    for (auto& e : env) envp.push_back(e.data());
    envp.push_back(nullptr);
    pid_t pid = 0;
    if (posix_spawn(&pid, exe.c_str(), nullptr, nullptr, argv.data(), envp.data()) != 0) return 0;
    return static_cast<std::uint32_t>(pid);
#endif
}

void terminarHijo(std::uint32_t pid) {
    if (pid == 0) return;
#if defined(_WIN32)
    if (HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid)) {
        if (WaitForSingleObject(h, 5000) != WAIT_OBJECT_0) TerminateProcess(h, 1);
        CloseHandle(h);
    }
#else
    // Los hijos se van solos cuando el coordinador les dice «terminar» (o se corta el
    // canal); si en 5 s no, se los termina.
    for (int i = 0; i < 50; ++i) {
        int st = 0;
        if (waitpid(static_cast<pid_t>(pid), &st, WNOHANG) == static_cast<pid_t>(pid)) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    kill(static_cast<pid_t>(pid), SIGTERM);
    int st = 0;
    waitpid(static_cast<pid_t>(pid), &st, 0);
#endif
}

// --- Director ---------------------------------------------------------------------------

struct Director::Impl {
    Opciones o;
    std::string secreto;
    Informe& informe;
    Sistema sistema;
    /// --servidor integrantes: la credencial de cada uno (va en su Asignado::token).
    std::vector<json> integrantes;

    struct Trabajador {
        std::string nombre, maquina;
        int capacidad = 0;
        int asignados = 0;
        Motor* local = nullptr;
        std::shared_ptr<CanalJson> canal;
        MuestraTrabajador ultima;
        Reloj::time_point cuando{};
        bool vivo = true;
    };
    std::mutex mu;
    std::vector<std::shared_ptr<Trabajador>> trabajadores;
    std::map<std::string, std::pair<MuestraSistema, Reloj::time_point>> sondas;
    std::intptr_t escucha = -1;
    std::thread aceptador;
    std::vector<std::thread> lectores;
    std::atomic<bool> parar{false};

    // Prometheus (en su hilo: un servidor lento no frena el segundo).
    std::mutex promMu;
    std::map<std::string, double> promTasas;
    std::thread promHilo;

    Impl(const Opciones& op, const std::string& s, Informe& inf)
        : o(op), secreto(s), informe(inf), sistema(op.vigilar, "probador") {}

    void atender(std::shared_ptr<CanalJson> c) {
        json hola;
        if (!c->recibir(hola) || hola.value("tipo", "") != "hola") return;
        if (!o.claveCoordinacion.empty() && hola.value("clave", "") != o.claveCoordinacion) {
            c->enviar({{"tipo", "error"}, {"error", "clave de coordinación distinta"}});
            return;
        }
        const std::string rol = hola.value("rol", "trabajador");
        const std::string nombre = hola.value("nombre", "?");
        if (rol == "sonda") {
            informe.nota("se sumó la sonda «" + nombre + "»");
            json m;
            while (!parar && c->recibir(m))
                if (m.value("tipo", "") == "sistema") {
                    MuestraSistema s = sistemaDeJson(m["sistema"]);
                    s.rol = "sonda";
                    std::lock_guard<std::mutex> g(mu);
                    sondas[nombre] = {s, Reloj::now()};
                }
            std::lock_guard<std::mutex> g(mu);
            sondas.erase(nombre);
            return;
        }
        auto t = std::make_shared<Trabajador>();
        t->nombre = nombre;
        t->maquina = hola.value("maquina", "");
        t->capacidad = std::max(1, hola.value("capacidad", 100));
        t->canal = c;
        c->enviar({{"tipo", "opciones"}, {"opciones", aJson(o)}});
        {
            std::lock_guard<std::mutex> g(mu);
            trabajadores.push_back(t);
        }
        informe.nota("se sumó el trabajador «" + nombre + "» (" + t->maquina + ", hasta " + std::to_string(t->capacidad) + ")");
        json m;
        while (!parar && c->recibir(m)) {
            if (m.value("tipo", "") != "muestra") continue;
            MuestraTrabajador mt;
            mt.trabajador = m.value("trabajador", nombre);
            mt.t = m.value("t", 0LL);
            mt.totales = totalesDeJson(m["totales"]);
            mt.sistema = sistemaDeJson(m["sistema"]);
            for (const auto& p : m["participantes"]) mt.participantes.push_back(participanteDeJson(p));
            std::lock_guard<std::mutex> g(mu);
            t->ultima = std::move(mt);
            t->cuando = Reloj::now();
        }
        std::lock_guard<std::mutex> g(mu);
        if (t->vivo && !parar) informe.nota("se cortó el trabajador «" + nombre + "»");
        t->vivo = false;
    }

    void hiloPrometheus() {
        // LiveKit actualiza sus contadores de a ráfagas: las tasas, sobre unos 5 s.
        std::deque<std::pair<Reloj::time_point, std::map<std::string, double>>> historia;
        while (!parar) {
            const auto t0 = Reloj::now();
            std::string cuerpo, err;
            if (httpGet(o.prometheus, o.tls, 2000, cuerpo, err)) {
                const auto v = leerPrometheus(cuerpo);
                std::map<std::string, double> tasas;
                while (historia.size() > 1 && t0 - historia[1].first >= std::chrono::seconds(5)) historia.pop_front();
                static const std::map<std::string, double> vacio;
                const auto& previo = historia.empty() ? vacio : historia.front().second;
                const double dt = historia.empty() ? 0 : std::chrono::duration<double>(t0 - historia.front().first).count();
                const auto tasa = [&](const std::string& k) {
                    const auto a = v.find(k);
                    const auto b = previo.find(k);
                    return a == v.end() || b == previo.end() || dt <= 0 ? -1.0 : std::max(0.0, (a->second - b->second) / dt);
                };
                const auto valor = [&](const std::string& k) {
                    const auto a = v.find(k);
                    return a == v.end() ? -1.0 : a->second;
                };
                // Lo que expone livekit-server en /metrics (pkg/telemetry/prometheus).
                const double ent = tasa("livekit_packet_bytes{direction=incoming}");
                const double sal = tasa("livekit_packet_bytes{direction=outgoing}");
                if (ent >= 0) tasas["entradaMbps"] = ent * 8 / 1e6;
                if (sal >= 0) tasas["salidaMbps"] = sal * 8 / 1e6;
                const double cpu = tasa("process_cpu_seconds_total");
                if (cpu >= 0) tasas["nucleos"] = cpu;
                const double rss = valor("process_resident_memory_bytes");
                if (rss >= 0) tasas["memoriaMb"] = rss / 1048576.0;
                const std::pair<const char*, const char*> valores[] = {
                    {"livekit_room_total", "salas"},
                    {"livekit_participant_total", "participantes"},
                    {"livekit_track_published_total", "publicadas"},
                    {"livekit_track_subscribed_total", "suscriptas"},
                    {"go_goroutines", "gorutinas"}};
                for (const auto& [k, n] : valores)
                    if (const double x = valor(k); x >= 0) tasas[n] = x;
                const std::pair<const char*, const char*> contadores[] = {
                    {"livekit_nack_total", "nack/s"}, {"livekit_pli_total", "pli/s"}, {"livekit_packet_loss_total", "perdidos/s"}};
                for (const auto& [k, n] : contadores)
                    if (const double x = tasa(k); x >= 0) tasas[n] = x;
                std::lock_guard<std::mutex> g(promMu);
                promTasas = std::move(tasas);
                historia.emplace_back(t0, v);
            }
            while (!parar && Reloj::now() - t0 < std::chrono::seconds(1))
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }

    int capacidadLibre() {
        int n = 0;
        for (auto& t : trabajadores)
            if (t->vivo) n += std::max(0, t->capacidad - t->asignados);
        return n;
    }

    /// Reparte `a` entre los trabajadores (al que tenga menos asignados).
    bool repartir(std::vector<Asignado> as) {
        std::map<Trabajador*, std::vector<Asignado>> lotes;
        {
            std::lock_guard<std::mutex> g(mu);
            for (Asignado& a : as) {
                Trabajador* mejor = nullptr;
                for (auto& t : trabajadores)
                    if (t->vivo && t->asignados < t->capacidad &&
                        (!mejor || static_cast<double>(t->asignados) / t->capacidad < static_cast<double>(mejor->asignados) / mejor->capacidad))
                        mejor = t.get();
                if (!mejor) return false;
                ++mejor->asignados;
                lotes[mejor].push_back(std::move(a));
            }
        }
        for (auto& [t, l] : lotes) {
            if (t->local) {
                t->local->agregar(l);
            } else {
                json ps = json::array();
                for (const auto& a : l) ps.push_back(aJson(a));
                t->canal->enviar({{"tipo", "agregar"}, {"participantes", ps}});
            }
        }
        return true;
    }

    Asignado asignado(int i, const std::vector<std::pair<std::string, int>>& grupos) {
        Asignado a;
        a.indice = i;
        a.identidad = identidad(o.prefijo, i);
        int acum = 0;
        for (const auto& [g, n] : grupos) {
            acum += n;
            if (i < acum) {
                a.grupo = g;
                break;
            }
        }
        if (o.servidor == "livekit" && !secreto.empty()) {
            Permisos p;
            p.sala = o.sala;
            a.token = tokenLiveKit(o.apiKey, secreto, a.identidad, a.identidad, p, 12 * 3600);
        } else if (o.servidor == "gateway") {
            a.token = secreto; // el PIN de la sala: cada uno pide su token de un solo uso
        } else if (o.servidor == "integrantes" && i < static_cast<int>(integrantes.size())) {
            a.token = integrantes[static_cast<std::size_t>(i)].dump(); // su link y PIN (o usuario y contraseña)
        }
        return a;
    }

    Instantanea juntar(double segundo, const std::string& fase) {
        Instantanea s;
        s.t = ahoraMs();
        s.segundo = segundo;
        s.fase = fase;
        MuestraSistema propia = sistema.medir();
        {
            std::lock_guard<std::mutex> g(promMu);
            s.servidor = promTasas;
        }
        std::vector<std::shared_ptr<Trabajador>> ts;
        {
            std::lock_guard<std::mutex> g(mu);
            ts = trabajadores;
        }
        std::map<std::string, MuestraSistema> porMaquina;
        porMaquina[propia.maquina] = propia;
        std::vector<double> rtts;
        for (auto& t : ts) {
            MuestraTrabajador m;
            if (t->local) {
                m = t->local->medir();
            } else {
                std::lock_guard<std::mutex> g(mu);
                // Un trabajador atrasado (su máquina no da abasto) cuenta con su última muestra.
                if (!t->vivo || t->cuando == Reloj::time_point{}) continue;
                m = t->ultima;
                if (Reloj::now() - t->cuando > std::chrono::seconds(3)) ++s.trabajadoresAtrasados;
            }
            ++s.trabajadores;
            s.totales.sumar(m.totales);
            for (auto& p : m.participantes) {
                rtts.push_back(p.rttMs);
                s.participantes.push_back(std::move(p));
            }
            if (t->local) continue; // su proceso es este: ya está en «propia»
            auto it = porMaquina.find(m.sistema.maquina);
            if (it == porMaquina.end()) {
                porMaquina[m.sistema.maquina] = m.sistema;
            } else {
                for (const ProcesoVigilado& p : m.sistema.procesos)
                    if (p.nombre == "hinchada") it->second.procesos.push_back(p);
            }
        }
        for (auto& [n, m] : porMaquina) s.maquinas.push_back(std::move(m));
        {
            std::lock_guard<std::mutex> g(mu);
            for (auto& [n, sm] : sondas)
                if (Reloj::now() - sm.second < std::chrono::seconds(5)) s.maquinas.push_back(sm.first);
        }
        s.rttP95 = percentil(rtts, 95);
        std::sort(s.participantes.begin(), s.participantes.end(),
                  [](const MuestraParticipante& a, const MuestraParticipante& b) { return a.identidad < b.identidad; });
        return s;
    }

    /// ¿Se pasó algún límite? Devuelve el motivo o "".
    std::string limite(const std::deque<Instantanea>& ultimas) {
        if (ultimas.size() < 3) return {};
        double cpuLibre = 0, perdida = 0, dec = 0, rec = 0;
        int nCpu = 0;
        for (const Instantanea& s : ultimas) {
            double m = -1;
            for (const MuestraSistema& ms : s.maquinas)
                if (ms.rol != "sonda" && ms.cpuLibrePct() >= 0) m = m < 0 ? ms.cpuLibrePct() : std::min(m, ms.cpuLibrePct());
            if (m >= 0) {
                cpuLibre += m;
                ++nCpu;
            }
            perdida += s.totales.perdidaPct();
            dec += s.totales.fpsDecodificados;
            rec += s.totales.fpsRecibidos;
        }
        const double n = static_cast<double>(ultimas.size());
        const Totales& t = ultimas.back().totales;
        char b[160];
        if (nCpu > 0 && cpuLibre / nCpu < o.limites.cpuLibreMin) {
            std::snprintf(b, sizeof b, "CPU libre del probador %.0f%% < %.0f%%", cpuLibre / nCpu, o.limites.cpuLibreMin);
            return b;
        }
        if (perdida / n > o.limites.perdidaMax) {
            std::snprintf(b, sizeof b, "pérdida %.1f%% > %.1f%%", perdida / n, o.limites.perdidaMax);
            return b;
        }
        if (o.decodificar >= 100 && rec > 0 && dec / rec * 100 < o.limites.decodificadosMin) {
            std::snprintf(b, sizeof b, "decodificados %.0f%% de los recibidos < %.0f%%", dec / rec * 100, o.limites.decodificadosMin);
            return b;
        }
        if (t.objetivo > 0 && 100.0 * static_cast<double>(t.fallidos + t.caidos) / static_cast<double>(t.objetivo) > o.limites.fallidosMax) {
            std::snprintf(b, sizeof b, "fallidos/caídos %lld de %lld", static_cast<long long>(t.fallidos + t.caidos),
                          static_cast<long long>(t.objetivo));
            return b;
        }
        return {};
    }
};

Director::Director(const Opciones& o, const std::string& secreto, Informe& informe)
    : d_(std::make_unique<Impl>(o, secreto, informe)) {}

Director::~Director() {
    d_->parar = true;
    if (d_->escucha >= 0) {
#if defined(_WIN32)
        closesocket(static_cast<SOCKET>(d_->escucha));
#else
        shutdown(static_cast<int>(d_->escucha), SHUT_RDWR);
        ::close(static_cast<int>(d_->escucha));
#endif
    }
    {
        std::lock_guard<std::mutex> g(d_->mu);
        for (auto& t : d_->trabajadores)
            if (t->canal) t->canal->cerrar();
    }
    if (d_->aceptador.joinable()) d_->aceptador.join();
    for (auto& t : d_->lectores) t.join();
    if (d_->promHilo.joinable()) d_->promHilo.join();
}

void Director::ponerIntegrantes(std::vector<json> lista) { d_->integrantes = std::move(lista); }

void Director::agregarLocal(Motor* m, int capacidad) {
    auto t = std::make_shared<Impl::Trabajador>();
    t->nombre = "local";
    t->maquina = nombreHost();
    t->capacidad = capacidad;
    t->local = m;
    std::lock_guard<std::mutex> g(d_->mu);
    d_->trabajadores.push_back(t);
}

int Director::escuchar(int puerto, bool soloLocal) {
    iniciarRed();
    const auto s = static_cast<std::intptr_t>(::socket(AF_INET, SOCK_STREAM, 0));
    if (s < 0) return -1;
    int uno = 1;
    setsockopt(static_cast<int>(s), SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&uno), sizeof uno);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<std::uint16_t>(puerto));
    a.sin_addr.s_addr = htonl(soloLocal ? INADDR_LOOPBACK : INADDR_ANY);
    if (::bind(static_cast<int>(s), reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || ::listen(static_cast<int>(s), 64) != 0) {
        cerrarSocket(s);
        return -1;
    }
    socklen_t l = sizeof a;
    getsockname(static_cast<int>(s), reinterpret_cast<sockaddr*>(&a), &l);
    d_->escucha = s;
    d_->aceptador = std::thread([this] {
        while (!d_->parar) {
            const auto c = static_cast<std::intptr_t>(::accept(static_cast<int>(d_->escucha), nullptr, nullptr));
            if (c < 0) break;
            int nd = 1;
            setsockopt(static_cast<int>(c), IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nd), sizeof nd);
            auto canal = std::make_shared<CanalJson>(c);
            std::lock_guard<std::mutex> g(d_->mu);
            d_->lectores.emplace_back([this, canal] { d_->atender(canal); });
        }
    });
    return ntohs(a.sin_port);
}

bool Director::esperarTrabajadores(int cuantos, double segundos) {
    const auto hasta = Reloj::now() + std::chrono::milliseconds(static_cast<int>(segundos * 1000));
    while (!fin_ && Reloj::now() < hasta) {
        int n = 0;
        {
            std::lock_guard<std::mutex> g(d_->mu);
            for (auto& t : d_->trabajadores)
                if (!t->local && t->vivo) ++n;
        }
        if (n >= cuantos) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return false;
}

int Director::correr() {
    Impl& d = *d_;
    const Opciones& o = d.o;
    if (!o.prometheus.empty()) d.promHilo = std::thread([&d] { d.hiloPrometheus(); });
    std::vector<std::pair<std::string, int>> grupos;
    for (const Grupo& g : o.grupos) grupos.emplace_back(g.nombre, g.cantidad);
    const int total = totalParticipantes(o);
    {
        std::lock_guard<std::mutex> g(d.mu);
        if (d.capacidadLibre() < total)
            d.informe.nota("los trabajadores aguantan " + std::to_string(d.capacidadLibre()) + " y se pidieron " +
                           std::to_string(total) + ": entran los que caben");
    }
    const auto inicio = Reloj::now();
    auto proxima = inicio;
    int soltados = 0;
    std::string fase = o.rampaPaso > 0 ? "rampa" : "entrando";
    Reloj::time_point finEntrada{}, finMedicion{};
    Reloj::time_point proximoEscalon = inicio;
    int topeEscalon = o.rampaPaso > 0 ? 0 : total;
    std::deque<Instantanea> ultimas;
    int limiteEncontrado = -1;
    std::string motivoLimite;
    const auto entrada = std::chrono::microseconds(static_cast<std::int64_t>(std::max(0.0, o.entradaCadaMs) * 1000));
    auto soltarHasta = Reloj::now();

    while (!fin_) {
        const auto ahora = Reloj::now();
        // Rampa: un escalón más cada rampaCadaS (si el anterior no pasó un límite).
        if (fase == "rampa" && ahora >= proximoEscalon && soltados >= topeEscalon) {
            if (topeEscalon > 0) {
                const std::string m = d.limite(ultimas);
                if (!m.empty()) {
                    limiteEncontrado = topeEscalon;
                    motivoLimite = m;
                    d.informe.nota("límite con " + std::to_string(topeEscalon) + " participantes: " + m);
                    fase = "midiendo";
                    finMedicion = ahora + std::chrono::milliseconds(static_cast<int>(o.duracionS * 1000));
                }
            }
            if (fase == "rampa") {
                if (topeEscalon >= total) {
                    d.informe.nota("la rampa llegó al total (" + std::to_string(total) + ") sin pasar los límites");
                    fase = "midiendo";
                    finMedicion = ahora + std::chrono::milliseconds(static_cast<int>(o.duracionS * 1000));
                } else {
                    topeEscalon = std::min(total, topeEscalon + o.rampaPaso);
                    d.informe.nota("escalón: " + std::to_string(topeEscalon) + " participantes");
                    proximoEscalon = ahora + std::chrono::milliseconds(static_cast<int>(o.rampaCadaS * 1000));
                    ultimas.clear();
                }
            }
        }
        // Las entradas, de a una cada `entradaCadaMs`.
        std::vector<Asignado> lote;
        while (soltados < topeEscalon && soltarHasta <= ahora) {
            lote.push_back(d.asignado(soltados++, grupos));
            soltarHasta += entrada;
            if (entrada.count() == 0 && lote.size() >= 50) break;
        }
        if (soltarHasta < ahora) soltarHasta = ahora;
        if (!lote.empty() && !d.repartir(lote)) {
            d.informe.nota("no queda lugar en los trabajadores: entran " + std::to_string(soltados - static_cast<int>(lote.size())));
            soltados -= static_cast<int>(lote.size());
            topeEscalon = soltados;
        }
        if (ahora >= proxima) {
            proxima += std::chrono::seconds(1);
            const double seg = std::chrono::duration<double>(ahora - inicio).count();
            Instantanea s = d.juntar(seg, fase);
            // Entrando: termina cuando están todos (o 30 s después de soltar el último).
            if (fase == "entrando" && soltados >= total) {
                if (finEntrada == Reloj::time_point{}) finEntrada = ahora;
                const auto resueltos = s.totales.conectados + s.totales.fallidos;
                if (resueltos >= soltados || ahora - finEntrada > std::chrono::seconds(30)) {
                    fase = "midiendo";
                    s.fase = fase;
                    finMedicion = ahora + std::chrono::milliseconds(static_cast<int>(o.duracionS * 1000));
                    d.informe.nota("todos adentro: " + std::to_string(s.totales.conectados) + " de " +
                                   std::to_string(s.totales.objetivo) + " conectados; se mide " +
                                   std::to_string(static_cast<int>(o.duracionS)) + " s");
                }
            }
            ultimas.push_back(s);
            while (ultimas.size() > 5) ultimas.pop_front();
            d.informe.muestra(s);
            if (fase == "midiendo" && ahora >= finMedicion) break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    // Salen todos.
    std::vector<std::shared_ptr<Impl::Trabajador>> ts;
    {
        std::lock_guard<std::mutex> g(d.mu);
        ts = d.trabajadores;
        for (auto& t : d.trabajadores) t->vivo = false;
    }
    for (auto& t : ts) {
        if (t->local) t->local->terminar();
        else if (t->canal) t->canal->enviar({{"tipo", "terminar"}});
    }
    json extra = json::object();
    if (limiteEncontrado >= 0) extra["limite"] = {{"participantes", limiteEncontrado}, {"motivo", motivoLimite}};
    d.informe.terminar(extra);
    d.parar = true;
    return fin_ ? 130 : 0;
}

// --- Trabajador y sonda ------------------------------------------------------------------

int trabajar(const Opciones& o, Motor& m, const std::atomic<bool>& fin) {
    auto c = std::make_shared<CanalJson>();
    std::string err;
    if (!c->conectar(o.coordinador, err)) {
        std::fprintf(stderr, "hinchada: %s\n", err.c_str());
        return 2;
    }
    const std::string nombre = o.nombre.empty() ? nombreHost() + "-" + std::to_string(pidPropio()) : o.nombre;
    const int capacidad = o.porProceso > 0 ? o.porProceso :
#if defined(__APPLE__)
                                           150;
#else
                                           500;
#endif
    c->enviar({{"tipo", "hola"}, {"rol", "trabajador"}, {"nombre", nombre}, {"maquina", nombreHost()},
               {"capacidad", capacidad}, {"clave", o.claveCoordinacion}});
    json primero;
    if (!c->recibir(primero) || primero.value("tipo", "") != "opciones") {
        std::fprintf(stderr, "hinchada: el coordinador no mandó las opciones (%s)\n", primero.value("error", "").c_str());
        return 2;
    }
    Opciones mias = o;
    if (!aplicarPerfil(primero["opciones"], mias, err)) {
        std::fprintf(stderr, "hinchada: %s\n", err.c_str());
        return 2;
    }
    mias.porProceso = capacidad;
    if (mias.fabricas <= 0) mias.fabricas = o.fabricas > 0 ? o.fabricas : fabricasAuto(capacidad);
    if (!m.preparar(mias, err)) {
        std::fprintf(stderr, "hinchada: %s\n", err.c_str());
        return 2;
    }
    std::atomic<bool> terminar{false};
    std::thread lector([&] {
        json j;
        while (c->recibir(j)) {
            const std::string t = j.value("tipo", "");
            if (t == "agregar") {
                std::vector<Asignado> as;
                for (const auto& a : j["participantes"]) as.push_back(asignadoDeJson(a));
                m.agregar(as);
            } else if (t == "terminar") {
                break;
            }
        }
        terminar = true;
    });
    auto proxima = Reloj::now();
    while (!terminar && !fin) {
        proxima += std::chrono::seconds(1);
        MuestraTrabajador mt = m.medir();
        mt.trabajador = nombre;
        json j = aJson(mt, mias.detalle);
        j["tipo"] = "muestra";
        if (!c->enviar(j)) break;
        while (!terminar && !fin && Reloj::now() < proxima) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    m.terminar();
    c->cerrar();
    lector.join();
    return 0;
}

int sonda(const Opciones& o, const std::atomic<bool>& fin) {
    CanalJson c;
    std::string err;
    if (!c.conectar(o.coordinador, err)) {
        std::fprintf(stderr, "hinchada: %s\n", err.c_str());
        return 2;
    }
    const std::string nombre = o.nombre.empty() ? nombreHost() : o.nombre;
    c.enviar({{"tipo", "hola"}, {"rol", "sonda"}, {"nombre", nombre}, {"clave", o.claveCoordinacion}});
    Sistema s(o.vigilar, "sonda");
    std::fprintf(stderr, "hinchada sonda: mandando CPU/red/memoria de %s a %s\n", nombre.c_str(), o.coordinador.c_str());
    auto proxima = Reloj::now();
    while (!fin) {
        proxima += std::chrono::seconds(1);
        if (!c.enviar({{"tipo", "sistema"}, {"sistema", aJson(s.medir())}})) break;
        while (!fin && Reloj::now() < proxima) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return 0;
}

} // namespace hinchada
