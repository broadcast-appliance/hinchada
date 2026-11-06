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
    } else {
        patron(n, c);
    }
    if (!rotulo_.vacio()) rotulo_.estampar(c);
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

int GeneradorVideo::triangulo(std::int64_t k, int periodo) {
    if (periodo <= 0) return 0;
    k %= periodo;
    if (k < 0) k += periodo;
    return static_cast<int>(std::min<std::int64_t>(k, periodo - k));
}

GeneradorVideo::Movimiento GeneradorVideo::movimiento(std::int64_t n) const {
    // Todo en pasos ENTEROS de píxel por cuadro: el mismo avance en cada par de cuadros,
    // también en la costura (n−1 → 0), salvo el rebote (donde la dirección se da vuelta).
    // Con un período par el rebote es simétrico (…, p, 0, p, …): no hay cuadro repetido.
    const int periodo = periodo_;
    const int medio = std::max(1, periodo / 2);
    // Vertical: dos idas y vueltas por loop si el medio período es par (si no, una).
    const int periodoV = periodo % 4 == 0 ? periodo / 2 : periodo;
    const int medioV = std::max(1, periodoV / 2);
    Movimiento m;
    const int pasoTx = std::max(0, std::min(std::max(1, 4 * ancho_ / 1280), (texAncho_ - ancho_ - 1) / medio));
    const int pasoTy = std::max(0, std::min(std::max(1, 2 * alto_ / 720), (texAlto_ - alto_ - 1) / medio));
    m.dx = pasoTx * triangulo(n, periodo);
    m.dy = pasoTy * triangulo(n + periodo / 4, periodo);
    m.lado = std::max(8, alto_ / 6);
    const int rx = std::max(0, ancho_ - m.lado), ry = std::max(0, alto_ - m.lado);
    m.pasoCaja = rx / medio;
    m.bx = m.pasoCaja * triangulo(n, periodo);
    m.by = (ry / medioV) * triangulo(n + periodoV * 3 / 10, periodoV);
    return m;
}

void GeneradorVideo::patron(std::int64_t n, CuadroI420& c) {
    constexpr double kPi = 3.14159265358979323846;
    if (periodo_ > 0) {
        // Periódico (loop sin salto): todo es función de la fase en el loop.
        const std::int64_t k = ((n % periodo_) + periodo_) % periodo_;
        const double fase = static_cast<double>(k) / periodo_;
        const Movimiento m = movimiento(k);
        for (int yy = 0; yy < alto_; ++yy)
            std::memcpy(&c.y[static_cast<std::size_t>(yy) * ancho_],
                        &textura_[static_cast<std::size_t>(yy + m.dy) * texAncho_ + m.dx], static_cast<std::size_t>(ancho_));
        std::fill(c.u.begin(), c.u.end(), static_cast<std::uint8_t>(std::lround(128 + 40 * std::sin(2 * kPi * fase))));
        std::fill(c.v.begin(), c.v.end(), static_cast<std::uint8_t>(std::lround(128 + 40 * std::cos(2 * kPi * fase))));
        for (int yy = m.by; yy < std::min(alto_, m.by + m.lado); ++yy)
            std::memset(&c.y[static_cast<std::size_t>(yy) * ancho_ + m.bx], 235,
                        static_cast<std::size_t>(std::min(m.lado, ancho_ - m.bx)));
        if (sincronia_) dibujarMarca(c, k == 0);
        dibujarNumero(c);
        return;
    }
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
    dibujarNumero(c);
}

GeneradorVideo::Caja GeneradorVideo::marcaSincronia(int ancho, int alto) {
    Caja m;
    m.w = std::max(2, (ancho / 8) & ~1);
    m.h = std::max(2, (alto / 8) & ~1);
    m.x = (ancho - m.w) & ~1;
    m.y = (alto - m.h) & ~1;
    return m;
}

void GeneradorVideo::dibujarMarca(CuadroI420& c, bool prendida) const {
    // Abajo a la derecha, 1/8 del ancho y del alto: negra (16) siempre, blanca (235) en
    // el cuadro 0 del loop. Sin color (gris). Negra/blanca y no «el cuadro entero blanco»:
    // el cuadro de después de un destello entero tendría que volver a dibujar toda la
    // textura (tan caro como un clave); la marca cuesta unos pocos macrobloques.
    const Caja m = marcaSincronia(ancho_, alto_);
    const std::uint8_t val = prendida ? 235 : 16;
    for (int yy = m.y; yy < m.y + m.h; ++yy) std::memset(&c.y[static_cast<std::size_t>(yy) * ancho_ + m.x], val, static_cast<std::size_t>(m.w));
    for (int yy = m.y / 2; yy < (m.y + m.h) / 2; ++yy) {
        std::memset(&c.u[static_cast<std::size_t>(yy) * (ancho_ / 2) + m.x / 2], 128, static_cast<std::size_t>(m.w / 2));
        std::memset(&c.v[static_cast<std::size_t>(yy) * (ancho_ / 2) + m.x / 2], 128, static_cast<std::size_t>(m.w / 2));
    }
}

void GeneradorVideo::dibujarNumero(CuadroI420& c) const {
    if (numero_ < 0) return;
    // Siete segmentos, blanco sobre negro, alto = 1/4 del cuadro: se lee en una grilla chica.
    static const std::uint8_t kSegmentos[10] = {0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f};
    const std::string texto = std::to_string(numero_);
    const int h = std::max(10, alto_ / 4), w = h / 2, g = std::max(2, h / 9), sep = g * 2, borde = g * 2;
    const int cajaAncho = borde * 2 + static_cast<int>(texto.size()) * (w + sep) - sep;
    const int cajaAlto = borde * 2 + h;
    const int x0 = std::max(2, ancho_ / 40), y0 = std::max(2, alto_ / 20);
    auto rect = [&](int x, int y, int rw, int rh, std::uint8_t val) {
        for (int yy = std::max(0, y); yy < std::min(alto_, y + rh); ++yy)
            for (int xx = std::max(0, x); xx < std::min(ancho_, x + rw); ++xx) c.y[static_cast<std::size_t>(yy) * ancho_ + xx] = val;
    };
    rect(x0, y0, cajaAncho, cajaAlto, 16);
    for (int yy = std::max(0, y0 / 2); yy < std::min(alto_ / 2, (y0 + cajaAlto) / 2); ++yy)
        for (int xx = std::max(0, x0 / 2); xx < std::min(ancho_ / 2, (x0 + cajaAncho) / 2); ++xx) {
            c.u[static_cast<std::size_t>(yy) * (ancho_ / 2) + xx] = 128;
            c.v[static_cast<std::size_t>(yy) * (ancho_ / 2) + xx] = 128;
        }
    int x = x0 + borde;
    const int y = y0 + borde, medio = h / 2;
    for (char ch : texto) {
        const std::uint8_t s = kSegmentos[ch - '0'];
        if (s & 0x01) rect(x, y, w, g, 235);                          // a
        if (s & 0x02) rect(x + w - g, y, g, medio, 235);              // b
        if (s & 0x04) rect(x + w - g, y + medio, g, h - medio, 235);  // c
        if (s & 0x08) rect(x, y + h - g, w, g, 235);                  // d
        if (s & 0x10) rect(x, y + medio, g, h - medio, 235);          // e
        if (s & 0x20) rect(x, y, g, medio, 235);                      // f
        if (s & 0x40) rect(x, y + medio - g / 2, w, g, 235);          // g
        x += w + sep;
    }
}

// --- Rótulo de la capa -----------------------------------------------------------

namespace {

/// Letras de 5×7 (una fila por byte, el bit 4 a la izquierda): lo justo para «720p»,
/// «1280x720 30fps» y «1700k».
const std::uint8_t* letra(char ch) {
    static const std::uint8_t kDigitos[10][7] = {
        {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}, {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E},
        {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}, {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E},
        {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}, {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E},
        {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}, {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08},
        {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}, {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}};
    static const std::uint8_t kP[7] = {0x00, 0x00, 0x1E, 0x11, 0x1E, 0x10, 0x10};
    static const std::uint8_t kX[7] = {0x00, 0x00, 0x11, 0x0A, 0x04, 0x0A, 0x11};
    static const std::uint8_t kF[7] = {0x06, 0x09, 0x08, 0x1C, 0x08, 0x08, 0x08};
    static const std::uint8_t kS[7] = {0x00, 0x00, 0x0F, 0x10, 0x0E, 0x01, 0x1E};
    static const std::uint8_t kK[7] = {0x10, 0x10, 0x12, 0x14, 0x18, 0x14, 0x12};
    static const std::uint8_t kNada[7] = {};
    if (ch >= '0' && ch <= '9') return kDigitos[ch - '0'];
    switch (ch) {
    case 'p': return kP;
    case 'x': return kX;
    case 'f': return kF;
    case 's': return kS;
    case 'k': return kK;
    default: return kNada;
    }
}

/// El ancho de `texto` en celdas de letra (5 + 1 de separación, sin la última).
int celdas(const std::string& texto) { return texto.empty() ? 0 : static_cast<int>(texto.size()) * 6 - 1; }

/// Escribe `texto` en `caja` (w × h) con letras de `escala` px por punto, desde (x, y).
void escribir(std::vector<std::uint8_t>& caja, int w, int h, const std::string& texto, int x, int y, int escala) {
    for (char ch : texto) {
        const std::uint8_t* f = letra(ch);
        for (int fila = 0; fila < 7; ++fila)
            for (int col = 0; col < 5; ++col) {
                if (!(f[fila] & (0x10 >> col))) continue;
                for (int yy = y + fila * escala; yy < std::min(h, y + (fila + 1) * escala); ++yy)
                    for (int xx = std::max(0, x + col * escala); xx < std::min(w, x + (col + 1) * escala); ++xx)
                        if (yy >= 0) caja[static_cast<std::size_t>(yy) * w + xx] = 235;
            }
        x += 6 * escala;
    }
}

} // namespace

std::string RotuloCapa::detalle(int ancho, int alto, int fps, int kbps) {
    std::string d = std::to_string(ancho) + "x" + std::to_string(alto) + " " + std::to_string(fps) + "fps";
    if (kbps > 0) d += " " + std::to_string(kbps) + "k";
    return d;
}

RotuloCapa::RotuloCapa(int ancho, int alto, const std::string& detalle) : ancho_(ancho), alto_(alto), detalle_(detalle) {
    if (ancho < 32 || alto < 18) return; // demasiado chico para leer nada
    // La caja: siempre la misma fracción del cuadro (ver el .hpp), en coordenadas pares.
    x0_ = (ancho * 28 / 100) & ~1;
    y0_ = (alto * 30 / 100) & ~1;
    w_ = std::min(ancho - x0_, ((ancho * 72 / 100 + 1) & ~1) - x0_);
    h_ = std::min(alto - y0_, ((alto * 70 / 100 + 1) & ~1) - y0_);
    if (w_ <= 0 || h_ <= 0) return;
    caja_.assign(static_cast<std::size_t>(w_) * h_, 16); // negro
    const std::string grande = std::to_string(alto) + "p";
    // La definición: hasta ~55 % del alto de la caja y ~92 % de su ancho.
    const int e1 = std::max(1, std::min(h_ * 55 / 100 / 7, w_ * 92 / 100 / celdas(grande)));
    // El detalle, más chico: ~1/3 de la definición, sin pasarse del ancho.
    int e2 = detalle.empty() ? 0 : std::min(std::max(1, e1 / 3), w_ * 92 / 100 / std::max(1, celdas(detalle)));
    if (e2 > 0 && 7 * e1 + 9 * e2 > h_) e2 = 0; // no entra: solo la definición
    const int altoTexto = 7 * e1 + (e2 > 0 ? 9 * e2 : 0);
    const int y1 = (h_ - altoTexto) / 2;
    escribir(caja_, w_, h_, grande, (w_ - celdas(grande) * e1) / 2, y1, e1);
    if (e2 > 0) escribir(caja_, w_, h_, detalle, (w_ - celdas(detalle) * e2) / 2, y1 + 7 * e1 + 2 * e2, e2);
}

void RotuloCapa::estampar(std::uint8_t* y, int strideY, std::uint8_t* u, int strideU, std::uint8_t* v, int strideV) const {
    if (caja_.empty()) return;
    for (int f = 0; f < h_; ++f)
        std::memcpy(y + static_cast<std::size_t>(y0_ + f) * strideY + x0_, &caja_[static_cast<std::size_t>(f) * w_],
                    static_cast<std::size_t>(w_));
    // Sin color en la caja (gris): blanco y negro de verdad.
    const int cw = w_ / 2, ch = h_ / 2, cx = x0_ / 2, cy = y0_ / 2;
    for (int f = 0; f < ch; ++f) {
        std::memset(u + static_cast<std::size_t>(cy + f) * strideU + cx, 128, static_cast<std::size_t>(cw));
        std::memset(v + static_cast<std::size_t>(cy + f) * strideV + cx, 128, static_cast<std::size_t>(cw));
    }
}

void RotuloCapa::estampar(CuadroI420& c) const {
    if (c.ancho != ancho_ || c.alto != alto_) return;
    estampar(c.y.data(), c.ancho, c.u.data(), c.ancho / 2, c.v.data(), c.ancho / 2);
}

// --- Audio ------------------------------------------------------------------------

GeneradorAudio::GeneradorAudio(std::string wav, bool voz) : voz_(voz) {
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
    constexpr double kPi = 3.14159265358979323846;
    if (voz_) {
        // Una voz: fundamental de ~140 Hz con entonación, armónicos que caen (con un poco
        // de «formante» en el 3.º y 4.º), sílabas a ~4,5 por segundo y frases de 1,6 a 3 s
        // con un respiro de 0,35 s entre una y otra. Unos −20 dBFS mientras suena.
        for (int i = 0; i < kMuestras10ms; ++i, ++t_) {
            const std::int64_t tt = periodo_ > 0 ? t_ % periodo_ : t_;
            const double t = static_cast<double>(tt) / kTasa;
            double env = 0;
            if (periodo_ > 0) {
                // El loop: respiro, frase, respiro, frase… que cierra justo en el período.
                double resto = t;
                for (std::size_t k = 0; k < frases_.size(); ++k) {
                    if (resto < frases_[k]) {
                        if (k % 2 == 1) {
                            const double s = std::sin(2 * kPi * 4.5 * resto + 0.4);
                            env = s > 0 ? std::pow(s, 0.6) : 0.15 * (1 + s);
                        }
                        break;
                    }
                    resto -= frases_[k];
                }
            } else {
                // Frases: largos que cambian (ciclo de 4 frases), cada una con su respiro.
                static const double kFrases[4] = {2.2, 1.6, 3.0, 2.4};
                double resto = std::fmod(t, 2.2 + 1.6 + 3.0 + 2.4 + 4 * 0.35);
                for (double f : kFrases) {
                    if (resto < f) {
                        const double s = std::sin(2 * kPi * 4.5 * resto + 0.4);
                        env = s > 0 ? std::pow(s, 0.6) : 0.15 * (1 + s); // sílabas con un piso
                        break;
                    }
                    resto -= f;
                    if (resto < 0.35) break; // respiro
                    resto -= 0.35;
                }
            }
            const double f0 = 140 * (1 + 0.12 * std::sin(2 * kPi * mod1_ * t) + 0.05 * std::sin(2 * kPi * mod2_ * t));
            fase1_ += 2 * kPi * f0 / kTasa;
            if (fase1_ > 2 * kPi) fase1_ -= 2 * kPi;
            double v = 0;
            static const double kArmonicos[8] = {1.0, 0.6, 0.55, 0.5, 0.25, 0.15, 0.1, 0.06};
            for (int k = 0; k < 8; ++k) v += kArmonicos[k] * std::sin((k + 1) * fase1_);
            const double ruido = (static_cast<int>(xorshift(ruido_) % 2001) - 1000) / 1000.0;
            v = 0.18 * env * v + 0.015 * env * ruido;
            if (pitido_) v += pitido(tt);
            out[i] = static_cast<std::int16_t>(std::clamp(v, -1.0, 1.0) * 32767);
        }
        return;
    }
    // 440 Hz + 660 Hz con un trémolo lento y ruido: −20 dBFS de RMS, más o menos.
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

double GeneradorAudio::pitidoEnvolvente(std::int64_t muestra) {
    constexpr double kPi = 3.14159265358979323846;
    const std::int64_t largo = static_cast<std::int64_t>(kTasa) * kPitidoMs / 1000;
    if (muestra < 0 || muestra >= largo) return 0;
    const std::int64_t rampa = kTasa * 2 / 1000; // 2 ms
    double env = 1;
    if (muestra < rampa) env = 0.5 - 0.5 * std::cos(kPi * static_cast<double>(muestra) / rampa);
    else if (muestra >= largo - rampa) env = 0.5 - 0.5 * std::cos(kPi * static_cast<double>(largo - muestra) / rampa);
    return kPitidoAmplitud * env;
}

double GeneradorAudio::pitido(std::int64_t muestra) {
    constexpr double kPi = 3.14159265358979323846;
    return pitidoEnvolvente(muestra) * std::sin(2 * kPi * kPitidoHz * static_cast<double>(muestra) / kTasa);
}

void GeneradorAudio::periodico(std::int64_t muestras, bool pitido) {
    periodo_ = std::max<std::int64_t>(0, muestras);
    pitido_ = pitido;
    frases_.clear();
    if (periodo_ == 0) return;
    const double largo = static_cast<double>(periodo_) / kTasa;
    // Respiro + frase del ciclo de siempre hasta llenar el largo; después todo se estira
    // o se encoge un poco para cerrar justo (sin un respiro ni una frase cortados).
    static const double kFrases[4] = {2.2, 1.6, 3.0, 2.4};
    double total = 0;
    for (int k = 0; total < largo; ++k) {
        const double par = 0.35 + kFrases[k % 4];
        if (!frases_.empty() && total + par / 2 > largo) break;
        frases_.push_back(0.35);
        frases_.push_back(kFrases[k % 4]);
        total += par;
    }
    for (double& f : frases_) f *= largo / total;
    // La entonación: un número entero de vueltas por loop (sin salto en la costura).
    mod1_ = std::max(1.0, std::round(0.6 * largo)) / largo;
    mod2_ = std::max(1.0, std::round(2.3 * largo)) / largo;
}

bool hablando(int indice, int total, int k, std::int64_t ms) {
    if (k < 0) return true;
    if (k > 0) {
        // Turnos de 6 s: en cada uno hablan K seguidos, y el turno siguiente los K siguientes.
        total = std::max(total, 1);
        if (k >= total) return true;
        const std::int64_t turno = ms / 6000;
        const std::int64_t inicio = (turno * k) % total;
        return ((indice - inicio) % total + total) % total < k;
    }
    // Cada uno a su ritmo: un ciclo de 12–20 s con 3–7 s hablando, con su propio desfase.
    std::uint32_t s = 0x9e3779b9u ^ static_cast<std::uint32_t>(indice * 2654435761u);
    xorshift(s);
    const std::int64_t ciclo = 12000 + xorshift(s) % 8000;
    const std::int64_t habla = 3000 + xorshift(s) % 4000;
    const std::int64_t fase = xorshift(s) % ciclo;
    return (ms + fase) % ciclo < habla;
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
