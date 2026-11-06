// ============================================================================
// src/Opciones.cpp — ver Opciones.hpp
// ============================================================================
#include "Opciones.hpp"

#include <filesystem>

#include "Credenciales.hpp"
#include "Plataforma.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace hinchada {
namespace {

using json = nlohmann::json;

std::string comoTexto(const json& v) {
    if (v.is_string()) return v.get<std::string>();
    if (v.is_boolean()) return v.get<bool>() ? "si" : "no";
    if (v.is_number_integer()) return std::to_string(v.get<long long>());
    if (v.is_number()) {
        std::ostringstream s;
        s << v.get<double>();
        return s.str();
    }
    return v.dump();
}

bool siNo(const std::string& s, bool porDefecto) {
    if (s == "si" || s == "sí" || s == "true" || s == "1" || s == "on") return true;
    if (s == "no" || s == "false" || s == "0" || s == "off") return false;
    return porDefecto;
}

std::vector<std::string> partir(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    for (const char c : s) {
        if (c == sep) {
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

bool terminaEn(const std::string& s, const std::string& fin) {
    return s.size() >= fin.size() && s.compare(s.size() - fin.size(), fin.size(), fin) == 0;
}

/// Lo que define un grupo (de la línea de comandos o de un grupo del perfil).
bool aplicarGrupo(const json& j, Grupo& g, std::string& error) {
    for (const auto& [k, v] : j.items()) {
        if (k.rfind("//", 0) == 0) continue; // comentario
        const std::string s = comoTexto(v);
        if (k == "nombre") g.nombre = s;
        else if (k == "cantidad") g.cantidad = std::max(0, std::atoi(s.c_str()));
        else if (k == "video") {
            if (s == "no" || s == "false") {
                g.video = false;
            } else if (s != "si" && s != "true") {
                g.video = true;
                if (!leerResolucion(s, g.ancho, g.alto, g.fps)) {
                    error = "resolución no válida: " + s;
                    return false;
                }
            }
        } else if (k == "audio") g.audio = siNo(s, true);
        else if (k == "simulcast") g.simulcast = siNo(s, true);
        else if (k == "codec") {
            g.codec = s;
            std::transform(g.codec.begin(), g.codec.end(), g.codec.begin(), ::tolower);
        } else if (k == "suscribir") g.suscribir = s;
        else if (k == "vista") {
            int fps = 0;
            if (s == "auto" || s.empty()) {
                g.vistaAncho = g.vistaAlto = 0;
            } else if (!leerResolucion(s, g.vistaAncho, g.vistaAlto, fps)) {
                error = "vista no válida: " + s;
                return false;
            }
        } else if (k == "calidad") g.calidad = s;
        else if (k != "rol") {
            error = "clave de grupo desconocida: " + k;
            return false;
        }
    }
    if (g.suscribir != "todos" && g.suscribir != "ninguno" &&
        (g.suscribir.empty() || g.suscribir.find_first_not_of("0123456789") != std::string::npos)) {
        error = "suscribir: «todos», «ninguno» o un número";
        return false;
    }
    return true;
}

const std::set<std::string>& clavesDeGrupo() {
    static const std::set<std::string> k = {"participantes", "publicadores", "solo-audio", "video",
                                            "audio",         "simulcast",    "codec",      "suscribir",
                                            "vista",         "calidad"};
    return k;
}

} // namespace

double leerDuracion(const std::string& s) {
    if (s.empty()) return -1;
    char* fin = nullptr;
    const double v = std::strtod(s.c_str(), &fin);
    if (fin == s.c_str() || v < 0) return -1;
    const std::string u(fin);
    if (u.empty() || u == "s") return v;
    if (u == "ms") return v / 1000.0;
    if (u == "m" || u == "min") return v * 60;
    if (u == "h") return v * 3600;
    return -1;
}

bool leerResolucion(const std::string& s, int& ancho, int& alto, int& fps) {
    std::string r = s;
    const std::size_t arroba = r.find('@');
    if (arroba != std::string::npos) {
        fps = std::atoi(r.c_str() + arroba + 1);
        r = r.substr(0, arroba);
    }
    if (!r.empty() && (r.back() == 'p' || r.back() == 'P')) {
        const int h = std::atoi(r.c_str());
        if (h <= 0) return false;
        alto = h;
        ancho = (h * 16 / 9 + 1) & ~1;
        if (arroba == std::string::npos) fps = h >= 720 ? 30 : (h >= 540 ? 25 : 20);
        return true;
    }
    const std::size_t x = r.find_first_of("xX");
    if (x == std::string::npos) return false;
    ancho = std::atoi(r.c_str());
    alto = std::atoi(r.c_str() + x + 1);
    if (arroba == std::string::npos && fps <= 0) fps = 30;
    return ancho > 0 && alto > 0 && fps > 0;
}

int leerCantidad(const std::string& s, int total) {
    if (s.empty()) return 0;
    if (s.back() == '%') return static_cast<int>(std::lround(std::atof(s.c_str()) * total / 100.0));
    return std::max(0, std::atoi(s.c_str()));
}

double leerPorcentaje(const std::string& s) {
    if (s.empty()) return -1;
    char* fin = nullptr;
    const double v = std::strtod(s.c_str(), &fin);
    if (fin == s.c_str() || !std::isfinite(v)) return -1;
    const std::string resto(fin);
    if (!resto.empty() && resto != "%") return -1;
    return v < 0 || v > 100 ? -1 : v;
}

bool leerProporciones(const std::string& s, std::vector<std::pair<std::string, double>>& out, std::string& error) {
    out.clear();
    if (s.empty() || s == "azar" || s == "parejo") return true;
    // Los nombres cortos de la boleta de la central: «si» es afirmativo, «no» negativo.
    static const std::map<std::string, std::string> alias = {
        {"si", "afirmativo"}, {"sí", "afirmativo"}, {"no", "negativo"}, {"abs", "abstencion"}, {"abstención", "abstencion"},
        {"np", "no_participa"}, {"nppv", "no_participa"}};
    double suma = 0;
    for (const std::string& par : partir(s, ',')) {
        const std::size_t dos = par.find(':');
        if (dos == std::string::npos || dos == 0) {
            error = "--voto: «opcion:proporcion,…» (p. ej. afirmativo:60,negativo:30,abstencion:10) o «azar»";
            return false;
        }
        std::string id = par.substr(0, dos);
        std::transform(id.begin(), id.end(), id.begin(), ::tolower);
        if (const auto it = alias.find(id); it != alias.end()) id = it->second;
        char* fin = nullptr;
        const std::string num = par.substr(dos + 1);
        const double v = std::strtod(num.c_str(), &fin);
        if (fin == num.c_str() || *fin != '\0' || !std::isfinite(v) || v < 0) {
            error = "--voto: la proporción de «" + id + "» no es un número positivo";
            return false;
        }
        for (const auto& [k, x] : out)
            if (k == id) {
                error = "--voto: «" + id + "» está dos veces";
                return false;
            }
        out.emplace_back(id, v);
        suma += v;
    }
    if (suma <= 0) {
        error = "--voto: alguna opción tiene que tener proporción mayor que cero";
        return false;
    }
    return true;
}

std::string textoProporciones(const std::vector<std::pair<std::string, double>>& p) {
    if (p.empty()) return "azar";
    std::string s;
    for (const auto& [k, v] : p) {
        std::ostringstream n;
        n << v;
        s += (s.empty() ? "" : ",") + k + ":" + n.str();
    }
    return s;
}

bool aplicarPerfil(const json& j, Opciones& o, std::string& error) {
    if (!j.is_object()) {
        error = "el perfil tiene que ser un objeto JSON";
        return false;
    }
    json grupoCli = json::object();
    for (const auto& [k, v] : j.items()) {
        if (k == "grupos" || k.rfind("//", 0) == 0) continue; // «//»: comentario
        if (clavesDeGrupo().count(k)) {
            grupoCli[k] = v;
            continue;
        }
        const std::string s = comoTexto(v);
        if (k == "comando") o.comando = s;
        else if (k == "servidor") o.servidor = s;
        else if (k == "url") o.url = s;
        else if (k == "sala") o.sala = s;
        else if (k == "api-key") o.apiKey = s;
        else if (k == "secreto-env") o.secretoEnv = s;
        else if (k == "credencial") o.credencial = s;
        else if (k == "credenciales") o.credencialesDir = s;
        else if (k == "camino") o.livekitCamino = s;
        else if (k == "token-env") o.tokenEnv = s;
        else if (k == "ca") o.tls.cacert = s;
        else if (k == "inseguro") o.tls.inseguro = siNo(s, true);
        else if (k == "modo") o.modo = s;
        else if (k == "decodificar") {
            if (s == "todo" || s == "todos") o.decodificar = 100;
            else if (s == "nada" || s == "ninguno") o.decodificar = 0;
            else o.decodificar = std::clamp(std::atof(s.c_str()), 0.0, 100.0);
        } else if (k == "decodificar-audio") o.decodificarAudio = siNo(s, true);
        else if (k == "grabado") o.grabadoArchivo = s;
        else if (k == "clave-cada") o.entradaCadaS = leerDuracion(s);
        else if (k == "clave-max") o.claveMax = std::max(0.0, std::atof(s.c_str()));
        else if (k == "sincronia") o.sincronia = siNo(s, true);
        else if (k == "largo-grabado") o.largoGrabadoS = leerDuracion(s);
        else if (k == "codecs-grabar") {
            o.codecsGrabar.clear();
            for (const auto& e : partir(s, ',')) o.codecsGrabar.push_back(e);
        } else if (k == "numeros") o.numeros = std::max(0, std::atoi(s.c_str()));
        else if (k == "codecs-numeros") {
            o.codecsNumeros.clear();
            for (const auto& e : partir(s, ',')) o.codecsNumeros.push_back(e);
        } else if (k == "hablan") {
            if (s == "todos" || s == "siempre") o.hablan = -1;
            else if (s == "ritmo" || s == "auto") o.hablan = 0;
            else o.hablan = std::max(0, std::atoi(s.c_str()));
        } else if (k == "voz") o.voz = siNo(s, true);
        else if (k == "rotulo-capa") o.rotuloCapa = siNo(s, true);
        else if (k == "video-archivo") o.videoArchivo = s;
        else if (k == "audio-archivo") o.audioArchivo = s;
        else if (k == "prefijo") o.prefijo = s;
        else if (k == "turn") {
            const bool mezcla = s.rfind("mezcla:", 0) == 0;
            if (s != "udp" && s != "tcp" && s != "no" && !s.empty() && !mezcla) {
                error = "--turn: udp, tcp o mezcla:PCT (no «" + s + "»)";
                return false;
            }
            if (mezcla) {
                const int pct = std::atoi(s.c_str() + 7);
                if (pct < 0 || pct > 100) {
                    error = "--turn mezcla:PCT con PCT entre 0 y 100";
                    return false;
                }
            }
            o.turn = s == "no" ? std::string() : s;
        } else if (k == "turn-host") o.turnHost = s;
        else if (k == "durante") o.duracionS = leerDuracion(s);
        else if (k == "entrada-cada") o.entradaCadaMs = leerDuracion(s) * 1000.0;
        else if (k == "rampa") {
            const auto p = partir(s, ',');
            o.rampaPaso = p.empty() ? 0 : std::atoi(p[0].c_str());
            if (p.size() > 1) o.rampaCadaS = leerDuracion(p[1]);
        } else if (k == "limite") {
            for (const std::string& par : partir(s, ',')) {
                const std::size_t ig = par.find('=');
                if (ig == std::string::npos) continue;
                const std::string n = par.substr(0, ig);
                const double val = std::atof(par.c_str() + ig + 1);
                if (n == "cpu") o.limites.cpuLibreMin = val;
                else if (n == "perdida") o.limites.perdidaMax = val;
                else if (n == "decodificados") o.limites.decodificadosMin = val;
                else if (n == "fallidos") o.limites.fallidosMax = val;
            }
        } else if (k == "fabricas") o.fabricas = std::max(0, std::atoi(s.c_str()));
        else if (k == "por-proceso") o.porProceso = std::max(0, std::atoi(s.c_str()));
        else if (k == "procesos") o.procesos = std::max(0, std::atoi(s.c_str()));
        else if (k == "vigilar") {
            if (v.is_array()) {
                for (const auto& e : v) o.vigilar.push_back(comoTexto(e));
            } else {
                for (const auto& e : partir(s, ',')) o.vigilar.push_back(e);
            }
        } else if (k == "prometheus") o.prometheus = s;
        else if (k == "salida") o.salida = s;
        else if (k == "detalle") o.detalle = siNo(s, true);
        else if (k == "mostrar") o.mostrar = std::max(0, std::atoi(s.c_str()));
        else if (k == "silencioso") o.silencioso = siNo(s, true);
        else if (k == "coordinador") o.coordinador = s;
        else if (k == "puerto") o.puerto = std::atoi(s.c_str());
        else if (k == "trabajadores") o.trabajadores = std::max(0, std::atoi(s.c_str()));
        else if (k == "nombre") o.nombre = s;
        else if (k == "abierto") o.abierto = siNo(s, true);
        else if (k == "integrantes") o.integrantesArchivo = s;
        else if (k == "afuera" || k == "piden-palabra" || k == "votan" || k == "reconectan" || k == "pin-errado" ||
                 k == "con-usuario") {
            const double p = leerPorcentaje(s);
            if (p < 0) {
                error = "--" + k + ": un porcentaje entre 0 y 100 (no «" + s + "»)";
                return false;
            }
            (k == "afuera"          ? o.guion.afueraPct
             : k == "piden-palabra" ? o.guion.pidenPalabraPct
             : k == "votan"         ? o.guion.votanPct
             : k == "reconectan"    ? o.guion.reconectanPct
             : k == "pin-errado"    ? o.guion.pinErradoPct
                                    : o.guion.conUsuarioPct) = p;
        } else if (k == "pin-errado-intentos") {
            const int n = std::atoi(s.c_str());
            if (n < 1 || n > 20) {
                error = "--pin-errado-intentos: de 1 a 20";
                return false;
            }
            o.guion.pinErradoIntentos = n;
        } else if (k == "voto") {
            if (!leerProporciones(s, o.guion.voto, error)) return false;
        } else if (k == "programa") o.guion.programa = siNo(s, true);
        else if (k == "fotos") o.guion.fotos = siNo(s, true);
        else {
            error = "opción desconocida: " + k;
            return false;
        }
        if (k == "durante" && o.duracionS < 0) {
            error = "duración no válida: " + s;
            return false;
        }
    }
    if (j.contains("grupos")) {
        if (!j["grupos"].is_array()) {
            error = "«grupos» tiene que ser una lista";
            return false;
        }
        o.grupos.clear();
        for (const auto& gj : j["grupos"]) {
            Grupo g;
            if (!aplicarGrupo(gj, g, error)) return false;
            if (g.nombre.empty()) g.nombre = "grupo" + std::to_string(o.grupos.size() + 1);
            o.grupos.push_back(g);
        }
    }
    if (!grupoCli.empty()) {
        // Atajo: hasta tres grupos (publicadores, solo audio, suscriptores) con lo común.
        const int total = grupoCli.contains("participantes") ? std::atoi(comoTexto(grupoCli["participantes"]).c_str())
                                                             : (o.grupos.empty() ? 2 : totalParticipantes(o));
        if (grupoCli.contains("participantes")) o.pedidos = total;
        json comun = json::object();
        for (const char* k : {"video", "simulcast", "codec", "suscribir", "vista", "calidad"})
            if (grupoCli.contains(k)) comun[k] = grupoCli[k];
        const int pub = grupoCli.contains("publicadores") ? leerCantidad(comoTexto(grupoCli["publicadores"]), total)
                                                          : (grupoCli.contains("solo-audio") ? 0 : total);
        const int sa = grupoCli.contains("solo-audio") ? leerCantidad(comoTexto(grupoCli["solo-audio"]), total) : 0;
        const int sus = std::max(0, total - pub - sa);
        std::vector<Grupo> gs;
        Grupo base;
        if (!aplicarGrupo(comun, base, error)) return false;
        if (grupoCli.contains("audio")) base.audio = siNo(comoTexto(grupoCli["audio"]), true);
        if (pub > 0) {
            Grupo g = base;
            g.nombre = "publicadores";
            g.cantidad = pub;
            gs.push_back(g);
        }
        if (sa > 0) {
            Grupo g = base;
            g.nombre = "solo-audio";
            g.cantidad = sa;
            g.video = false;
            g.audio = true;
            gs.push_back(g);
        }
        if (sus > 0) {
            Grupo g = base;
            g.nombre = "suscriptores";
            g.cantidad = sus;
            g.video = false;
            g.audio = false;
            gs.push_back(g);
        }
        o.grupos = gs;
    }
    return true;
}

bool leerOpciones(int argc, char** argv, Opciones& o, std::string& error) {
    json cli = json::object();
    std::string perfil;
    int i = 1;
    static const std::set<std::string> comandos = {"correr", "coordinar", "trabajar", "sonda", "clave", "token", "grabar", "ayuda"};
    if (i < argc && argv[i][0] != '-') {
        o.comando = argv[i++];
        if (!comandos.count(o.comando)) {
            error = "comando desconocido: " + o.comando + " (hinchada ayuda)";
            return false;
        }
        if (o.comando == "clave" && i < argc && argv[i][0] != '-') o.subcomando = argv[i++];
    }
    static const std::set<std::string> banderas = {"inseguro", "detalle", "silencioso", "abierto"};
    for (; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "-h" || a == "--ayuda" || a == "--help") {
            o.comando = "ayuda";
            return true;
        }
        if (a.rfind("--", 0) != 0) {
            error = "argumento suelto: " + a;
            return false;
        }
        a = a.substr(2);
        std::string valor;
        const std::size_t ig = a.find('=');
        if (ig != std::string::npos) {
            valor = a.substr(ig + 1);
            a = a.substr(0, ig);
        } else if (banderas.count(a)) {
            valor = "si";
        } else if (a == "sin-audio-decodificado") {
            a = "decodificar-audio";
            valor = "no";
        } else if (i + 1 < argc) {
            valor = argv[++i];
        } else {
            error = "falta el valor de --" + a;
            return false;
        }
        if (a == "perfil") {
            perfil = valor;
            continue;
        }
        // --video con un .y4m es el archivo; --audio con un .wav, también.
        if (a == "video" && terminaEn(valor, ".y4m")) a = "video-archivo";
        if (a == "audio" && terminaEn(valor, ".wav")) a = "audio-archivo";
        if (a == "secreto" || a == "api-secret") {
            error = "el secreto no va en la línea de comandos: usá una variable de entorno (--secreto-env) "
                    "o el almacén cifrado (hinchada clave guardar --credencial NOMBRE)";
            return false;
        }
        if (a == "vigilar" && cli.contains("vigilar")) valor = comoTexto(cli["vigilar"]) + "," + valor;
        cli[a] = valor;
    }
    if (!perfil.empty()) {
        std::ifstream f(perfil);
        if (!f) {
            error = "no se pudo abrir el perfil " + perfil;
            return false;
        }
        const json j = json::parse(f, nullptr, false, true);
        if (j.is_discarded()) {
            error = "el perfil no es JSON válido: " + perfil;
            return false;
        }
        if (!aplicarPerfil(j, o, error)) return false;
    }
    if (!aplicarPerfil(cli, o, error)) return false;
    if (o.grupos.empty() && (o.comando == "correr" || o.comando == "coordinar")) {
        Grupo g;
        g.nombre = "publicadores";
        g.cantidad = 2;
        o.grupos.push_back(g);
    }
    if (o.modo != "real" && o.modo != "compartido" && o.modo != "grabado") {
        error = "modo: «real», «compartido» o «grabado»";
        return false;
    }
    // En modo grabado lo que cuesta es decodificar: por defecto un poco, para ver que el
    // retorno llega bien (lo demás se recibe y se cuenta sin decodificar).
    if (o.decodificar < 0) o.decodificar = o.modo == "grabado" ? 5 : 100;
    if (o.entradaCadaS <= 0 || o.largoGrabadoS < o.entradaCadaS) {
        error = "--clave-cada tiene que ser positivo y no más que --largo-grabado";
        return false;
    }
    // El loop: un número entero de cuadros a 15, 20 y 30 cps, PAR (el rebote del patrón
    // sin cuadro repetido) y de paquetes de Opus de 20 ms: un múltiplo de 0,4 s.
    {
        const double k = o.largoGrabadoS / 0.4;
        if (o.largoGrabadoS <= 0 || std::abs(k - std::round(k)) > 1e-6) {
            error = "--largo-grabado tiene que ser un múltiplo de 0,4 s (4s, 4.8s, 6.4s…)";
            return false;
        }
    }
    if (!o.grabadoArchivo.empty()) {
        std::error_code ec;
        const auto abs = std::filesystem::absolute(o.grabadoArchivo, ec); // los trabajadores corren en otra carpeta
        if (!ec) o.grabadoArchivo = abs.string();
    }
    if (o.servidor != "livekit" && o.servidor != "gateway" && o.servidor != "integrantes") {
        error = "servidor: «livekit», «gateway» o «integrantes»";
        return false;
    }
    if (o.servidor == "integrantes" && o.integrantesArchivo.empty() && (o.comando == "correr" || o.comando == "coordinar")) {
        error = "--servidor integrantes necesita --integrantes ARCHIVO.json (las credenciales que da la app)";
        return false;
    }
    if (o.claveCoordinacion.empty())
        if (const char* c = std::getenv("HINCHADA_CLAVE")) o.claveCoordinacion = c;
    return true;
}

json aJson(const Grupo& g) {
    json j = {{"nombre", g.nombre},       {"cantidad", g.cantidad}, {"audio", g.audio}, {"simulcast", g.simulcast},
              {"codec", g.codec},         {"suscribir", g.suscribir}, {"calidad", g.calidad}};
    j["video"] = g.video ? std::to_string(g.ancho) + "x" + std::to_string(g.alto) + "@" + std::to_string(g.fps) : "no";
    j["vista"] = g.vistaAncho > 0 ? std::to_string(g.vistaAncho) + "x" + std::to_string(g.vistaAlto) : "auto";
    return j;
}

json aJson(const Opciones& o) {
    json gs = json::array();
    for (const Grupo& g : o.grupos) gs.push_back(aJson(g));
    char rampa[64];
    std::snprintf(rampa, sizeof rampa, "%d,%gs", o.rampaPaso, o.rampaCadaS);
    char lim[128];
    std::snprintf(lim, sizeof lim, "cpu=%g,perdida=%g,decodificados=%g,fallidos=%g", o.limites.cpuLibreMin,
                  o.limites.perdidaMax, o.limites.decodificadosMin, o.limites.fallidosMax);
    // Sin secretos: solo DE DÓNDE sale el secreto, nunca el valor.
    return {{"servidor", o.servidor},
            {"url", o.url},
            {"sala", o.sala},
            {"api-key", o.apiKey},
            {"secreto-env", o.secretoEnv},
            {"credencial", o.credencial},
            {"camino", o.livekitCamino},
            {"inseguro", o.tls.inseguro},
            {"ca", o.tls.cacert},
            {"token-env", o.tokenEnv},
            {"modo", o.modo},
            {"decodificar", o.decodificar},
            {"decodificar-audio", o.decodificarAudio},
            {"grabado", o.grabadoArchivo},
            {"hablan", o.hablan < 0 ? std::string("todos") : std::to_string(o.hablan)},
            {"voz", o.voz},
            {"rotulo-capa", o.rotuloCapa},
            {"sincronia", o.sincronia},
            {"video-archivo", o.videoArchivo},
            {"audio-archivo", o.audioArchivo},
            {"prefijo", o.prefijo},
            {"turn", o.turn},
            {"turn-host", o.turnHost},
            {"durante", std::to_string(o.duracionS) + "s"},
            {"entrada-cada", std::to_string(o.entradaCadaMs) + "ms"},
            {"rampa", rampa},
            {"limite", lim},
            {"fabricas", o.fabricas},
            {"por-proceso", o.porProceso},
            {"vigilar", o.vigilar},
            {"prometheus", o.prometheus},
            {"detalle", o.detalle},
            // Integrantes: el archivo (con los secretos) NO va: solo de dónde salen.
            {"integrantes", o.integrantesArchivo},
            {"afuera", o.guion.afueraPct},
            {"piden-palabra", o.guion.pidenPalabraPct},
            {"votan", o.guion.votanPct},
            {"voto", textoProporciones(o.guion.voto)},
            {"reconectan", o.guion.reconectanPct},
            {"pin-errado", o.guion.pinErradoPct},
            {"pin-errado-intentos", o.guion.pinErradoIntentos},
            {"con-usuario", o.guion.conUsuarioPct},
            {"programa", o.guion.programa},
            {"fotos", o.guion.fotos},
            {"grupos", gs}};
}

int totalParticipantes(const Opciones& o) {
    int n = 0;
    for (const Grupo& g : o.grupos) n += g.cantidad;
    return n;
}

std::string carpetaCredenciales(const Opciones& o) {
    if (!o.credencialesDir.empty()) return o.credencialesDir;
    return (carpetaPrograma() / "credenciales").string();
}

bool Secreto::cargar(const Opciones& o, std::string& error) {
    if (!o.credencial.empty()) {
        Credenciales cs{std::filesystem::path(carpetaCredenciales(o))};
        if (!cs.leer(o.credencial, v_, &error) || v_.empty()) {
            error += " (hinchada clave guardar --credencial " + o.credencial + ")";
            return false;
        }
        while (!v_.empty() && (v_.back() == '\n' || v_.back() == '\r')) v_.pop_back();
        return true;
    }
    if (const char* e = std::getenv(o.secretoEnv.c_str()); e != nullptr && *e) {
        v_ = e;
        return true;
    }
    error = "falta el secreto de la API: variable de entorno " + o.secretoEnv + " o --credencial NOMBRE";
    return false;
}

Secreto::~Secreto() {
    // Que no quede en la memoria liberada.
    volatile char* p = v_.data();
    for (std::size_t i = 0; i < v_.size(); ++i) p[i] = 0;
}

std::string ayuda() {
    return R"(hinchada — una hinchada entera entrando a la sala: prueba de carga WebRTC (LiveKit y el gateway de BroadcastAppliance)

USO
  hinchada [correr] [opciones]          corre la prueba en esta máquina (y reparte en procesos)
  hinchada coordinar --trabajadores N   reparte entre máquinas: espera N trabajadores
  hinchada trabajar --coordinador H:P   se suma a un coordinador (otra máquina)
  hinchada sonda --coordinador H:P      corre en el SERVIDOR: manda su CPU/red/memoria
  hinchada clave guardar --credencial NOMBRE   guarda el secreto de LiveKit (cifrado; lo lee de la entrada)
  hinchada clave borrar --credencial NOMBRE
  hinchada token --api-key K --sala S --nombre ID   imprime un token (para probar a mano)
  hinchada grabar [--grabado ARCHIVO] [--largo-grabado 4s] [--clave-cada 0.5s] [--clave-max 3]
                  [--codecs-grabar vp8,h264] [--numeros 40] [--codecs-numeros vp8,h264]
                  [--rotulo-capa si|no] [--sincronia si|no]
                                        codifica UNA VEZ las capas para --modo grabado (con el número
                                        de cada invitado sobreimpreso en la tasa principal de cada capa
                                        y la definición de cada capa en el centro). Cada capa es un loop
                                        SIN cuadros clave adentro (una costura que encaja exacta) y,
                                        aparte, claves de entrada cada --clave-cada de fase (para
                                        entrar y para los PLI/FIR); --clave-max acota cada clave a N
                                        cuadros promedio. --largo-grabado: múltiplo de 0,4 s; el audio
                                        dura lo mismo. --sincronia si: destello y pitido por vuelta

SERVIDOR
  --servidor livekit|gateway|integrantes   (livekit)
                               integrantes: los de la asamblea por la sesión remota del gateway
                               (/ws?sesion: link + PIN o usuario + contraseña, la espera hasta que
                               los habilitan, la palabra, el voto); ver INTEGRANTES abajo
  --url ws://host:7880         LiveKit; para el gateway, https://host:puerto
  --sala NOMBRE                (carga)
  --api-key KEY                el secreto: variable LIVEKIT_API_SECRET, --secreto-env VAR o --credencial NOMBRE
  --camino auto|v1|v0          LiveKit: v1 = una sola conexión (SDK 2.x), v0 = dos (auto prueba v1 y cae a v0)
  gateway: --url https://host:puerto; el PIN de la sala en HINCHADA_PIN (o --secreto-env VAR,
           o --credencial NOMBRE); --sala si no es la de la sala por defecto
  --ca cacert.pem | --inseguro TLS: raíces propias, o no verificar (certificado autofirmado)

PARTICIPANTES
  --participantes N            total (2)
  --publicadores N|P%          video+audio (todos)
  --solo-audio N|P%            solo micrófono
                               el resto solo mira (suscriptores)
  --video 720p|360p|WxH@fps|archivo.y4m   (720p)   --audio si|no|archivo.wav
  --simulcast si|no            (si: capas q/h/f como el SDK oficial)
  --codec h264|vp8|vp9|av1     (h264: constrained baseline 42e01f, packetization-mode=1; donde
                               no hay codificador H.264 —Linux, Windows— va vp8)
  --suscribir todos|ninguno|N  a quiénes ve cada uno (todos)
  --vista WxH                  el tamaño que pide de cada video (stream adaptativo; auto = el publicado)
  --calidad 720p|360p          gateway: la que pide el operador
  --hablan ritmo|todos|K       audio: cada uno habla a su ritmo (unos segundos sí, otros no),
                               todos siempre, o de a K por vez en turnos de 6 s (ritmo)
  --voz si|no                  el audio sintético es una voz con frases (si) o un tono continuo
  --rotulo-capa si|no          cada capa del video con su definición en números grandes en el centro
                               («720p», «360p», «180p») y abajo «1280x720 30fps»: en la grilla se ve qué
                               capa llega a cada celda (si). En --modo grabado va adentro del .hgr: si el
                               archivo se grabó de la otra forma, se graba de nuevo solo
  --sincronia si|no            --modo grabado: una vez por vuelta del loop, la marca de abajo a la derecha
                               se pone blanca un cuadro y suena un pitido de 1 kHz y 40 ms en el mismo
                               instante (para medir el desfase de labios en el que recibe). Va adentro
                               del .hgr: si se grabó de la otra forma, se graba de nuevo solo (no)
  --perfil archivo.json        todo lo anterior y grupos con proporciones (ver la documentación)

INTEGRANTES (--servidor integrantes --url https://host:puerto --inseguro)
  --integrantes ARCHIVO.json   las credenciales de cada uno (las arma la app: Asamblea → Conexiones
                               remotas → Prueba de asamblea); entran todos los del archivo (o
                               --participantes N, los primeros N)
  --afuera P%                  dicen estar afuera (solo los integrantes de prueba de la app)   (0)
  --piden-palabra P%           habilitados, piden la palabra en algún momento               (30)
  --votan P%                   votan cuando se abre una votación                            (90)
  --voto azar|afirmativo:60,negativo:30,abstencion:10   cómo votan (azar: parejo)
  --reconectan P%              se les corta la red una vez y vuelven con su aparato         (10)
  --pin-errado P%              prueban primero con el PIN errado                            (0)
  --pin-errado-intentos N      cuántas veces (5: el gateway los bloquea 15 minutos)         (5)
  --con-usuario P%             entran con usuario y contraseña en vez del link              (0)
  --programa si|no             habilitados, reciben el programa como la página              (si)
  --fotos si|no                mandan la foto de su cámara (con su número)                  (si)
  Con la palabra mandan cámara (dos capas, su número en el video) y micrófono como la página;
  todo lo que pasó con cada uno queda en informe.json («integrantes» y «asamblea»).

ESCALA
  --modo real|compartido|grabado
                               real: cada uno codifica (CPU realista); compartido: una codificación por capa;
                               grabado: nadie codifica, cada uno manda en loop lo de «hinchada grabar»
  --grabado ARCHIVO            el de --modo grabado (grabado.hgr al lado del programa; si no está, se graba)
  --decodificar todo|nada|P%   cuánto video recibido se decodifica de verdad (todo; 5% en modo grabado)
  --por-proceso N              participantes por proceso (macOS: 150; libwebrtc usa select() allí)
  --procesos N                 procesos locales (auto)
  --fabricas N                 PeerConnectionFactory por proceso (auto)
  --turn udp|tcp|mezcla:PCT    gateway: entrar por su TURN (GET /api/ice, política relay) como un invitado
                               que viene por pinggy; mezcla:10 = 10 % por TCP y el resto por UDP
  --turn-host HOST             reemplaza el host de las URL del TURN (p. ej. 127.0.0.1)
  --entrada-cada 100ms         separación entre entradas (0 = todos a la vez, en ráfaga)
  --rampa PASO,CADA            p. ej. 10,30s: agrega de a 10 cada 30 s hasta el total o el límite
  --limite cpu=10,perdida=5,decodificados=80,fallidos=5

MEDICIÓN
  --durante 2m                 cuánto (después de que entraron todos)
  --vigilar livekit-server,ba-gateway   procesos de esta máquina a medir
  --prometheus http://host:6789/metrics el /metrics de LiveKit (prometheus_port)
  --salida CARPETA             informe.html, informe.json y muestras.jsonl (./carga-<fecha>)
  --detalle                    cada stream en el JSONL
  --mostrar N                  streams en consola (6)
  --abierto                    correr: aceptar sondas de otras máquinas en --puerto (7890)
)";
}

} // namespace hinchada
