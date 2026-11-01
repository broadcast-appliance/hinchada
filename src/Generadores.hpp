// ============================================================================
// src/Generadores.hpp — de dónde sale el video y el audio que se manda
//
// Video: un patrón en movimiento (una textura de ruido que se desliza, una caja
// que rebota y una barra que cuenta cuadros) que cuesta codificar como una cámara
// de verdad; un gradiente liso se comprime casi a nada y el codificador nunca
// llegaría al bitrate pedido. O un archivo .y4m del usuario (YUV4MPEG2, 4:2:0;
// se arma con «ffmpeg -i video.mp4 -pix_fmt yuv420p video.y4m»), que se repite.
//
// Audio: un tono doble con un poco de ruido (−20 dBFS), o un .wav PCM de 16 bits
// del usuario, que se repite. Siempre a 48 kHz mono en cuadros de 10 ms. Nunca
// se reproduce: va al codificador y nada más.
//
// Sin libwebrtc: se prueban solos.
// ============================================================================
#pragma once

#include <cstdint>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace hinchada {

/// Un cuadro I420 en memoria propia.
struct CuadroI420 {
    int ancho = 0, alto = 0;
    std::vector<std::uint8_t> y, u, v; ///< planos sin relleno (stride = ancho y ancho/2)
};

class GeneradorVideo {
   public:
    /// `y4m` vacío = patrón. Con archivo, `ancho`/`alto` salen del archivo.
    GeneradorVideo(int ancho, int alto, std::string y4m = {});
    ~GeneradorVideo();
    /// false si el archivo no se pudo abrir o no es 4:2:0 (con `error`).
    bool ok(std::string* error = nullptr) const;
    int ancho() const { return ancho_; }
    int alto() const { return alto_; }
    /// El cuadro `n` (n crece de a uno). Sobrescribe `c`.
    void cuadro(std::int64_t n, CuadroI420& c);

   private:
    void patron(std::int64_t n, CuadroI420& c);
    bool leerY4m(CuadroI420& c);
    int ancho_ = 0, alto_ = 0;
    std::vector<std::uint8_t> textura_; ///< ruido, del doble de tamaño
    int texAncho_ = 0, texAlto_ = 0;
    std::string archivo_, error_;
    std::unique_ptr<std::ifstream> y4m_;
    std::streampos inicioCuadros_ = 0;
};

class GeneradorAudio {
   public:
    static constexpr int kTasa = 48000;
    static constexpr int kMuestras10ms = kTasa / 100;
    /// `wav` vacío = tono.
    explicit GeneradorAudio(std::string wav = {});
    bool ok(std::string* error = nullptr) const;
    /// Los siguientes 10 ms (480 muestras mono).
    void siguiente(std::int16_t* out);

   private:
    std::vector<std::int16_t> wav_; ///< ya a 48 kHz mono
    std::size_t pos_ = 0;
    double fase1_ = 0, fase2_ = 0;
    std::uint32_t ruido_ = 12345;
    std::string error_;
};

/// Nivel RMS en dBFS de un bloque de muestras (−100 si es silencio puro).
double nivelDbfs(const std::int16_t* m, std::size_t n, std::size_t canales = 1);

/// Lee un .wav PCM de 16 bits y lo pasa a 48 kHz mono. false con `error`.
bool leerWav(const std::string& ruta, std::vector<std::int16_t>& out, std::string& error);

} // namespace hinchada
