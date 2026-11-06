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

#include <algorithm>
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

/// El rótulo de una capa de video: su definición en números grandes en el centro del
/// cuadro («720p») y, abajo y más chico, el detalle que se le pase (p. ej.
/// «1280x720 30fps»). Así, mirando la grilla de la sala, se ve qué capa del simulcast
/// llega a cada celda (y si al agrandar al que habla sube a la alta).
/// Se dibuja UNA vez (en el constructor, a la medida del cuadro); estampar() solo copia
/// la caja ya dibujada (unas filas de memcpy y el gris en el color): barato por cuadro.
/// La caja ocupa siempre la misma fracción del cuadro (del 28 al 72 % del ancho y del 30
/// al 70 % del alto): si una capa sale de achicar un cuadro que ya traía su rótulo, el
/// propio lo tapa entero. No pisa el número del invitado (arriba a la izquierda).
class RotuloCapa {
   public:
    RotuloCapa() = default;
    RotuloCapa(int ancho, int alto, const std::string& detalle);
    bool vacio() const { return caja_.empty(); }
    /// Si se dibujó para este cuadro y este detalle (si no, hay que armar otro).
    bool es(int ancho, int alto, const std::string& detalle) const {
        return ancho == ancho_ && alto == alto_ && detalle == detalle_;
    }
    /// Lo copia en un cuadro I420 de `ancho_`×`alto_` (con sus strides).
    void estampar(std::uint8_t* y, int strideY, std::uint8_t* u, int strideU, std::uint8_t* v, int strideV) const;
    void estampar(CuadroI420& c) const;
    /// El detalle de siempre: «1280x720 30fps» (y « 1700k» si `kbps` > 0).
    static std::string detalle(int ancho, int alto, int fps, int kbps = 0);

   private:
    int ancho_ = 0, alto_ = 0;
    std::string detalle_;
    int x0_ = 0, y0_ = 0, w_ = 0, h_ = 0; ///< la caja (x0_, y0_, w_ y h_ pares)
    std::vector<std::uint8_t> caja_;      ///< el plano Y de la caja (w_ × h_)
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
    /// Patrón que se repite cada `cuadros` sin salto (el loop del modo grabado): la
    /// cámara va y vuelve, la caja rebota y el color da la vuelta justo en ese largo.
    /// Todo avanza un número ENTERO de píxeles por cuadro, siempre el mismo (también del
    /// cuadro n−1 al 0): velocidad constante; con `cuadros` par, el rebote es simétrico.
    void periodico(int cuadros) { periodo_ = cuadros; }
    /// La marca de sincronía (con periodico()): un cuadrado abajo a la derecha, negro, que
    /// se pone blanco en el cuadro 0 del loop (el «destello»; ver marcaSincronia()).
    void sincronia(bool s) { sincronia_ = s; }
    struct Caja {
        int x = 0, y = 0, w = 0, h = 0;
    };
    /// Dónde va la marca en un cuadro de ancho×alto: 1/8 del ancho y del alto, pegada a la
    /// esquina de abajo a la derecha (coordenadas pares).
    static Caja marcaSincronia(int ancho, int alto);
    /// Lo que se mueve en el cuadro `n` del loop (con periodico()): el corrimiento de la
    /// textura y la caja blanca. Público para los tests (velocidad constante).
    struct Movimiento {
        int dx = 0, dy = 0, bx = 0, by = 0, lado = 0, pasoCaja = 0;
    };
    Movimiento movimiento(std::int64_t n) const;
    /// 0, 1, …, P/2, …, 1, 0: la distancia de k al múltiplo de `periodo` más cercano.
    static int triangulo(std::int64_t k, int periodo);
    /// Un número grande arriba a la izquierda (el del invitado); −1: ninguno.
    void numero(int n) { numero_ = n; }
    /// El rótulo de la definición en el centro (RotuloCapa) con este detalle; vacío: sin rótulo.
    void rotulo(const std::string& detalle) { rotulo_ = detalle.empty() ? RotuloCapa() : RotuloCapa(ancho_, alto_, detalle); }

   private:
    RotuloCapa rotulo_;
    void patron(std::int64_t n, CuadroI420& c);
    void dibujarNumero(CuadroI420& c) const;
    void dibujarMarca(CuadroI420& c, bool prendida) const;
    int periodo_ = 0, numero_ = -1;
    bool sincronia_ = false;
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
    /// `wav` vacío = sintético: `voz` (sílabas de una voz con frases y respiros, como
    /// alguien hablando) o un tono continuo.
    explicit GeneradorAudio(std::string wav = {}, bool voz = true);
    bool ok(std::string* error = nullptr) const;
    /// Los siguientes 10 ms (480 muestras mono).
    void siguiente(std::int16_t* out);
    /// La voz sintética como loop de exactamente `muestras` (el largo del loop de video):
    /// empieza con un respiro y las frases se acomodan para cerrar justo; las modulaciones
    /// dan un número entero de vueltas. `pitido`: además, un pitido de kPitidoHz y
    /// kPitidoMs al principio de cada vuelta (adentro del respiro), con rampas de 2 ms.
    void periodico(std::int64_t muestras, bool pitido);
    static constexpr double kPitidoHz = 1000;
    static constexpr int kPitidoMs = 40;
    static constexpr double kPitidoAmplitud = 0.5; ///< −6 dBFS de pico
    /// El pitido en la muestra `muestra` desde el comienzo del loop (−1..1; 0 fuera de él).
    static double pitido(std::int64_t muestra);
    /// Su envolvente (la amplitud en esa muestra, sin el seno).
    static double pitidoEnvolvente(std::int64_t muestra);

   private:
    std::int64_t periodo_ = 0;
    bool pitido_ = false;
    std::vector<double> frases_; ///< con periodico(): respiro, frase, respiro, frase… (s)
    double mod1_ = 0.6, mod2_ = 2.3; ///< Hz de la entonación
    std::vector<std::int16_t> wav_; ///< ya a 48 kHz mono
    std::size_t pos_ = 0;
    double fase1_ = 0, fase2_ = 0;
    bool voz_ = true;
    std::int64_t t_ = 0; ///< muestras desde el principio (voz)
    std::uint32_t ruido_ = 12345;
    std::string error_;
};

/// Si el participante `indice` (de `total`) habla en el instante `ms` (reloj de pared:
/// todos los procesos y máquinas coinciden). `k` < 0: todos siempre; `k` = 0: cada uno a
/// su ritmo (habla 3–7 s cada 12–20 s, distinto en cada uno); `k` > 0: de a K por vez,
/// turnos de 6 s que rotan.
bool hablando(int indice, int total, int k, std::int64_t ms);

/// Nivel RMS en dBFS de un bloque de muestras (−100 si es silencio puro).
double nivelDbfs(const std::int16_t* m, std::size_t n, std::size_t canales = 1);

/// Lee un .wav PCM de 16 bits y lo pasa a 48 kHz mono. false con `error`.
bool leerWav(const std::string& ruta, std::vector<std::int16_t>& out, std::string& error);

} // namespace hinchada
