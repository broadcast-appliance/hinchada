// ============================================================================
// src/Grabacion.cpp — ver Grabacion.hpp
// ============================================================================
#include "Grabacion.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <iterator>
#include <cmath>
#include <cstring>
#include <fstream>

namespace hinchada {
namespace {

using json = nlohmann::json;
constexpr char kMagia[8] = {'H', 'I', 'N', 'C', 'H', 'G', 'R', 'B'};
// 3 (2026-11-03): cada capa con su definición rotulada en el centro (RotuloCapa) y
// «rotulo» en el índice. Un archivo de la 2 se graba de nuevo solo (Reproductor::abrir).
// 4 (2026-11-06): el loop sin cuadros clave adentro (costura + P) y las entradas aparte;
// el audio del largo exacto del video; «sincronia» y «clave_max».
constexpr std::uint32_t kVersion = 4;

std::string mayusculas(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

json tabla(const std::vector<CuadroGrabado>& cs) {
    json t = json::array();
    for (const auto& c : cs) t.push_back({c.desde, c.largo, c.clave ? 1 : 0});
    return t;
}

bool leerTabla(const json& t, std::size_t total, std::vector<CuadroGrabado>& out) {
    if (!t.is_array()) return false;
    for (const auto& f : t) {
        if (!f.is_array() || f.size() < 2) return false;
        CuadroGrabado c;
        c.desde = f[0].get<std::uint32_t>();
        c.largo = f[1].get<std::uint32_t>();
        c.clave = f.size() > 2 && f[2].get<int>() != 0;
        if (static_cast<std::size_t>(c.desde) + c.largo > total) return false;
        out.push_back(c);
    }
    return true;
}

void escribirU32(std::ofstream& f, std::uint32_t v) {
    const unsigned char b[4] = {static_cast<unsigned char>(v), static_cast<unsigned char>(v >> 8),
                                static_cast<unsigned char>(v >> 16), static_cast<unsigned char>(v >> 24)};
    f.write(reinterpret_cast<const char*>(b), 4);
}

bool leerU32(std::ifstream& f, std::uint32_t& v) {
    unsigned char b[4];
    if (!f.read(reinterpret_cast<char*>(b), 4)) return false;
    v = b[0] | (b[1] << 8) | (b[2] << 16) | (static_cast<std::uint32_t>(b[3]) << 24);
    return true;
}

} // namespace

int PistaGrabada::entradaEn(std::size_t fase) const {
    if (entradaCada <= 0 || fase % static_cast<std::size_t>(entradaCada) != 0) return -1;
    const std::size_t i = fase / static_cast<std::size_t>(entradaCada);
    return i < entradas.size() ? static_cast<int>(i) : -1;
}

double PistaGrabada::promedioBytes() const {
    if (cuadros.empty()) return 1;
    double bytes = 0;
    for (const auto& c : cuadros) bytes += c.largo;
    return std::max(1.0, bytes / static_cast<double>(cuadros.size()));
}

double PistaGrabada::kbpsReales() const {
    if (cuadros.empty() || fps <= 0) return 0;
    double bytes = 0;
    for (const auto& c : cuadros) bytes += c.largo;
    return bytes * 8 / 1000 / (static_cast<double>(cuadros.size()) / fps);
}

bool Grabacion::guardar(const std::string& ruta, std::string& error) const {
    json j = {{"entrada_cada_s", entradaCadaS}, {"largo_s", largoS},   {"numeros", numeros},
              {"rotulo", rotulo},             {"sincronia", sincronia}, {"clave_max", claveMax}};
    json ps = json::array();
    for (const auto& p : pistas)
        ps.push_back({{"codec", p.codec}, {"sdp", p.sdp}, {"ancho", p.ancho}, {"alto", p.alto}, {"fps", p.fps},
                      {"kbps", p.kbps}, {"numero", p.numero}, {"cuadros", tabla(p.cuadros)},
                      {"entradas", tabla(p.entradas)}, {"entrada_cada", p.entradaCada}, {"qp", p.qp}});
    j["pistas"] = ps;
    j["audio"] = {{"codec", "opus"}, {"ms", audioMs}, {"kbps", audioKbps}, {"paquetes", tabla(audio)}, {"silencio", tabla(silencio)}};
    const std::string indice = j.dump();
    const std::string tmp = ruta + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) {
            error = "no se pudo escribir " + tmp;
            return false;
        }
        f.write(kMagia, sizeof kMagia);
        escribirU32(f, kVersion);
        escribirU32(f, static_cast<std::uint32_t>(indice.size()));
        f.write(indice.data(), static_cast<std::streamsize>(indice.size()));
        f.write(reinterpret_cast<const char*>(datos.data()), static_cast<std::streamsize>(datos.size()));
        if (!f) {
            error = "no se pudo escribir " + tmp;
            return false;
        }
    }
    if (std::rename(tmp.c_str(), ruta.c_str()) != 0) {
        error = "no se pudo renombrar " + tmp;
        return false;
    }
    return true;
}

bool Grabacion::cargar(const std::string& ruta, std::string& error, bool soloIndice) {
    std::ifstream f(ruta, std::ios::binary);
    if (!f) {
        error = "no se pudo abrir " + ruta;
        return false;
    }
    char magia[8];
    std::uint32_t version = 0, largo = 0;
    if (!f.read(magia, 8) || std::memcmp(magia, kMagia, 8) != 0 || !leerU32(f, version) || !leerU32(f, largo)) {
        error = ruta + " no es un archivo de «hinchada grabar»";
        return false;
    }
    if (version != kVersion) {
        error = ruta + ": versión " + std::to_string(version) + " (esta hinchada lee la " + std::to_string(kVersion) +
                "): grabalo de nuevo";
        return false;
    }
    std::string indice(largo, '\0');
    if (!f.read(indice.data(), largo)) {
        error = ruta + ": índice cortado";
        return false;
    }
    std::size_t largoDatos = 0;
    if (soloIndice) {
        // Sin los bytes (cientos de MB): solo cuántos son, para validar las tablas.
        const auto desde = f.tellg();
        f.seekg(0, std::ios::end);
        largoDatos = static_cast<std::size_t>(f.tellg() - desde);
        datos.clear();
    } else {
        datos.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        largoDatos = datos.size();
    }
    const json j = json::parse(indice, nullptr, false);
    if (!j.is_object()) {
        error = ruta + ": índice ilegible";
        return false;
    }
    try {
        entradaCadaS = j.value("entrada_cada_s", 0.5);
        largoS = j.value("largo_s", 4.0);
        sincronia = j.value("sincronia", false);
        claveMax = j.value("clave_max", 0.0);
        numeros = j.value("numeros", 0);
        rotulo = j.value("rotulo", false);
        pistas.clear();
        for (const auto& p : j.at("pistas")) {
            PistaGrabada g;
            g.codec = p.at("codec").get<std::string>();
            if (p.contains("sdp")) g.sdp = p["sdp"].get<std::map<std::string, std::string>>();
            g.ancho = p.at("ancho").get<int>();
            g.alto = p.at("alto").get<int>();
            g.fps = p.at("fps").get<int>();
            g.kbps = p.at("kbps").get<int>();
            g.numero = p.value("numero", -1);
            g.entradaCada = p.value("entrada_cada", 1);
            g.qp = p.value("qp", -1);
            bool claveEnElLoop = false;
            if (leerTabla(p.at("cuadros"), largoDatos, g.cuadros))
                for (const auto& c : g.cuadros) claveEnElLoop = claveEnElLoop || c.clave;
            if (g.cuadros.empty() || claveEnElLoop || g.entradaCada <= 0 ||
                !leerTabla(p.at("entradas"), largoDatos, g.entradas) || g.entradas.empty() || !g.entradas.front().clave) {
                error = ruta + ": la pista " + g.codec + " " + std::to_string(g.alto) + "p no tiene su loop y sus entradas";
                return false;
            }
            pistas.push_back(std::move(g));
        }
        const json& a = j.at("audio");
        audioMs = a.value("ms", 20);
        audioKbps = a.value("kbps", 48);
        audio.clear();
        silencio.clear();
        if (!leerTabla(a.at("paquetes"), largoDatos, audio) ||
            (a.contains("silencio") && !leerTabla(a["silencio"], largoDatos, silencio))) {
            error = ruta + ": tabla de audio rota";
            return false;
        }
    } catch (const std::exception& e) {
        error = ruta + ": índice incompleto (" + e.what() + ")";
        return false;
    }
    return true;
}

const PistaGrabada* Grabacion::elegir(const std::string& codec, int alto, int fps, int topeKbps) const {
    const std::string c = mayusculas(codec);
    const PistaGrabada* mejor = nullptr;
    // Orden: alto más cercano (en escala logarítmica), fps más cercano, y la tasa.
    auto distancia = [&](const PistaGrabada& p) {
        return std::make_pair(std::abs(std::log(static_cast<double>(std::max(1, p.alto)) / std::max(1, alto))),
                              std::abs(p.fps - fps));
    };
    for (const auto& p : pistas) {
        if (mayusculas(p.codec) != c || p.numero >= 0) continue;
        if (!mejor) {
            mejor = &p;
            continue;
        }
        const auto dp = distancia(p), dm = distancia(*mejor);
        if (dp.first < dm.first - 1e-9 || (std::abs(dp.first - dm.first) < 1e-9 && dp.second < dm.second)) mejor = &p;
    }
    if (!mejor) return nullptr;
    // Entre las tasas de esa capa: la más alta que entre en el tope; si ninguna, la más baja.
    const PistaGrabada* elegida = nullptr;
    for (const PistaGrabada* p : tasas(*mejor))
        if (p->kbps <= topeKbps) {
            elegida = p;
            break;
        }
    if (!elegida) elegida = tasas(*mejor).back();
    return elegida;
}

std::vector<const PistaGrabada*> Grabacion::tasas(const PistaGrabada& p) const {
    std::vector<const PistaGrabada*> r;
    for (const auto& q : pistas)
        if (q.numero < 0 && mayusculas(q.codec) == mayusculas(p.codec) && q.ancho == p.ancho && q.alto == p.alto &&
            q.fps == p.fps)
            r.push_back(&q);
    std::sort(r.begin(), r.end(), [](const PistaGrabada* a, const PistaGrabada* b) { return a->kbps > b->kbps; });
    return r;
}

const PistaGrabada* Grabacion::numerada(const PistaGrabada& comun, int numero) const {
    if (numero < 0) return nullptr;
    for (const auto& q : pistas)
        if (q.numero == numero && q.codec == comun.codec && q.ancho == comun.ancho && q.alto == comun.alto &&
            q.fps == comun.fps && q.kbps == comun.kbps && q.cuadros.size() == comun.cuadros.size())
            return &q;
    return nullptr;
}

std::vector<std::string> Grabacion::codecs() const {
    std::vector<std::string> r;
    for (const auto& p : pistas)
        if (std::find(r.begin(), r.end(), p.codec) == r.end()) r.push_back(p.codec);
    return r;
}

std::vector<CapaAGrabar> capasPorDefecto() {
    return {
        {1280, 720, 30, {1700, 1500, 1200, 800, 500}, 2}, // LiveKit f (1700); gateway alta (1500)
        {640, 360, 30, {500, 350, 250}, 1},               // gateway alta con tope de 360p
        {640, 360, 20, {450, 300, 200}, 1},               // LiveKit h
        {320, 180, 20, {160, 120, 80}, 1},                // LiveKit q
        {320, 180, 15, {250, 150, 110, 80}, 2},           // gateway baja (150); alta con tope de 180p (250)
    };
}

} // namespace hinchada
