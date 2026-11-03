// ============================================================================
// src/Integrantes.cpp — ver Integrantes.hpp
// ============================================================================
#include "Integrantes.hpp"

#include "Metricas.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <map>

namespace hinchada {

using json = nlohmann::json;

namespace {

std::string valor(const json& j, const char* k) {
    if (!j.is_object() || !j.contains(k)) return {};
    const json& v = j[k];
    if (v.is_string()) return v.get<std::string>();
    if (v.is_number_integer()) return std::to_string(v.get<long long>());
    return {};
}

/// El valor de `clave` en un fragmento «a=1&b=2» (sin decodificar: los ids y tokens no llevan %).
std::string delFragmento(const std::string& frag, const std::string& clave) {
    std::size_t p = 0;
    while (p < frag.size()) {
        std::size_t fin = frag.find('&', p);
        if (fin == std::string::npos) fin = frag.size();
        const std::string par = frag.substr(p, fin - p);
        const std::size_t ig = par.find('=');
        if (ig != std::string::npos && par.substr(0, ig) == clave) return par.substr(ig + 1);
        p = fin + 1;
    }
    return {};
}

} // namespace

bool credencialDeJson(const json& j, CredencialIntegrante& c) {
    c = {};
    if (!j.is_object()) return false;
    c.id = valor(j, "id");
    c.nombre = valor(j, "nombre");
    c.banca = valor(j, "banca");
    c.i = valor(j, "i");
    c.t = valor(j, "t");
    c.pin = valor(j, "pin");
    c.usuario = valor(j, "usuario");
    c.clave = valor(j, "clave");
    const std::string link = valor(j, "link");
    if ((c.i.empty() || c.t.empty()) && !link.empty()) {
        const std::size_t h = link.find('#');
        if (h != std::string::npos) {
            const std::string frag = link.substr(h + 1);
            if (c.i.empty()) c.i = delFragmento(frag, "i");
            if (c.t.empty()) c.t = delFragmento(frag, "t");
            if (c.pin.empty()) c.pin = delFragmento(frag, "p"); // «PIN en el QR»
        }
    }
    if (c.id.empty()) c.id = c.i;
    return (c.conLink() && !c.pin.empty()) || c.conUsuario();
}

bool leerIntegrantes(const json& archivo, std::vector<json>& lista, std::string& error) {
    lista.clear();
    const json& l = archivo.is_array() ? archivo : (archivo.is_object() ? archivo.value("integrantes", json()) : json());
    if (!l.is_array() || l.empty()) {
        error = "el archivo de integrantes no tiene una lista «integrantes»";
        return false;
    }
    int malos = 0;
    for (const json& e : l) {
        CredencialIntegrante c;
        if (credencialDeJson(e, c)) lista.push_back(e);
        else ++malos;
    }
    if (lista.empty()) {
        error = "ningún integrante del archivo tiene con qué entrar (link y PIN, o usuario y contraseña)";
        return false;
    }
    if (malos > 0) error = std::to_string(malos) + " integrantes del archivo no tienen con qué entrar: quedan afuera";
    return true;
}

bool toca(int indice, int total, double pct, int salto) {
    if (pct <= 0 || total <= 0) return false;
    if (pct >= 100) return true;
    // El mismo reparto parejo que --turn mezcla, sobre el número corrido `salto` lugares
    // (de a un tercio del total, para que no les toque todo a los mismos).
    const long n = total;
    const long j = (static_cast<long>(indice) + static_cast<long>(salto) * std::max(1L, n / 3 + 1)) % n;
    const double a = std::floor((static_cast<double>(j) + 1) * pct / 100.0 + 1e-9);
    const double b = std::floor(static_cast<double>(j) * pct / 100.0 + 1e-9);
    return a > b;
}

std::string elegirVoto(const std::vector<std::pair<std::string, double>>& proporciones,
                       const std::vector<std::string>& ofrecidas, double u) {
    if (ofrecidas.empty()) return {};
    u = std::clamp(u, 0.0, 0.999999);
    std::vector<std::pair<std::string, double>> validas;
    for (const auto& [k, v] : proporciones)
        if (v > 0 && std::find(ofrecidas.begin(), ofrecidas.end(), k) != ofrecidas.end()) validas.emplace_back(k, v);
    if (validas.empty()) return ofrecidas[static_cast<std::size_t>(u * static_cast<double>(ofrecidas.size()))];
    double suma = 0;
    for (const auto& p : validas) suma += p.second;
    double acum = 0;
    for (const auto& [k, v] : validas) {
        acum += v / suma;
        if (u < acum) return k;
    }
    return validas.back().first;
}

// --- JPEG en gris ---------------------------------------------------------------------
//
// Lo justo de la norma (ITU T.81): un plano, DCT de 8×8, las tablas de Huffman y de
// cuantización de ejemplo del anexo K. Para la foto de la cámara de cada integrante, que
// se arma una vez: no hace falta que sea rápido.

namespace {

constexpr int kZigzag[64] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
                             41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
                             30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};
constexpr int kLuma[64] = {16, 11, 10, 16, 24,  40,  51,  61,  12, 12, 14, 19, 26,  58,  60,  55,
                           14, 13, 16, 24, 40,  57,  69,  56,  14, 17, 22, 29, 51,  87,  80,  62,
                           18, 22, 37, 56, 68,  109, 103, 77,  24, 35, 55, 64, 81,  104, 113, 92,
                           49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99};
constexpr std::uint8_t kDcBits[16] = {0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0};
constexpr std::uint8_t kDcVal[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
constexpr std::uint8_t kAcBits[16] = {0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d};
constexpr std::uint8_t kAcVal[162] = {
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14,
    0x32, 0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09,
    0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a,
    0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65,
    0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88,
    0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9,
    0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca,
    0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea,
    0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa};

struct Codigo {
    std::uint16_t bits = 0;
    std::uint8_t largo = 0;
};

std::array<Codigo, 256> armarCodigos(const std::uint8_t* bits, const std::uint8_t* valores) {
    std::array<Codigo, 256> t{};
    int codigo = 0, k = 0;
    for (int largo = 1; largo <= 16; ++largo) {
        for (int i = 0; i < bits[largo - 1]; ++i) {
            t[valores[k++]] = {static_cast<std::uint16_t>(codigo), static_cast<std::uint8_t>(largo)};
            ++codigo;
        }
        codigo <<= 1;
    }
    return t;
}

class Bits {
   public:
    explicit Bits(std::string& out) : out_(out) {}
    void poner(std::uint32_t v, int n) {
        for (int i = n - 1; i >= 0; --i) {
            acum_ = static_cast<std::uint8_t>((acum_ << 1) | ((v >> i) & 1));
            if (++llenos_ == 8) volcar();
        }
    }
    void cerrar() {
        while (llenos_ != 0) poner(1, 1); // relleno con unos (T.81 F.1.2.3)
    }

   private:
    void volcar() {
        out_.push_back(static_cast<char>(acum_));
        if (acum_ == 0xFF) out_.push_back('\0'); // relleno de bytes
        acum_ = 0;
        llenos_ = 0;
    }
    std::string& out_;
    std::uint8_t acum_ = 0;
    int llenos_ = 0;
};

int categoria(int v) {
    v = std::abs(v);
    int n = 0;
    while (v) {
        ++n;
        v >>= 1;
    }
    return n;
}

void ponerValor(Bits& b, int v, int cat) {
    if (cat == 0) return;
    b.poner(static_cast<std::uint32_t>(v < 0 ? v + (1 << cat) - 1 : v), cat);
}

void marcador(std::string& o, std::uint8_t m, const std::string& datos) {
    o.push_back(static_cast<char>(0xFF));
    o.push_back(static_cast<char>(m));
    const std::size_t largo = datos.size() + 2;
    o.push_back(static_cast<char>(largo >> 8));
    o.push_back(static_cast<char>(largo & 0xFF));
    o += datos;
}

} // namespace

std::string jpegGris(const std::vector<std::uint8_t>& gris, int ancho, int alto, int calidad) {
    if (ancho <= 0 || alto <= 0 || ancho > 65535 || alto > 65535 ||
        gris.size() < static_cast<std::size_t>(ancho) * static_cast<std::size_t>(alto))
        return {};
    calidad = std::clamp(calidad, 1, 100);
    const int escala = calidad < 50 ? 5000 / calidad : 200 - calidad * 2;
    int q[64];
    for (int k = 0; k < 64; ++k) q[k] = std::clamp((kLuma[k] * escala + 50) / 100, 1, 255);
    static const std::array<Codigo, 256> dc = armarCodigos(kDcBits, kDcVal), ac = armarCodigos(kAcBits, kAcVal);
    static const auto cosenos = [] {
        std::array<std::array<double, 8>, 8> c{};
        for (int u = 0; u < 8; ++u)
            for (int x = 0; x < 8; ++x) c[u][x] = std::cos((2 * x + 1) * u * 3.14159265358979323846 / 16);
        return c;
    }();

    std::string o;
    o.push_back(static_cast<char>(0xFF));
    o.push_back(static_cast<char>(0xD8));
    marcador(o, 0xE0, std::string("JFIF\0\x01\x01\0\0\x01\0\x01\0\0", 14));
    std::string dqt(1, '\0');
    for (int k = 0; k < 64; ++k) dqt.push_back(static_cast<char>(q[kZigzag[k]]));
    marcador(o, 0xDB, dqt);
    std::string sof;
    sof.push_back(8);
    sof.push_back(static_cast<char>(alto >> 8));
    sof.push_back(static_cast<char>(alto & 0xFF));
    sof.push_back(static_cast<char>(ancho >> 8));
    sof.push_back(static_cast<char>(ancho & 0xFF));
    sof += std::string("\x01\x01\x11\x00", 4);
    marcador(o, 0xC0, sof);
    std::string dht(1, '\x00');
    dht.append(reinterpret_cast<const char*>(kDcBits), 16);
    dht.append(reinterpret_cast<const char*>(kDcVal), 12);
    dht.push_back('\x10');
    dht.append(reinterpret_cast<const char*>(kAcBits), 16);
    dht.append(reinterpret_cast<const char*>(kAcVal), 162);
    marcador(o, 0xC4, dht);
    marcador(o, 0xDA, std::string("\x01\x01\x00\x00\x3f\x00", 6));

    Bits b(o);
    int dcAntes = 0;
    for (int by = 0; by < alto; by += 8)
        for (int bx = 0; bx < ancho; bx += 8) {
            double f[8][8];
            for (int y = 0; y < 8; ++y)
                for (int x = 0; x < 8; ++x) {
                    // Los bordes que no llegan a 8 repiten el último píxel.
                    const int yy = std::min(alto - 1, by + y), xx = std::min(ancho - 1, bx + x);
                    f[y][x] = static_cast<double>(gris[static_cast<std::size_t>(yy) * ancho + xx]) - 128.0;
                }
            int coef[64];
            for (int v = 0; v < 8; ++v)
                for (int u = 0; u < 8; ++u) {
                    double s = 0;
                    for (int y = 0; y < 8; ++y)
                        for (int x = 0; x < 8; ++x) s += f[y][x] * cosenos[u][x] * cosenos[v][y];
                    const double cu = u == 0 ? 1 / std::sqrt(2.0) : 1.0, cv = v == 0 ? 1 / std::sqrt(2.0) : 1.0;
                    s *= 0.25 * cu * cv;
                    coef[v * 8 + u] = static_cast<int>(std::lround(s / q[v * 8 + u]));
                }
            const int dif = coef[0] - dcAntes;
            dcAntes = coef[0];
            const int cat = categoria(dif);
            b.poner(dc[cat].bits, dc[cat].largo);
            ponerValor(b, dif, cat);
            int ceros = 0;
            for (int k = 1; k < 64; ++k) {
                const int v = coef[kZigzag[k]];
                if (v == 0) {
                    ++ceros;
                    continue;
                }
                while (ceros > 15) {
                    b.poner(ac[0xF0].bits, ac[0xF0].largo);
                    ceros -= 16;
                }
                const int c = std::min(10, categoria(v));
                const int s = (ceros << 4) | c;
                b.poner(ac[s].bits, ac[s].largo);
                ponerValor(b, v, c);
                ceros = 0;
            }
            if (ceros > 0) b.poner(ac[0x00].bits, ac[0x00].largo);
        }
    b.cerrar();
    o.push_back(static_cast<char>(0xFF));
    o.push_back(static_cast<char>(0xD9));
    return o;
}

std::string fotoIntegrante(int numero, const std::string& banca) {
    constexpr int W = 320, H = 240;
    std::vector<std::uint8_t> g(static_cast<std::size_t>(W) * H, 48);
    // Un degradé suave de fondo (que no parezca una pantalla apagada).
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) g[static_cast<std::size_t>(y) * W + x] = static_cast<std::uint8_t>(40 + y * 40 / H);
    const auto rect = [&](int x, int y, int w, int h, std::uint8_t v) {
        for (int yy = std::max(0, y); yy < std::min(H, y + h); ++yy)
            for (int xx = std::max(0, x); xx < std::min(W, x + w); ++xx) g[static_cast<std::size_t>(yy) * W + xx] = v;
    };
    // El número en siete segmentos, grande y al centro (se lee en la miniatura de la banca).
    static const std::uint8_t kSeg[10] = {0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f};
    const std::string texto = std::to_string(std::max(0, numero));
    const int h = 120, w = 60, grosor = 14, sep = 16;
    const int total = static_cast<int>(texto.size()) * (w + sep) - sep;
    int x = (W - total) / 2;
    const int y = 40, medio = h / 2;
    rect(x - 16, y - 16, total + 32, h + 32, 16);
    for (char ch : texto) {
        const std::uint8_t s = kSeg[ch - '0'];
        if (s & 0x01) rect(x, y, w, grosor, 235);
        if (s & 0x02) rect(x + w - grosor, y, grosor, medio, 235);
        if (s & 0x04) rect(x + w - grosor, y + medio, grosor, h - medio, 235);
        if (s & 0x08) rect(x, y + h - grosor, w, grosor, 235);
        if (s & 0x10) rect(x, y + medio, grosor, h - medio, 235);
        if (s & 0x20) rect(x, y, grosor, medio, 235);
        if (s & 0x40) rect(x, y + medio - grosor / 2, w, grosor, 235);
        x += w + sep;
    }
    // La banca abajo, como una barra de puntos (un punto por carácter): solo para que
    // dos fotos de distinto integrante no sean iguales byte a byte.
    for (std::size_t k = 0; k < banca.size() && k < 20; ++k)
        rect(20 + static_cast<int>(k) * 14, 200, 10, 10, static_cast<std::uint8_t>(120 + (banca[k] * 37) % 120));
    return jpegGris(g, W, H, 70);
}

// --- Lo que pasó ----------------------------------------------------------------------

namespace {

json percentiles(std::vector<double> v, double escala) {
    std::vector<double> buenos;
    for (double x : v)
        if (x >= 0) buenos.push_back(x / escala);
    if (buenos.empty()) return {{"n", 0}};
    const double maximo = *std::max_element(buenos.begin(), buenos.end());
    const auto r = [](double x) { return std::round(x * 10) / 10; };
    return {{"n", buenos.size()}, {"p50", r(percentil(buenos, 50))}, {"p95", r(percentil(buenos, 95))}, {"max", r(maximo)}};
}

double numero(const json& j, const char* k) {
    return j.is_object() && j.contains(k) && j[k].is_number() ? j[k].get<double>() : -1;
}

} // namespace

json resumenIntegrantes(const std::vector<json>& fichas) {
    int entraron = 0, habilitados = 0, esperando = 0, bloqueados = 0, afuera = 0, pidieron = 0, conPalabra = 0, votaron = 0,
        votos = 0, rechazados = 0, cortes = 0, volvieron = 0, noVolvieron = 0, cortados = 0, conMedios = 0, conPrograma = 0;
    std::map<std::string, int> porOpcion;
    std::vector<double> entrar, espera, palabra, ack, trasApertura, medios, programa;
    for (const json& f : fichas) {
        if (!f.is_object()) continue;
        if (numero(f, "entroMs") >= 0) ++entraron;
        if (numero(f, "esperaHabilitacionMs") >= 0) ++habilitados;
        const std::string estado = f.value("estado", std::string());
        if (estado == "esperando") ++esperando;
        if (f.value("bloqueado", false)) ++bloqueados;
        if (f.value("lugar", std::string()) == "afuera") ++afuera;
        if (f.value("pidioPalabra", false)) ++pidieron;
        if (f.value("palabras", 0) > 0) ++conPalabra;
        if (numero(f, "mediosMs") >= 0) ++conMedios;
        if (numero(f, "programaMs") >= 0) ++conPrograma;
        bool voto = false;
        for (const json& v : f.value("votos", json::array())) {
            if (v.value("ok", false)) {
                ++votos;
                voto = true;
                ++porOpcion[v.value("opcion", std::string())];
                ack.push_back(numero(v, "ackMs"));
                trasApertura.push_back(numero(v, "trasAperturaMs"));
            } else if (v.contains("ok")) {
                ++rechazados;
            }
        }
        if (voto) ++votaron;
        cortes += f.value("cortes", 0);
        if (f.contains("volvioHabilitado") && f["volvioHabilitado"].is_boolean())
            (f["volvioHabilitado"].get<bool>() ? volvieron : noVolvieron) += 1;
        if (!f.value("cortado", std::string()).empty()) ++cortados;
        entrar.push_back(numero(f, "entroMs"));
        espera.push_back(numero(f, "esperaHabilitacionMs"));
        palabra.push_back(numero(f, "palabraTrasMs"));
        medios.push_back(numero(f, "mediosMs"));
        programa.push_back(numero(f, "programaMs"));
    }
    return {{"integrantes", fichas.size()},
            {"entraron", entraron},
            {"habilitados", habilitados},
            {"esperando", esperando},
            {"bloqueados", bloqueados},
            {"afuera", afuera},
            {"pidieronPalabra", pidieron},
            {"tuvieronPalabra", conPalabra},
            {"conMedios", conMedios},
            {"conPrograma", conPrograma},
            {"votaron", votaron},
            {"votos", votos},
            {"votosRechazados", rechazados},
            {"porOpcion", porOpcion},
            {"cortesSimulados", cortes},
            {"volvieronHabilitados", volvieron},
            {"noVolvieronHabilitados", noVolvieron},
            {"cortadosPorLaSala", cortados},
            {"latencias",
             {{"entrarMs", percentiles(entrar, 1)},
              {"esperaHabilitacionS", percentiles(espera, 1000)},
              {"palabraS", percentiles(palabra, 1000)},
              {"votoTrasAperturaS", percentiles(trasApertura, 1000)},
              {"votoConfirmadoMs", percentiles(ack, 1)},
              {"mediosMs", percentiles(medios, 1)},
              {"programaMs", percentiles(programa, 1)}}}};
}

std::string lineaIntegrantes(const json& r) {
    char b[400];
    const json& l = r.value("latencias", json::object());
    const auto p50 = [&](const char* k) {
        const json& x = l.value(k, json::object());
        return x.value("n", 0) > 0 ? x.value("p50", -1.0) : -1.0;
    };
    std::snprintf(b, sizeof b,
                  "integrantes: %d adentro, %d esperan, %d habilitados (espera p50 %.1f s), %d pidieron la palabra, "
                  "%d la tuvieron, %d votos (confirmado p50 %.0f ms), %d bloqueados, %d cortes (%d volvieron habilitados)",
                  r.value("entraron", 0), r.value("esperando", 0), r.value("habilitados", 0), p50("esperaHabilitacionS"),
                  r.value("pidieronPalabra", 0), r.value("tuvieronPalabra", 0), r.value("votos", 0), p50("votoConfirmadoMs"),
                  r.value("bloqueados", 0), r.value("cortesSimulados", 0), r.value("volvieronHabilitados", 0));
    return b;
}

} // namespace hinchada
