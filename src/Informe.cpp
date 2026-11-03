// ============================================================================
// src/Informe.cpp — ver Informe.hpp
// ============================================================================
#include "Informe.hpp"

#include "Integrantes.hpp"
#include "Plataforma.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <set>
#include <sstream>

namespace hinchada {
namespace {

using json = nlohmann::json;

std::string fmt(const char* f, double v) {
    char b[64];
    std::snprintf(b, sizeof b, f, v);
    return b;
}

std::string mbps(double kbps) { return fmt(kbps >= 100000 ? "%.0f" : "%.1f", kbps / 1000.0); }

std::string escapar(const std::string& s) {
    std::string o;
    for (const char c : s) {
        if (c == '<') o += "&lt;";
        else if (c == '>') o += "&gt;";
        else if (c == '&') o += "&amp;";
        else if (c == '"') o += "&quot;";
        else o += c;
    }
    return o;
}

/// «H264 42e01f pm1 ×40, VP8 ×2» (o «-»).
std::string listaCodecs(const std::map<std::string, std::int64_t>& m) {
    std::string s;
    for (const auto& [k, v] : m) s += (s.empty() ? "" : ", ") + k + " ×" + std::to_string(v);
    return s.empty() ? "-" : s;
}

double redondo(double v, int dec = 2) {
    if (!std::isfinite(v)) return -1;
    const double f = std::pow(10.0, dec);
    return std::round(v * f) / f;
}

} // namespace

Informe::Informe(const Opciones& o, std::filesystem::path carpeta) : o_(o), carpeta_(std::move(carpeta)) {
    std::error_code ec;
    std::filesystem::create_directories(carpeta_, ec);
    inicio_ = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string Informe::consola(const Instantanea& s, int mostrar) {
    const Totales& t = s.totales;
    std::ostringstream o;
    char b[512];
    std::snprintf(b, sizeof b, "[%5.0fs %-9s] conectados %lld/%lld", s.segundo, s.fase.c_str(),
                  static_cast<long long>(t.conectados), static_cast<long long>(t.objetivo));
    o << b;
    if (t.conectando > 0) o << " (" << t.conectando << " entrando)";
    if (t.caidos > 0) o << " caídos " << t.caidos;
    if (t.fallidos > 0) o << " fallidos " << t.fallidos;
    if (t.reconexiones > 0) o << " reconex " << t.reconexiones;
    if (t.sinRespuesta > 0) o << " [" << t.sinRespuesta << " sin muestra a tiempo: probador saturado]";
    if (s.trabajadores > 1) o << "  [" << s.trabajadores << " trabajadores]";
    if (s.trabajadoresAtrasados > 0) o << "  [" << s.trabajadoresAtrasados << " atrasados: su máquina no da abasto]";
    o << "\n";
    {
        // Los integrantes de la asamblea: lo que pasa con la sesión (no solo la red).
        std::vector<json> fichas;
        for (const MuestraParticipante& p : s.participantes)
            if (p.integrante.is_object()) fichas.push_back(p.integrante);
        if (!fichas.empty()) o << "   " << lineaIntegrantes(resumenIntegrantes(fichas)) << "\n";
    }
    std::snprintf(b, sizeof b, "   red WebRTC  ↑ %s Mbps (video %s, audio %s)  ↓ %s Mbps (video %s, audio %s)  señal ↑%.0f ↓%.0f kbps\n",
                  mbps(t.subidaKbps).c_str(), mbps(t.videoSubidaKbps).c_str(), mbps(t.audioSubidaKbps).c_str(),
                  mbps(t.bajadaKbps).c_str(), mbps(t.videoBajadaKbps).c_str(), mbps(t.audioBajadaKbps).c_str(),
                  t.senalSalidaKbps, t.senalEntradaKbps);
    o << b;
    std::snprintf(b, sizeof b, "   calidad     pérdida %.2f%%  RTT medio %s ms (p95 %s, máx %.0f)  jitter %s ms\n", t.perdidaPct(),
                  t.rttMedio() >= 0 ? fmt("%.0f", t.rttMedio()).c_str() : "-",
                  s.rttP95 >= 0 ? fmt("%.0f", s.rttP95).c_str() : "-", t.rttMax,
                  t.jitterMedio() >= 0 ? fmt("%.1f", t.jitterMedio()).c_str() : "-");
    o << b;
    std::snprintf(b, sizeof b,
                  "   video       capas activas q %lld/%lld h %lld/%lld f %lld/%lld  (q %s h %s f %s Mbps)  fps env %.0f rec %.0f dec %.0f  congel %lld  dynacast %lld\n",
                  static_cast<long long>(t.capas[0]), static_cast<long long>(t.capasTotal[0]),
                  static_cast<long long>(t.capas[1]), static_cast<long long>(t.capasTotal[1]),
                  static_cast<long long>(t.capas[2]), static_cast<long long>(t.capasTotal[2]),
                  mbps(t.capasKbps[0]).c_str(), mbps(t.capasKbps[1]).c_str(), mbps(t.capasKbps[2]).c_str(), t.fpsEnviados,
                  t.fpsRecibidos, t.fpsDecodificados, static_cast<long long>(t.congelamientos),
                  static_cast<long long>(t.dynacast));
    o << b;
    if (t.saltosClave + t.cambiosTasa > 0 || t.ritmoP50Ms >= 0) {
        o << "               grabado: saltos a cuadro clave " << t.saltosClave << ", cambios de tasa " << t.cambiosTasa;
        if (t.ritmoP50Ms >= 0)
            o << "; ritmo (desvío del período) p50 " << fmt("%.0f", t.ritmoP50Ms) << " p95 " << fmt("%.0f", t.ritmoP95Ms)
              << " máx " << fmt("%.0f", t.ritmoMaxMs) << " ms";
        o << "\n";
    }
    if (!t.codecsSubida.empty() || !t.codecsBajada.empty())
        o << "               códec ↑ " << listaCodecs(t.codecsSubida) << "  ↓ " << listaCodecs(t.codecsBajada) << "\n";
    if (t.limitadosCpu + t.limitadosRed > 0)
        o << "               capas limitadas por CPU " << t.limitadosCpu << ", por red " << t.limitadosRed << "\n";
    std::snprintf(b, sizeof b, "   audio       %lld enviados, %lld recibidos  nivel %s dBFS  ocultamiento %.2f%%  cortados %lld\n",
                  static_cast<long long>(t.audioSalidas), static_cast<long long>(t.audioEntradas),
                  t.nivelN > 0 ? fmt("%.1f", t.nivelMedio()).c_str() : "-", t.ocultamientoMedio(),
                  static_cast<long long>(t.entradasCortadas));
    o << b;
    for (const MuestraSistema& m : s.maquinas) {
        std::snprintf(b, sizeof b, "   %-11s %s: CPU libre %s%% (%d núcleos)  RAM %s/%s GB  red ↑ %s ↓ %s Mbps",
                      m.rol.c_str(), m.maquina.c_str(), m.cpuLibrePct() >= 0 ? fmt("%.0f", m.cpuLibrePct()).c_str() : "-",
                      m.nucleos, m.ramUsadaMb >= 0 ? fmt("%.1f", m.ramUsadaMb / 1024).c_str() : "-",
                      m.ramTotalMb >= 0 ? fmt("%.0f", m.ramTotalMb / 1024).c_str() : "-",
                      m.redSalidaMbps >= 0 ? fmt("%.1f", m.redSalidaMbps).c_str() : "-",
                      m.redEntradaMbps >= 0 ? fmt("%.1f", m.redEntradaMbps).c_str() : "-");
        o << b << "\n";
        std::string procs;
        for (const ProcesoVigilado& p : m.procesos) {
            if (p.rssMb < 0 && p.nucleos < 0) continue;
            procs += "  " + p.nombre + (p.pid ? "(" + std::to_string(p.pid) + ")" : "") + " " +
                     (p.nucleos >= 0 ? fmt("%.2f", p.nucleos) : std::string("-")) + " núcl " +
                     (p.rssMb >= 0 ? fmt("%.0f", p.rssMb) : std::string("-")) + " MB";
        }
        if (!procs.empty()) o << "              " << procs << "\n";
        std::string ifs;
        for (std::size_t i = 0; i < m.interfaces.size() && i < 3; ++i)
            ifs += "  " + m.interfaces[i].nombre + " ↑" + fmt("%.1f", m.interfaces[i].salidaMbps) + " ↓" +
                   fmt("%.1f", m.interfaces[i].entradaMbps);
        if (!ifs.empty()) o << "               interfaces" << ifs << " Mbps\n";
    }
    if (!s.servidor.empty()) {
        o << "   servidor   ";
        for (const auto& [k, v] : s.servidor) o << " " << k << "=" << fmt(std::fabs(v) >= 100 ? "%.0f" : "%.2f", v);
        o << "\n";
    }
    int n = 0;
    for (const MuestraParticipante& p : s.participantes) {
        if (n >= mostrar) break;
        if (p.salidas.empty() && p.entradas.empty()) continue;
        ++n;
        std::ostringstream l;
        l << "   " << p.identidad << " [" << p.estado << "] ↑" << mbps(p.subidaKbps) << " ↓" << mbps(p.bajadaKbps) << " Mbps";
        if (p.rttMs >= 0) l << " rtt " << fmt("%.0f", p.rttMs);
        for (const StreamSalida& so : p.salidas) {
            if (so.tipo == "audio") {
                l << "  a:" << fmt("%.0f", so.kbps) << "k";
                continue;
            }
            l << "  " << (so.rid.empty() ? "v" : so.rid) << (so.activo ? ":" : "(pausa):") << fmt("%.0f", so.kbps) << "k/"
              << fmt("%.0f", so.fps) << "fps";
            if (so.ancho > 0) l << "/" << so.alto << "p";
        }
        int videos = 0, audios = 0;
        double decod = 0, kb = 0;
        for (const StreamEntrada& e : p.entradas) {
            (e.tipo == "video" ? videos : audios)++;
            decod += e.fpsDecodificados;
            kb += e.kbps;
        }
        if (videos + audios > 0)
            l << "  recibe " << videos << "v/" << audios << "a " << fmt("%.0f", kb) << "k dec " << fmt("%.0f", decod) << "fps";
        if (!p.error.empty()) l << "  ! " << p.error;
        o << l.str() << "\n";
    }
    return o.str();
}

void Informe::muestra(const Instantanea& s) {
    if (!o_.silencioso) std::cout << consola(s, o_.mostrar) << std::flush;
    // JSONL: una línea por segundo, con todo lo sumado y cada participante.
    json ps = json::array();
    for (const auto& p : s.participantes) ps.push_back(aJson(p, o_.detalle));
    json maq = json::array();
    for (const auto& m : s.maquinas) maq.push_back(aJson(m));
    json linea = {{"t", s.t},          {"s", redondo(s.segundo, 1)}, {"fase", s.fase},
                  {"totales", aJson(s.totales)}, {"maquinas", maq},  {"servidor", s.servidor},
                  {"rttP95", s.rttP95}, {"participantes", ps}};
    for (const MuestraParticipante& pa : s.participantes) {
        if (pa.integrante.is_object()) integrantes_[pa.identidad] = pa.integrante; // la última ficha de cada uno
        if (pa.codecSubida.empty() && pa.codecBajada.empty()) continue;
        auto& c = codecs_[pa.identidad];
        if (!pa.codecSubida.empty()) c.first = pa.codecSubida;
        if (!pa.codecBajada.empty()) c.second = pa.codecBajada;
    }
    agregarArchivo(carpeta_ / "muestras.jsonl", linea.dump() + "\n");

    Punto p;
    p.s = s.segundo;
    p.fase = s.fase;
    p.tot = s.totales;
    p.servidor = s.servidor;
    p.rttP95 = s.rttP95;
    double entrada = 0, salida = 0;
    bool hayRed = false;
    for (const MuestraSistema& m : s.maquinas) {
        if (m.rol == "sonda") {
            p.cpuServidor = m.cpuPct;
        } else {
            if (m.cpuLibrePct() >= 0) p.cpuLibre = p.cpuLibre < 0 ? m.cpuLibrePct() : std::min(p.cpuLibre, m.cpuLibrePct());
            if (m.redEntradaMbps >= 0) {
                hayRed = true;
                entrada += m.redEntradaMbps;
                salida += m.redSalidaMbps;
            }
        }
        for (const ProcesoVigilado& pr : m.procesos) {
            if (pr.nombre == "hinchada") {
                if (pr.nucleos > 0) p.nucleosProbador += pr.nucleos;
                if (pr.rssMb > 0) p.rssProbador += pr.rssMb;
            } else if (pr.nombre != "sonda") {
                if (pr.nucleos >= 0) p.procesos[pr.nombre] += pr.nucleos;
                if (pr.rssMb >= 0) p.memoria[pr.nombre] += pr.rssMb;
            }
        }
    }
    if (hayRed) {
        p.redEntrada = entrada;
        p.redSalida = salida;
    }
    puntos_.push_back(std::move(p));
}

void Informe::nota(const std::string& texto) {
    const double s = puntos_.empty() ? 0 : puntos_.back().s;
    notas_.emplace_back(s, texto);
    if (!o_.silencioso) std::cout << "   >>> " << texto << "\n" << std::flush;
}

json Informe::resumen() const {
    std::vector<const Punto*> sel;
    for (const Punto& p : puntos_)
        if (p.fase == "midiendo") sel.push_back(&p);
    if (sel.empty())
        for (const Punto& p : puntos_) sel.push_back(&p);
    json r = json::object();
    if (sel.empty()) return r;
    const auto prom = [&](auto f) {
        double s = 0;
        int n = 0;
        for (const Punto* p : sel) {
            const double v = f(*p);
            if (v >= 0 && std::isfinite(v)) {
                s += v;
                ++n;
            }
        }
        return n > 0 ? redondo(s / n) : -1.0;
    };
    const auto maximo = [&](auto f) {
        double m = -1;
        for (const Punto* p : sel) m = std::max(m, f(*p));
        return redondo(m);
    };
    const auto minimo = [&](auto f) {
        double m = -1;
        for (const Punto* p : sel) {
            const double v = f(*p);
            if (v >= 0) m = m < 0 ? v : std::min(m, v);
        }
        return redondo(m);
    };
    std::vector<double> rtts;
    for (const Punto* p : sel) rtts.push_back(p->tot.rttMedio());
    r["segundos"] = sel.size();
    r["participantesObjetivo"] = sel.back()->tot.objetivo;
    r["conectadosMedio"] = prom([](const Punto& p) { return static_cast<double>(p.tot.conectados); });
    r["conectadosMin"] = minimo([](const Punto& p) { return static_cast<double>(p.tot.conectados); });
    r["subidaMbps"] = prom([](const Punto& p) { return p.tot.subidaKbps / 1000; });
    r["bajadaMbps"] = prom([](const Punto& p) { return p.tot.bajadaKbps / 1000; });
    r["subidaMbpsMax"] = maximo([](const Punto& p) { return p.tot.subidaKbps / 1000; });
    r["bajadaMbpsMax"] = maximo([](const Punto& p) { return p.tot.bajadaKbps / 1000; });
    r["perdidaPct"] = prom([](const Punto& p) { return p.tot.perdidaPct(); });
    r["rttMs"] = prom([](const Punto& p) { return p.tot.rttMedio(); });
    r["rttP95Ms"] = redondo(percentil(rtts, 95));
    r["jitterMs"] = prom([](const Punto& p) { return p.tot.jitterMedio(); });
    r["fpsEnviados"] = prom([](const Punto& p) { return p.tot.fpsEnviados; });
    r["fpsRecibidos"] = prom([](const Punto& p) { return p.tot.fpsRecibidos; });
    r["fpsDecodificados"] = prom([](const Punto& p) { return p.tot.fpsDecodificados; });
    r["congelamientos"] = [&] {
        std::int64_t c = 0;
        for (const Punto* p : sel) c += p->tot.congelamientos;
        return c;
    }();
    r["capasActivas"] = {prom([](const Punto& p) { return static_cast<double>(p.tot.capas[0]); }),
                         prom([](const Punto& p) { return static_cast<double>(p.tot.capas[1]); }),
                         prom([](const Punto& p) { return static_cast<double>(p.tot.capas[2]); })};
    {
        double s = 0;
        int n = 0;
        for (const Punto* p : sel)
            if (p->tot.nivelN > 0) {
                s += p->tot.nivelMedio();
                ++n;
            }
        r["audioNivelDb"] = n > 0 ? json(redondo(s / n)) : json(nullptr);
    }
    r["audioOcultamientoPct"] = prom([](const Punto& p) { return p.tot.ocultamientoMedio(); });
    r["cpuLibrePct"] = prom([](const Punto& p) { return p.cpuLibre; });
    r["cpuLibreMinPct"] = minimo([](const Punto& p) { return p.cpuLibre; });
    r["nucleosProbador"] = prom([](const Punto& p) { return p.nucleosProbador; });
    r["memoriaProbadorMb"] = maximo([](const Punto& p) { return p.rssProbador; });
    r["cpuServidorPct"] = prom([](const Punto& p) { return p.cpuServidor; });
    json procs = json::object();
    std::set<std::string> nombres;
    for (const Punto* p : sel)
        for (const auto& [k, v] : p->procesos) nombres.insert(k);
    for (const std::string& n : nombres) {
        procs[n] = {{"nucleos", prom([&](const Punto& p) { const auto it = p.procesos.find(n); return it == p.procesos.end() ? -1.0 : it->second; })},
                    {"nucleosMax", maximo([&](const Punto& p) { const auto it = p.procesos.find(n); return it == p.procesos.end() ? -1.0 : it->second; })},
                    {"memoriaMbMax", maximo([&](const Punto& p) { const auto it = p.memoria.find(n); return it == p.memoria.end() ? -1.0 : it->second; })}};
    }
    r["procesos"] = procs;
    r["unionMs"] = [&] {
        const Totales& t = sel.back()->tot;
        return t.unionN > 0 ? redondo(t.unionMsSuma / static_cast<double>(t.unionN)) : -1.0;
    }();
    r["dynacast"] = [&] {
        std::int64_t c = 0;
        for (const Punto& p : puntos_) c += p.tot.dynacast;
        return c;
    }();
    r["saltosClave"] = [&] {
        std::int64_t c = 0;
        for (const Punto& p : puntos_) c += p.tot.saltosClave;
        return c;
    }();
    r["ritmoP95MsMax"] = [&] {
        double m = -1;
        for (const Punto& p : puntos_) m = std::max(m, p.tot.ritmoP95Ms);
        return m;
    }();
    r["ritmoMaxMs"] = [&] {
        double m = -1;
        for (const Punto& p : puntos_) m = std::max(m, p.tot.ritmoMaxMs);
        return m;
    }();
    r["cambiosTasa"] = [&] {
        std::int64_t c = 0;
        for (const Punto& p : puntos_) c += p.tot.cambiosTasa;
        return c;
    }();
    // Los códecs de video en el último segundo medido: cuántos participantes en cada uno.
    r["codecsSubida"] = sel.back()->tot.codecsSubida;
    r["codecsBajada"] = sel.back()->tot.codecsBajada;
    return r;
}

json Informe::codecs() const {
    std::set<std::string> pedidos;
    for (const Grupo& g : o_.grupos)
        if (g.video) pedidos.insert(g.codec);
    std::map<std::string, std::int64_t> subida, bajada;
    json por = json::object();
    for (const auto& [id, c] : codecs_) {
        if (!c.first.empty()) ++subida[c.first];
        if (!c.second.empty()) ++bajada[c.second];
        por[id] = {{"subida", c.first}, {"bajada", c.second}};
    }
    return {{"pedido", std::vector<std::string>(pedidos.begin(), pedidos.end())},
            {"subida", subida},
            {"bajada", bajada},
            {"porParticipante", por}};
}

// --- HTML ----------------------------------------------------------------------------

namespace {

struct Serie {
    std::string nombre;
    int color = 0;
    std::vector<std::pair<double, double>> v;
};

std::string grafico(const std::string& titulo, const std::string& unidad, const std::vector<Serie>& series,
                    double xmax, double desde, double hasta) {
    double ymax = 0;
    bool hay = false;
    for (const Serie& s : series)
        for (const auto& [x, y] : s.v)
            if (y >= 0 && std::isfinite(y)) {
                ymax = std::max(ymax, y);
                hay = true;
            }
    if (!hay) return {};
    if (ymax <= 0) ymax = 1;
    // Escala «linda»: 1, 2 o 5 por potencia de diez.
    const double paso = std::pow(10.0, std::floor(std::log10(ymax / 4)));
    double tope = ymax;
    for (const double m : {1.0, 2.0, 5.0, 10.0})
        if (std::ceil(ymax / (paso * m)) <= 4) {
            tope = 4 * paso * m; // cuatro divisiones redondas
            break;
        }
    const double W = 720, H = 220, L = 52, R = 12, T = 12, B = 26;
    const auto X = [&](double x) { return L + (xmax > 0 ? x / xmax : 0) * (W - L - R); };
    const auto Y = [&](double y) { return T + (1 - y / tope) * (H - T - B); };
    std::ostringstream o;
    o << "<figure><figcaption>" << escapar(titulo) << " <span class=u>" << escapar(unidad) << "</span></figcaption>";
    o << "<svg viewBox='0 0 " << W << " " << H << "' role=img aria-label='" << escapar(titulo) << "'>";
    if (hasta > desde)
        o << "<rect class=fase x=" << fmt("%.1f", X(desde)) << " y=" << T << " width=" << fmt("%.1f", X(hasta) - X(desde))
          << " height=" << (H - T - B) << " />";
    for (int i = 0; i <= 4; ++i) {
        const double y = tope * i / 4;
        o << "<line class=g x1=" << L << " x2=" << (W - R) << " y1=" << fmt("%.1f", Y(y)) << " y2=" << fmt("%.1f", Y(y)) << " />";
        o << "<text class=e x=" << (L - 6) << " y=" << fmt("%.1f", Y(y) + 4) << " text-anchor=end>"
          << fmt(tope >= 10 ? "%.0f" : "%.2g", y) << "</text>";
    }
    for (int i = 0; i <= 6; ++i) {
        const double x = xmax * i / 6;
        o << "<text class=e x=" << fmt("%.1f", X(x)) << " y=" << (H - 8) << " text-anchor=middle>" << fmt("%.0f", x)
          << "s</text>";
    }
    for (const Serie& s : series) {
        std::string d;
        bool abierto = false;
        for (const auto& [x, y] : s.v) {
            if (y < 0 || !std::isfinite(y)) {
                abierto = false;
                continue;
            }
            d += (abierto ? "L" : "M") + fmt("%.1f", X(x)) + " " + fmt("%.1f", Y(y));
            abierto = true;
        }
        if (!d.empty()) o << "<path class='s c" << s.color << "' d='" << d << "'/>";
    }
    o << "</svg><div class=ley>";
    for (const Serie& s : series)
        o << "<span><i class='c" << s.color << "'></i>" << escapar(s.nombre) << "</span>";
    o << "</div></figure>";
    return o.str();
}

} // namespace

std::string Informe::html() const {
    const json r = resumen();
    double xmax = puntos_.empty() ? 1 : std::max(1.0, puntos_.back().s);
    double desde = -1, hasta = -1;
    for (const Punto& p : puntos_)
        if (p.fase == "midiendo") {
            if (desde < 0) desde = p.s;
            hasta = p.s;
        }
    const auto serie = [&](const std::string& n, int c, auto f) {
        Serie s{n, c, {}};
        for (const Punto& p : puntos_) s.v.emplace_back(p.s, f(p));
        return s;
    };
    std::ostringstream o;
    o << R"(<!doctype html><html lang=es><head><meta charset=utf-8><meta name=viewport content="width=device-width,initial-scale=1">
<title>hinchada: informe</title><style>
:root{--fondo:#fff;--texto:#1f2328;--suave:#656d76;--linea:#d0d7de;--fase:#f6f8fa;--c0:#2563eb;--c1:#dc2626;--c2:#16a34a;--c3:#d97706;--c4:#7c3aed;--c5:#0891b2}
@media (prefers-color-scheme:dark){:root{--fondo:#0d1117;--texto:#e6edf3;--suave:#8d96a0;--linea:#30363d;--fase:#161b22;--c0:#60a5fa;--c1:#f87171;--c2:#4ade80;--c3:#fbbf24;--c4:#a78bfa;--c5:#22d3ee}}
body{background:var(--fondo);color:var(--texto);font:15px/1.45 system-ui,-apple-system,Segoe UI,sans-serif;margin:0;padding:16px;max-width:1100px;margin:auto}
h1{font-size:22px;margin:8px 0}h2{font-size:17px;margin:24px 0 8px}.u,.e,small{color:var(--suave)}.e{font-size:11px;fill:var(--suave)}
table{border-collapse:collapse;font-variant-numeric:tabular-nums}td,th{padding:3px 10px;border-bottom:1px solid var(--linea);text-align:left}td.n{text-align:right}
figure{margin:12px 0 22px}figcaption{font-weight:600;margin-bottom:4px}svg{width:100%;height:auto;display:block}
.g{stroke:var(--linea);stroke-width:1}.fase{fill:var(--fase)}.s{fill:none;stroke-width:2}
.ley{display:flex;flex-wrap:wrap;gap:12px;font-size:13px;color:var(--suave)}.ley i{display:inline-block;width:12px;height:3px;margin-right:5px;vertical-align:middle}
.c0{stroke:var(--c0);background:var(--c0)}.c1{stroke:var(--c1);background:var(--c1)}.c2{stroke:var(--c2);background:var(--c2)}.c3{stroke:var(--c3);background:var(--c3)}.c4{stroke:var(--c4);background:var(--c4)}.c5{stroke:var(--c5);background:var(--c5)}
.grilla{display:grid;grid-template-columns:repeat(auto-fit,minmax(150px,1fr));gap:10px}.dato{border:1px solid var(--linea);border-radius:8px;padding:8px 10px}.dato b{display:block;font-size:20px}
pre{white-space:pre-wrap;font-size:12px;color:var(--suave)}
</style></head><body>)";
    o << "<h1>hinchada — " << escapar(o_.servidor) << " " << escapar(o_.url) << "</h1>";
    o << "<p><small>sala «" << escapar(o_.sala) << "», modo " << escapar(o_.modo) << ", decodificar "
      << fmt("%.0f", o_.decodificar) << "%. La parte sombreada es la medida (todos adentro).</small></p>";
    const auto dato = [&](const char* titulo, const json& v, const char* u) {
        o << "<div class=dato><small>" << titulo << "</small><b>";
        if (v.is_number() && v.get<double>() >= 0) {
            const double x = v.get<double>();
            o << fmt(std::fabs(x) >= 100 || x == std::floor(x) ? "%.0f" : "%.1f", x) << " " << u;
        }
        else o << "-";
        o << "</b></div>";
    };
    o << "<div class=grilla>";
    dato("Participantes", r.value("participantesObjetivo", json(-1)), "");
    dato("Conectados (mín.)", r.value("conectadosMin", json(-1)), "");
    dato("Subida", r.value("subidaMbps", json(-1)), "Mbps");
    dato("Bajada", r.value("bajadaMbps", json(-1)), "Mbps");
    dato("Pérdida", r.value("perdidaPct", json(-1)), "%");
    dato("RTT medio", r.value("rttMs", json(-1)), "ms");
    dato("RTT p95", r.value("rttP95Ms", json(-1)), "ms");
    dato("Cuadros decodificados", r.value("fpsDecodificados", json(-1)), "fps");
    dato("CPU libre (mín.)", r.value("cpuLibreMinPct", json(-1)), "%");
    dato("Probador", r.value("nucleosProbador", json(-1)), "núcleos");
    dato("CPU del servidor", r.value("cpuServidorPct", json(-1)), "%");
    dato("Entrada (prom.)", r.value("unionMs", json(-1)), "ms");
    o << "</div>";
    {
        const json c = codecs();
        const auto lista = [](const json& m) {
            std::map<std::string, std::int64_t> x;
            for (const auto& [k, v] : m.items()) x[k] = v.get<std::int64_t>();
            return listaCodecs(x);
        };
        o << "<p><small>Códec de video negociado (participantes): sube " << escapar(lista(c["subida"])) << "; recibe "
          << escapar(lista(c["bajada"])) << ".</small></p>";
    }

    o << "<h2>En el tiempo</h2>";
    o << grafico("Participantes", "", {serie("conectados", 0, [](const Punto& p) { return static_cast<double>(p.tot.conectados); }),
                                       serie("objetivo", 5, [](const Punto& p) { return static_cast<double>(p.tot.objetivo); }),
                                       serie("caídos+fallidos", 1, [](const Punto& p) { return static_cast<double>(p.tot.caidos + p.tot.fallidos); })},
                 xmax, desde, hasta);
    o << grafico("Ancho de banda WebRTC", "Mbps",
                 {serie("subida", 0, [](const Punto& p) { return p.tot.subidaKbps / 1000; }),
                  serie("bajada", 2, [](const Punto& p) { return p.tot.bajadaKbps / 1000; }),
                  serie("interfaces ↑", 3, [](const Punto& p) { return p.redSalida; }),
                  serie("interfaces ↓", 4, [](const Punto& p) { return p.redEntrada; })},
                 xmax, desde, hasta);
    o << grafico("Capas de simulcast activas", "", {serie("q", 0, [](const Punto& p) { return static_cast<double>(p.tot.capas[0]); }),
                                                    serie("h", 2, [](const Punto& p) { return static_cast<double>(p.tot.capas[1]); }),
                                                    serie("f", 3, [](const Punto& p) { return static_cast<double>(p.tot.capas[2]); })},
                 xmax, desde, hasta);
    o << grafico("Cuadros por segundo (suma)", "fps",
                 {serie("enviados", 0, [](const Punto& p) { return p.tot.fpsEnviados; }),
                  serie("recibidos", 2, [](const Punto& p) { return p.tot.fpsRecibidos; }),
                  serie("decodificados", 3, [](const Punto& p) { return p.tot.fpsDecodificados; })},
                 xmax, desde, hasta);
    o << grafico("Calidad", "% · ms",
                 {serie("pérdida %", 1, [](const Punto& p) { return p.tot.perdidaPct(); }),
                  serie("RTT medio ms", 0, [](const Punto& p) { return p.tot.rttMedio(); }),
                  serie("RTT p95 ms", 4, [](const Punto& p) { return p.rttP95; }),
                  serie("ocultamiento audio %", 3, [](const Punto& p) { return p.tot.ocultamientoMedio(); })},
                 xmax, desde, hasta);
    {
        std::vector<Serie> cpu = {serie("CPU libre % (probador)", 2, [](const Punto& p) { return p.cpuLibre; }),
                                  serie("CPU % del servidor (sonda)", 1, [](const Punto& p) { return p.cpuServidor; })};
        o << grafico("CPU de las máquinas", "%", cpu, xmax, desde, hasta);
        std::set<std::string> nombres;
        for (const Punto& p : puntos_)
            for (const auto& [k, v] : p.procesos) nombres.insert(k);
        std::vector<Serie> procs = {serie("hinchada", 0, [](const Punto& p) { return p.nucleosProbador; })};
        int c = 1;
        for (const std::string& n : nombres)
            procs.push_back(serie(n, c++ % 6, [n](const Punto& p) { const auto it = p.procesos.find(n); return it == p.procesos.end() ? -1.0 : it->second; }));
        o << grafico("CPU de los procesos", "núcleos", procs, xmax, desde, hasta);
        std::vector<Serie> mem = {serie("hinchada", 0, [](const Punto& p) { return p.rssProbador; })};
        c = 1;
        for (const std::string& n : nombres)
            mem.push_back(serie(n, c++ % 6, [n](const Punto& p) { const auto it = p.memoria.find(n); return it == p.memoria.end() ? -1.0 : it->second; }));
        o << grafico("Memoria de los procesos", "MB", mem, xmax, desde, hasta);
    }
    {
        std::set<std::string> claves;
        for (const Punto& p : puntos_)
            for (const auto& [k, v] : p.servidor) claves.insert(k);
        std::vector<Serie> sv;
        int c = 0;
        for (const std::string& k : claves)
            if (k.find("Mbps") != std::string::npos)
                sv.push_back(serie(k, c++ % 6, [k](const Punto& p) { const auto it = p.servidor.find(k); return it == p.servidor.end() ? -1.0 : it->second; }));
        o << grafico("Servidor (Prometheus)", "Mbps", sv, xmax, desde, hasta);
    }
    if (!notas_.empty()) {
        o << "<h2>Notas</h2><ul>";
        for (const auto& [s, t] : notas_) o << "<li>" << fmt("%.0f", s) << " s: " << escapar(t) << "</li>";
        o << "</ul>";
    }
    o << "<h2>Resumen (JSON)</h2><pre>" << escapar(r.dump(2)) << "</pre>";
    o << "<h2>Perfil</h2><pre>" << escapar(aJson(o_).dump(2)) << "</pre></body></html>\n";
    return o.str();
}

void Informe::terminar(const json& extra) {
    json series = json::array();
    for (const Punto& p : puntos_)
        series.push_back({{"s", redondo(p.s, 1)},
                          {"fase", p.fase},
                          {"conectados", p.tot.conectados},
                          {"subidaMbps", redondo(p.tot.subidaKbps / 1000)},
                          {"bajadaMbps", redondo(p.tot.bajadaKbps / 1000)},
                          {"perdidaPct", redondo(p.tot.perdidaPct(), 3)},
                          {"rttMs", redondo(p.tot.rttMedio())},
                          {"fpsDecodificados", redondo(p.tot.fpsDecodificados)},
                          {"capas", p.tot.capas},
                          {"cpuLibrePct", redondo(p.cpuLibre)},
                          {"nucleosProbador", redondo(p.nucleosProbador)},
                          {"cpuServidorPct", redondo(p.cpuServidor)},
                          {"procesos", p.procesos},
                          {"servidor", p.servidor}});
    json notas = json::array();
    for (const auto& [s, t] : notas_) notas.push_back({{"s", s}, {"texto", t}});
    json j = {{"programa", "hinchada"}, {"inicio", inicio_},  {"perfil", aJson(o_)},
              {"resumen", resumen()},   {"codecs", codecs()}, {"notas", notas}, {"series", series}};
    if (!integrantes_.empty()) {
        // Lo que le pasó a cada integrante (su última ficha) y el resumen de la sesión.
        std::vector<json> fichas;
        json lista = json::array();
        for (const auto& [id, f] : integrantes_) {
            fichas.push_back(f);
            json x = f;
            x["identidad"] = id;
            lista.push_back(x);
        }
        j["asamblea"] = resumenIntegrantes(fichas);
        j["integrantes"] = lista;
        if (!o_.silencioso) std::cout << "hinchada: " << lineaIntegrantes(j["asamblea"]) << "\n";
    }
    for (const auto& [k, v] : extra.items()) j[k] = v;
    escribirArchivo(carpeta_ / "informe.json", j.dump(2) + "\n");
    escribirArchivo(carpeta_ / "informe.html", html());
}

std::map<std::string, double> leerPrometheus(const std::string& texto, const std::vector<std::string>& porEtiqueta) {
    std::map<std::string, double> out;
    std::istringstream ss(texto);
    std::string linea;
    while (std::getline(ss, linea)) {
        if (linea.empty() || linea[0] == '#') continue;
        std::string nombre, etiquetas;
        std::size_t p = linea.find_first_of("{ ");
        if (p == std::string::npos) continue;
        nombre = linea.substr(0, p);
        if (linea[p] == '{') {
            const std::size_t c = linea.find('}', p);
            if (c == std::string::npos) continue;
            etiquetas = linea.substr(p + 1, c - p - 1);
            p = c + 1;
        }
        const double v = std::strtod(linea.c_str() + p, nullptr);
        if (!std::isfinite(v)) continue;
        out[nombre] += v;
        for (const std::string& e : porEtiqueta) {
            const std::string clave = e + "=\"";
            const std::size_t q = etiquetas.find(clave);
            if (q == std::string::npos) continue;
            const std::size_t fin = etiquetas.find('"', q + clave.size());
            out[nombre + "{" + e + "=" + etiquetas.substr(q + clave.size(), fin - q - clave.size()) + "}"] += v;
        }
    }
    return out;
}

} // namespace hinchada
