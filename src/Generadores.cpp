// ============================================================================
// src/Generadores.cpp — ver Generadores.hpp
// ============================================================================
#include "Generadores.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <sstream>

namespace hinchada {
namespace {

std::uint32_t xorshift(std::uint32_t& s) {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}

} // namespace

GeneradorVideo::GeneradorVideo(int ancho, int alto, std::string y4m) : archivo_(std::move(y4m)) {
    if (!archivo_.empty()) {
        y4m_ = std::make_unique<std::ifstream>(archivo_, std::ios::binary);
        std::string cab;
        if (!*y4m_ || !std::getline(*y4m_, cab) || cab.rfind("YUV4MPEG2", 0) != 0) {
            error_ = "no es un archivo .y4m (YUV4MPEG2): " + archivo_;
            return;
        }
        std::istringstream ss(cab);
        std::string tok;
        while (ss >> tok) {
            if (tok[0] == 'W') ancho_ = std::atoi(tok.c_str() + 1);
            else if (tok[0] == 'H') alto_ = std::atoi(tok.c_str() + 1);
            else if (tok[0] == 'C' && tok.rfind("C420", 0) != 0) error_ = "el .y4m tiene que ser 4:2:0 (yuv420p)";
        }
        if (ancho_ <= 0 || alto_ <= 0 || (ancho_ & 1) || (alto_ & 1)) error_ = "tamaño del .y4m no válido";
        inicioCuadros_ = y4m_->tellg();
        return;
    }
    ancho_ = std::max(2, ancho & ~1);
    alto_ = std::max(2, alto & ~1);
    texAncho_ = ancho_ * 2;
    texAlto_ = alto_ * 2;
    textura_.resize(static_cast<std::size_t>(texAncho_) * texAlto_);
    // Ruido con algo de estructura (bloques suavizados): parecido a una escena con
    // detalle, no al ruido blanco que ningún codificador comprime.
    std::uint32_t s = 2463534242u;
    for (int yy = 0; yy < texAlto_; ++yy)
        for (int xx = 0; xx < texAncho_; ++xx) {
            const int base = 60 + static_cast<int>(70 * std::sin(xx * 0.013) * std::cos(yy * 0.021));
            textura_[static_cast<std::size_t>(yy) * texAncho_ + xx] =
                static_cast<std::uint8_t>(std::clamp(base + 64 + static_cast<int>(xorshift(s) % 48), 0, 255));
        }
}

GeneradorVideo::~GeneradorVideo() = default;

bool GeneradorVideo::ok(std::string* error) const {
    if (error) *error = error_;
    return error_.empty();
}

void GeneradorVideo::cuadro(std::int64_t n, CuadroI420& c) {
    c.ancho = ancho_;
    c.alto = alto_;
    c.y.resize(static_cast<std::size_t>(ancho_) * alto_);
    c.u.resize(static_cast<std::size_t>(ancho_ / 2) * (alto_ / 2));
    c.v.resize(c.u.size());
    if (y4m_) {
        if (!leerY4m(c)) patron(n, c);
        return;
    }
    patron(n, c);
}

bool GeneradorVideo::leerY4m(CuadroI420& c) {
    if (!error_.empty()) return false;
    for (int intento = 0; intento < 2; ++intento) {
        std::string marca;
        if (std::getline(*y4m_, marca) && marca.rfind("FRAME", 0) == 0) {
            y4m_->read(reinterpret_cast<char*>(c.y.data()), static_cast<std::streamsize>(c.y.size()));
            y4m_->read(reinterpret_cast<char*>(c.u.data()), static_cast<std::streamsize>(c.u.size()));
            y4m_->read(reinterpret_cast<char*>(c.v.data()), static_cast<std::streamsize>(c.v.size()));
            if (*y4m_) return true;
        }
        // Fin del archivo: vuelta al principio (se repite).
        y4m_->clear();
        y4m_->seekg(inicioCuadros_);
    }
    return false;
}

void GeneradorVideo::patron(std::int64_t n, CuadroI420& c) {
    // La textura se desliza en diagonal (movimiento de cámara, ~2 px por cuadro).
    const int dx = static_cast<int>((n * 2) % (texAncho_ - ancho_));
    const int dy = static_cast<int>((n * 1) % (texAlto_ - alto_));
    for (int yy = 0; yy < alto_; ++yy)
        std::memcpy(&c.y[static_cast<std::size_t>(yy) * ancho_],
                    &textura_[static_cast<std::size_t>(yy + dy) * texAncho_ + dx], static_cast<std::size_t>(ancho_));
    // Color que cambia despacio.
    const auto cu = static_cast<std::uint8_t>(128 + 40 * std::sin(n * 0.02));
    const auto cv = static_cast<std::uint8_t>(128 + 40 * std::cos(n * 0.017));
    std::fill(c.u.begin(), c.u.end(), cu);
    std::fill(c.v.begin(), c.v.end(), cv);
    // Una caja que rebota.
    const int lado = std::max(8, alto_ / 6);
    const int rx = std::max(1, ancho_ - lado), ry = std::max(1, alto_ - lado);
    int bx = static_cast<int>((n * 7) % (2 * rx));
    int by = static_cast<int>((n * 5) % (2 * ry));
    if (bx >= rx) bx = 2 * rx - bx;
    if (by >= ry) by = 2 * ry - by;
    for (int yy = by; yy < std::min(alto_, by + lado); ++yy)
        std::memset(&c.y[static_cast<std::size_t>(yy) * ancho_ + bx], 235, static_cast<std::size_t>(std::min(lado, ancho_ - bx)));
    // Barra que cuenta cuadros (32 bits del número de cuadro): sirve para ver cortes.
    const int alto = std::max(4, alto_ / 40);
    const int celda = std::max(2, ancho_ / 32);
    for (int b = 0; b < 32; ++b) {
        const std::uint8_t val = ((n >> b) & 1) ? 235 : 16;
        for (int yy = 0; yy < alto; ++yy)
            std::memset(&c.y[static_cast<std::size_t>(yy) * ancho_ + b * celda], val,
                        static_cast<std::size_t>(std::min(celda, ancho_ - b * celda)));
    }
}

// --- Audio ------------------------------------------------------------------------

GeneradorAudio::GeneradorAudio(std::string wav) {
    if (!wav.empty()) {
        if (!leerWav(wav, wav_, error_)) wav_.clear();
        else if (wav_.empty()) error_ = "el .wav está vacío";
    }
}

bool GeneradorAudio::ok(std::string* error) const {
    if (error) *error = error_;
    return error_.empty();
}

void GeneradorAudio::siguiente(std::int16_t* out) {
    if (!wav_.empty()) {
        for (int i = 0; i < kMuestras10ms; ++i) {
            out[i] = wav_[pos_];
            pos_ = (pos_ + 1) % wav_.size();
        }
        return;
    }
    // 440 Hz + 660 Hz con un trémolo lento y ruido: −20 dBFS de RMS, más o menos.
    constexpr double kPi = 3.14159265358979323846;
    for (int i = 0; i < kMuestras10ms; ++i) {
        fase1_ += 2 * kPi * 440.0 / kTasa;
        fase2_ += 2 * kPi * 660.0 / kTasa;
        if (fase1_ > 2 * kPi) fase1_ -= 2 * kPi;
        if (fase2_ > 2 * kPi) fase2_ -= 2 * kPi;
        const double ruido = (static_cast<int>(xorshift(ruido_) % 2001) - 1000) / 1000.0;
        const double v = 0.09 * std::sin(fase1_) + 0.06 * std::sin(fase2_) + 0.01 * ruido;
        out[i] = static_cast<std::int16_t>(std::clamp(v, -1.0, 1.0) * 32767);
    }
}

double nivelDbfs(const std::int16_t* m, std::size_t n, std::size_t canales) {
    if (n == 0 || canales == 0) return -100;
    double suma = 0;
    for (std::size_t i = 0; i < n * canales; i += canales) suma += static_cast<double>(m[i]) * m[i];
    const double rms = std::sqrt(suma / static_cast<double>(n)) / 32768.0;
    return rms <= 1e-5 ? -100 : 20 * std::log10(rms);
}

bool leerWav(const std::string& ruta, std::vector<std::int16_t>& out, std::string& error) {
    std::ifstream f(ruta, std::ios::binary);
    if (!f) {
        error = "no se pudo abrir " + ruta;
        return false;
    }
    std::string todo((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    const auto u16 = [&](std::size_t p) { return static_cast<std::uint16_t>(static_cast<std::uint8_t>(todo[p]) | (static_cast<std::uint8_t>(todo[p + 1]) << 8)); };
    const auto u32 = [&](std::size_t p) { return static_cast<std::uint32_t>(u16(p)) | (static_cast<std::uint32_t>(u16(p + 2)) << 16); };
    if (todo.size() < 44 || todo.compare(0, 4, "RIFF") != 0 || todo.compare(8, 4, "WAVE") != 0) {
        error = "no es un .wav: " + ruta;
        return false;
    }
    int canales = 0, tasa = 0, bits = 0;
    std::size_t datos = 0, largo = 0;
    for (std::size_t p = 12; p + 8 <= todo.size();) {
        const std::string id = todo.substr(p, 4);
        const std::size_t n = u32(p + 4);
        if (id == "fmt " && p + 24 <= todo.size()) {
            if (u16(p + 8) != 1) {
                error = "el .wav tiene que ser PCM";
                return false;
            }
            canales = u16(p + 10);
            tasa = static_cast<int>(u32(p + 12));
            bits = u16(p + 22);
        } else if (id == "data") {
            datos = p + 8;
            largo = std::min(n, todo.size() - datos);
            break;
        }
        p += 8 + n + (n & 1);
    }
    if (bits != 16 || canales < 1 || tasa < 8000 || datos == 0) {
        error = "el .wav tiene que ser PCM de 16 bits";
        return false;
    }
    const std::size_t cuadros = largo / (2 * static_cast<std::size_t>(canales));
    std::vector<double> mono(cuadros);
    for (std::size_t i = 0; i < cuadros; ++i) {
        double s = 0;
        for (int c = 0; c < canales; ++c) s += static_cast<std::int16_t>(u16(datos + (i * canales + c) * 2));
        mono[i] = s / canales;
    }
    // A 48 kHz por interpolación lineal (alcanza para generar carga).
    const double paso = static_cast<double>(tasa) / GeneradorAudio::kTasa;
    const auto total = static_cast<std::size_t>(static_cast<double>(cuadros) / paso);
    out.resize(total);
    for (std::size_t i = 0; i < total; ++i) {
        const double x = static_cast<double>(i) * paso;
        const auto a = static_cast<std::size_t>(x);
        const std::size_t b = std::min(a + 1, cuadros - 1);
        const double t = x - static_cast<double>(a);
        out[i] = static_cast<std::int16_t>(std::clamp(mono[a] * (1 - t) + mono[b] * t, -32768.0, 32767.0));
    }
    return true;
}

} // namespace hinchada
