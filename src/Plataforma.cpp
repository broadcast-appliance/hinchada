// ============================================================================
// src/Plataforma.cpp — ver Plataforma.hpp
// ============================================================================
#include "Plataforma.hpp"

#include <cstdio>
#include <fstream>
#include <iostream>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <windows.h>
#include <io.h>
#else
#include <sys/resource.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#endif

namespace hinchada {

std::filesystem::path rutaPrograma() {
#if defined(_WIN32)
    wchar_t buf[32768];
    const DWORD n = GetModuleFileNameW(nullptr, buf, 32768);
    return std::filesystem::path(std::wstring(buf, n));
#elif defined(__APPLE__)
    char buf[4096];
    std::uint32_t n = sizeof buf;
    if (_NSGetExecutablePath(buf, &n) != 0) return {};
    std::error_code ec;
    auto p = std::filesystem::weakly_canonical(buf, ec);
    return ec ? std::filesystem::path(buf) : p;
#else
    std::error_code ec;
    return std::filesystem::read_symlink("/proc/self/exe", ec);
#endif
}

std::filesystem::path carpetaPrograma() { return rutaPrograma().parent_path(); }

std::string nombreHost() {
    char buf[256] = {0};
#if defined(_WIN32)
    DWORD n = sizeof buf;
    GetComputerNameA(buf, &n);
#else
    gethostname(buf, sizeof buf - 1);
#endif
    std::string s = buf;
    const auto punto = s.find('.');
    if (punto != std::string::npos) s.resize(punto);
    return s.empty() ? "maquina" : s;
}

std::uint32_t pidPropio() {
#if defined(_WIN32)
    return GetCurrentProcessId();
#else
    return static_cast<std::uint32_t>(getpid());
#endif
}

void subirLimiteArchivos() {
#if !defined(_WIN32)
    rlimit r{};
    if (getrlimit(RLIMIT_NOFILE, &r) != 0) return;
    rlim_t quiero = 65536;
    if (r.rlim_max != RLIM_INFINITY && r.rlim_max < quiero) quiero = r.rlim_max;
    if (r.rlim_cur >= quiero) return;
    r.rlim_cur = quiero;
    setrlimit(RLIMIT_NOFILE, &r);
#endif
}

bool escribirArchivo(const std::filesystem::path& ruta, std::string_view datos, bool privado) {
    std::error_code ec;
    if (ruta.has_parent_path()) std::filesystem::create_directories(ruta.parent_path(), ec);
    auto tmp = ruta;
    tmp += ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(datos.data(), static_cast<std::streamsize>(datos.size()));
        f.flush();
        if (!f) return false;
    }
#if !defined(_WIN32)
    if (privado) chmod(tmp.c_str(), 0600);
#else
    (void)privado;
#endif
    std::filesystem::rename(tmp, ruta, ec);
    return !ec;
}

bool agregarArchivo(const std::filesystem::path& ruta, std::string_view datos) {
    std::error_code ec;
    if (ruta.has_parent_path()) std::filesystem::create_directories(ruta.parent_path(), ec);
    std::ofstream f(ruta, std::ios::binary | std::ios::app);
    f.write(datos.data(), static_cast<std::streamsize>(datos.size()));
    return static_cast<bool>(f);
}

bool leerArchivo(const std::filesystem::path& ruta, std::string& out) {
    std::ifstream f(ruta, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

std::string leerSinEco(const std::string& pregunta) {
    std::cerr << pregunta << std::flush;
    std::string linea;
#if defined(_WIN32)
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    DWORD modo = 0;
    const bool consola = GetConsoleMode(h, &modo);
    if (consola) SetConsoleMode(h, modo & ~ENABLE_ECHO_INPUT);
    std::getline(std::cin, linea);
    if (consola) SetConsoleMode(h, modo);
#else
    termios viejo{};
    const bool tty = isatty(STDIN_FILENO) && tcgetattr(STDIN_FILENO, &viejo) == 0;
    if (tty) {
        termios nuevo = viejo;
        nuevo.c_lflag &= ~static_cast<tcflag_t>(ECHO);
        tcsetattr(STDIN_FILENO, TCSANOW, &nuevo);
    }
    std::getline(std::cin, linea);
    if (tty) tcsetattr(STDIN_FILENO, TCSANOW, &viejo);
#endif
    std::cerr << "\n";
    while (!linea.empty() && (linea.back() == '\r' || linea.back() == '\n')) linea.pop_back();
    return linea;
}

} // namespace hinchada
