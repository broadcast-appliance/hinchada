// ============================================================================
// src/Grabacion.hpp — el archivo de medios ya codificados del modo «grabado»
//
// `hinchada grabar` codifica UNA VEZ el patrón de prueba en todas las capas que
// piden los servidores (las de simulcast del SDK de LiveKit y las dos del gateway,
// cada una en dos o tres tasas, en VP8 y H.264) y Opus, y lo guarda en un archivo.
// En `--modo grabado` cada participante manda esos bytes en loop: no codifica ni
// decodifica nada para publicar (ver Grabado.hpp).
//
// Formato (propio, simple):
//   «HINCHGRB» (8 bytes), versión (u32 LE), largo del índice (u32 LE), el índice en
//   JSON (pistas con su codec, tamaño, fps, kbps, número y la tabla de cuadros:
//   desplazamiento, largo y si es clave; el audio con la tabla de paquetes de voz y de
//   silencio) y después los bytes.
//   Versión 4 (el loop sin cuadros clave adentro): cada pista tiene
//     «cuadros»  el LOOP de régimen, n = largo × fps cuadros SIN ningún clave: el 0 es la
//                costura (en H.264 un P «todo salteado» que copia el clave de entrada,
//                guardado como referencia de largo plazo; en VP8 un P que solo mira el
//                golden = el clave de entrada) y los demás, P contra el anterior.
//     «entradas» cuadros clave de la fase 0, entrada_cada, 2·entrada_cada…: el de la fase 0
//                es el de ENTRADA (con él arranca y, después de cualquier otra entrada,
//                vuelve a ir en la costura); los otros responden un PLI/FIR o un cambio de
//                tasa sin esperar la vuelta.
//   El audio (voz y silencio) dura exactamente lo que el loop de video. Ver Grabado.cpp.
//   «sincronia»: la marca blanca abajo a la derecha en el cuadro 0 y el pitido en la
//   muestra 0 del loop (README: Sincronía).
//   Rótulo (versión 3): cada pista lleva en el centro su definición en grande («720p») y
//   abajo «1280x720 30fps 1700k» (RotuloCapa, Generadores.hpp); «rotulo» en el índice
//   dice si se grabó así (--rotulo-capa no: sin rótulo).
//   Número: la tasa más alta de cada capa se graba además con el número de cada invitado
//   sobreimpreso (1..numeros); las demás tasas (cuando la red no da) son comunes.
//
// Sin libwebrtc: se prueba solo.
// ============================================================================
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace hinchada {

struct CuadroGrabado {
    std::uint32_t desde = 0, largo = 0;
    bool clave = false;
};

struct PistaGrabada {
    std::string codec;                       ///< «VP8», «H264»
    std::map<std::string, std::string> sdp;  ///< parámetros del formato (H.264: profile-level-id…)
    int ancho = 0, alto = 0, fps = 0, kbps = 0; ///< kbps: la tasa pedida al codificador
    int numero = -1; ///< el número sobreimpreso (la variante de un invitado); −1: la común
    std::vector<CuadroGrabado> cuadros;  ///< el loop (sin claves; el 0 es la costura)
    std::vector<CuadroGrabado> entradas; ///< claves de las fases 0, entradaCada, 2·entradaCada…
    int entradaCada = 1;                 ///< cuadros de fase entre una entrada y la otra
    int qp = -1;                         ///< el QP (H.264) o cuantizador (VP8) fijo del loop
    /// La entrada de la fase `fase` (−1 si en esa fase no hay).
    int entradaEn(std::size_t fase) const;
    /// Los kbps que salieron de verdad (bytes del loop / duración; sin las entradas).
    double kbpsReales() const;
    /// El cuadro promedio del loop, en bytes.
    double promedioBytes() const;
};

struct Grabacion {
    double entradaCadaS = 0.5, largoS = 4;
    bool sincronia = false;   ///< destello y pitido de sincronía en la fase 0
    double claveMax = 0;      ///< con qué tope se grabaron los claves (veces el cuadro promedio; 0: sin tope)
    std::vector<PistaGrabada> pistas;
    int audioMs = 20, audioKbps = 48;              ///< Opus, mono, 48 kHz
    std::vector<CuadroGrabado> audio;              ///< un paquete Opus cada `audioMs` (la voz)
    std::vector<CuadroGrabado> silencio;           ///< paquetes Opus de silencio (cuando el invitado calla)
    int numeros = 0;                               ///< invitados con su número (variantes 1..numeros)
    bool rotulo = false;                           ///< cada pista con su definición rotulada en el centro
    std::vector<std::uint8_t> datos;               ///< los bytes de todo

    bool guardar(const std::string& ruta, std::string& error) const;
    /// `soloIndice`: sin leer los bytes (`datos` queda vacío): para ver qué tiene.
    bool cargar(const std::string& ruta, std::string& error, bool soloIndice = false);
    /// La pista que más se parece a lo que pide el codificador: el mismo codec, el alto
    /// más cercano, el fps más cercano y, de esas, la de más kbps que no pase `topeKbps`
    /// (si todas pasan, la de menos). nullptr si no hay del codec.
    const PistaGrabada* elegir(const std::string& codec, int alto, int fps, int topeKbps) const;
    /// Las otras tasas de la misma capa que `p` (mismo codec, tamaño y fps), de mayor a menor
    /// (las comunes, sin número).
    std::vector<const PistaGrabada*> tasas(const PistaGrabada& p) const;
    /// La variante de `comun` con el número `numero` (mismo codec, tamaño, fps y tasa; las
    /// entradas en las mismas fases). nullptr si no se grabó.
    const PistaGrabada* numerada(const PistaGrabada& comun, int numero) const;
    /// Los codecs que hay (sin repetir).
    std::vector<std::string> codecs() const;
    const std::uint8_t* bytes(const CuadroGrabado& c) const { return datos.data() + c.desde; }
};

/// Una capa a grabar: tamaño, fps y las tasas (kbps).
struct CapaAGrabar {
    int ancho, alto, fps;
    std::vector<int> kbps;
    int conNumero = 1; ///< las primeras tasas que se graban también con el número de cada invitado
};
/// Las que piden los servidores para una cámara 16:9 de 720p: LiveKit (q 320×180@20
/// 160 kbps, h 640×360@20 450, f 1280×720@30 1700) y el gateway (alta 720p30 1500 con
/// sus topes de 360p 500 y 180p 250, baja 180p15 150), cada una con tasas más bajas
/// para cuando la red no da (un codificador de verdad sigue lo que le asignan).
std::vector<CapaAGrabar> capasPorDefecto();

} // namespace hinchada
