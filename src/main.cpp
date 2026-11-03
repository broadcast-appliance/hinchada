// ============================================================================
// src/main.cpp — hinchada: una hinchada entera entrando a la sala
//
// Ver Opciones.cpp (ayuda) y README.md.
// ============================================================================
#include "Carga.hpp"
#include "Coordinacion.hpp"
#include "Credenciales.hpp"
#include "Grabado.hpp"
#include "Informe.hpp"
#include "Integrantes.hpp"
#include "Opciones.hpp"
#include "Plataforma.hpp"
#include "Token.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iostream>
#include <random>

#if !defined(_WIN32)
#include <unistd.h>
#endif

using namespace hinchada;

namespace {

std::atomic<bool> g_fin{false};
Director* g_director = nullptr;

void alSenal(int) {
    if (g_fin.exchange(true)) std::_Exit(130); // segundo Ctrl+C: ya
    if (g_director) g_director->pedirFin();
}

std::string carpetaPorDefecto() {
    const std::time_t t = std::time(nullptr);
    char b[64];
    std::strftime(b, sizeof b, "hinchada-%Y%m%d-%H%M%S", std::localtime(&t));
    return b;
}

std::string claveAlAzar() {
    std::random_device rd;
    std::string s;
    for (int i = 0; i < 24; ++i) s += "0123456789abcdef"[rd() % 16];
    return s;
}

int porProcesoDefecto() {
#if defined(__APPLE__)
    return 150; // libwebrtc usa select() en macOS: descriptores < 1024 por proceso
#else
    return 500;
#endif
}

int comandoClave(const Opciones& o) {
    if (o.credencial.empty()) {
        std::fprintf(stderr, "hinchada: falta --credencial NOMBRE\n");
        return 2;
    }
    Credenciales c{std::filesystem::path(carpetaCredenciales(o))};
    if (o.subcomando == "borrar") {
        const bool ok = c.borrar(o.credencial);
        std::fprintf(stderr, ok ? "borrada\n" : "no estaba\n");
        return ok ? 0 : 1;
    }
    if (o.subcomando != "guardar") {
        std::fprintf(stderr, "hinchada clave guardar|borrar --credencial NOMBRE\n");
        return 2;
    }
    std::string valor;
#if defined(_WIN32)
    valor = leerSinEco("Secreto de la API (no se muestra): ");
#else
    if (isatty(0)) {
        valor = leerSinEco("Secreto de la API (no se muestra): ");
    } else {
        std::getline(std::cin, valor);
        while (!valor.empty() && (valor.back() == '\r' || valor.back() == '\n')) valor.pop_back();
    }
#endif
    if (valor.empty()) {
        std::fprintf(stderr, "hinchada: vacío, no se guarda nada\n");
        return 2;
    }
    std::string err;
    if (!c.guardar(o.credencial, valor, &err)) {
        std::fprintf(stderr, "hinchada: %s\n", err.c_str());
        return 1;
    }
    std::fprintf(stderr, "guardado cifrado en %s\n", (c.carpeta() / (o.credencial + ".cred")).string().c_str());
    return 0;
}

int comandoToken(const Opciones& o) {
    Secreto s;
    std::string err;
    if (o.apiKey.empty() || !s.cargar(o, err)) {
        std::fprintf(stderr, "hinchada: %s\n", o.apiKey.empty() ? "falta --api-key" : err.c_str());
        return 2;
    }
    Permisos p;
    p.sala = o.sala;
    const std::string id = o.nombre.empty() ? "hinchada-manual" : o.nombre;
    std::cout << tokenLiveKit(o.apiKey, s.valor(), id, id, p) << "\n";
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    subirLimiteArchivos();
    Opciones o;
    std::string err;
    if (!leerOpciones(argc, argv, o, err)) {
        std::fprintf(stderr, "hinchada: %s\n", err.c_str());
        return 2;
    }
    std::signal(SIGINT, alSenal);
    std::signal(SIGTERM, alSenal);
#if !defined(_WIN32)
    std::signal(SIGPIPE, SIG_IGN);
#endif
    if (o.comando == "ayuda") {
        std::cout << ayuda();
        return 0;
    }
    if (o.comando == "clave") return comandoClave(o);
    if (o.comando == "token") return comandoToken(o);
    if (o.comando == "grabar") {
        if (!grabar(o, err)) {
            std::fprintf(stderr, "hinchada: %s\n", err.c_str());
            return 1;
        }
        return 0;
    }
    if (o.comando == "sonda") {
        if (o.coordinador.empty()) {
            std::fprintf(stderr, "hinchada: falta --coordinador host:puerto\n");
            return 2;
        }
        return sonda(o, g_fin);
    }
    if (o.comando == "trabajar") {
        if (o.coordinador.empty()) {
            std::fprintf(stderr, "hinchada: falta --coordinador host:puerto\n");
            return 2;
        }
        Carga c(true);
        return trabajar(o, c, g_fin);
    }

    // correr / coordinar
    if (o.url.empty()) {
        std::fprintf(stderr, "hinchada: falta --url (p. ej. ws://127.0.0.1:7880)\n");
        return 2;
    }
    Secreto secreto;
    if (o.servidor == "gateway" && o.secretoEnv == "LIVEKIT_API_SECRET") o.secretoEnv = "HINCHADA_PIN";
    if (o.servidor == "livekit" && o.apiKey.empty()) {
        std::fprintf(stderr, "hinchada: falta --api-key\n");
        return 2;
    }
    // Los integrantes no usan un secreto común: cada uno trae su credencial en el archivo.
    std::vector<nlohmann::json> integrantes;
    if (o.servidor == "integrantes") {
        std::ifstream f(o.integrantesArchivo);
        const nlohmann::json j = f ? nlohmann::json::parse(f, nullptr, false) : nlohmann::json();
        if (!f || j.is_discarded()) {
            std::fprintf(stderr, "hinchada: no se pudo leer %s (JSON)\n", o.integrantesArchivo.c_str());
            return 2;
        }
        if (!leerIntegrantes(j, integrantes, err)) {
            std::fprintf(stderr, "hinchada: %s\n", err.c_str());
            return 2;
        }
        if (!err.empty()) std::fprintf(stderr, "hinchada: %s\n", err.c_str());
        // Entran todos los del archivo, o los primeros --participantes.
        int n = static_cast<int>(integrantes.size());
        if (o.pedidos > 0) n = std::min(n, o.pedidos);
        integrantes.resize(static_cast<std::size_t>(n));
        Grupo g = o.grupos.empty() ? Grupo{} : o.grupos.front();
        g.nombre = "integrantes";
        g.cantidad = n;
        g.video = true;
        g.audio = true;
        o.grupos = {g};
        if (o.prefijo == "carga") o.prefijo = "integrante";
        // Con la palabra, el micrófono habla todo el tiempo (la sala abre y cierra el audio).
        if (o.hablan == 0) o.hablan = -1;
    } else if (!secreto.cargar(o, err)) {
        std::fprintf(stderr, "hinchada: %s\n", err.c_str());
        return 2;
    }
    if (o.salida.empty()) o.salida = carpetaPorDefecto();
    // Modo grabado sin el archivo, o con uno que no sirve (otra versión, sin el rótulo de la
    // capa o sin los números pedidos): se graba acá, una vez, antes de repartir en procesos.
    if (o.modo == "grabado" && !asegurarGrabado(o, err)) {
        std::fprintf(stderr, "hinchada: %s\n", err.c_str());
        return 1;
    }
    const int total = totalParticipantes(o);
    const int porProceso = o.porProceso > 0 ? o.porProceso : porProcesoDefecto();
    int procesos = o.comando == "coordinar" ? 0 : (o.procesos > 0 ? o.procesos : (total + porProceso - 1) / porProceso);
    if (o.claveCoordinacion.empty()) o.claveCoordinacion = claveAlAzar();

    Informe informe(o, o.salida);
    Director d(o, secreto.valor(), informe);
    g_director = &d;
    if (!integrantes.empty()) d.ponerIntegrantes(std::move(integrantes));
    std::unique_ptr<Carga> local;
    std::vector<std::uint32_t> hijos;
    std::printf("hinchada: %d participantes contra %s (%s, modo %s) → %s\n", total, o.url.c_str(), o.servidor.c_str(),
                o.modo.c_str(), informe.carpeta().string().c_str());

    if (o.comando == "coordinar" || o.abierto) {
        const int p = d.escuchar(o.puerto, false);
        if (p < 0) {
            std::fprintf(stderr, "hinchada: no se pudo escuchar en el puerto %d\n", o.puerto);
            return 2;
        }
        std::printf("hinchada: escuchando trabajadores y sondas en el puerto %d (HINCHADA_CLAVE=%s)\n", p,
                    std::getenv("HINCHADA_CLAVE") ? "la de la variable" : o.claveCoordinacion.c_str());
    }
    if (o.comando == "coordinar") {
        std::printf("hinchada: esperando %d trabajadores… (hinchada trabajar --coordinador ESTA_IP:%d)\n", o.trabajadores, o.puerto);
        if (!d.esperarTrabajadores(o.trabajadores, 600)) {
            std::fprintf(stderr, "hinchada: no llegaron los trabajadores\n");
            return 1;
        }
    } else if (procesos <= 1) {
        local = std::make_unique<Carga>(false);
        if (o.fabricas <= 0) o.fabricas = Carga::fabricasPara(total);
        if (!local->preparar(o, err)) {
            std::fprintf(stderr, "hinchada: %s\n", err.c_str());
            return 1;
        }
        d.agregarLocal(local.get(), total);
    } else {
        // Varios procesos en esta máquina: el mismo programa como trabajador.
        int puerto = o.abierto ? o.puerto : d.escuchar(0, true);
        if (puerto < 0) {
            std::fprintf(stderr, "hinchada: no se pudo abrir el puerto local de coordinación\n");
            return 1;
        }
        const int cada = (total + procesos - 1) / procesos;
        std::printf("hinchada: %d procesos de hasta %d participantes\n", procesos, cada);
        for (int i = 0; i < procesos; ++i) {
            const auto pid = lanzarHijo({"trabajar", "--coordinador", "127.0.0.1:" + std::to_string(puerto), "--nombre",
                                         "local-" + std::to_string(i + 1), "--por-proceso", std::to_string(cada)},
                                        {{"HINCHADA_CLAVE", o.claveCoordinacion}});
            if (pid) hijos.push_back(pid);
        }
        if (!d.esperarTrabajadores(static_cast<int>(hijos.size()), 30)) std::fprintf(stderr, "hinchada: no arrancaron todos los procesos\n");
    }
    const int r = d.correr();
    if (local) local->terminar();
    for (auto pid : hijos) terminarHijo(pid);
    g_director = nullptr;
    std::printf("hinchada: informe en %s (informe.html, informe.json, muestras.jsonl)\n", informe.carpeta().string().c_str());
    return r;
}
