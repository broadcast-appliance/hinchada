// ============================================================================
// src/Metricas.hpp — lo que se mide, por stream, por participante y en total
//
// Cada segundo cada participante da una Muestra (lo que pasó desde la anterior:
// tasas y deltas, no acumulados) armada con las estadísticas de libwebrtc
// (getStats: outbound-rtp, inbound-rtp, remote-inbound-rtp, candidate-pair) y
// con lo que ven sus propios sumideros (cuadros decodificados de verdad, nivel
// del audio recibido, cortes).
//
// Totales es lo que se suma entre participantes, trabajadores y máquinas: solo
// sumas y conteos (los promedios se sacan al mostrar), así el coordinador suma
// los Totales de cada trabajador sin ver cada stream.
//
// Sin libwebrtc: lo usan el coordinador y los tests.
// ============================================================================
#pragma once

#include <nlohmann/json.hpp>

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace hinchada {

struct StreamSalida {
    std::string pista;    ///< sid de LiveKit (o cid mientras no hay)
    std::string tipo;     ///< "video" | "audio"
    std::string rid;      ///< «q», «h», «f» o vacío
    bool activo = true;   ///< la capa está encendida (dynacast la apaga)
    double kbps = 0;
    double fps = 0;       ///< cuadros enviados por segundo
    double fpsCodificados = 0;
    int ancho = 0, alto = 0;
    double rttMs = -1;    ///< de los informes RTCP del servidor
    double perdidaPct = -1; ///< fraction_lost del servidor, en %
    std::string limitacion; ///< quality_limitation_reason (cpu, bandwidth…)
    std::uint32_t pli = 0, nack = 0; ///< en este intervalo
    std::string codec;    ///< el negociado (etiquetaCodec: «H264 42e01f pm1», «VP8», «opus»…)
};

struct StreamEntrada {
    std::string pista;    ///< sid
    std::string de;       ///< identidad de quien publica (si se sabe)
    std::string tipo;     ///< "video" | "audio"
    double kbps = 0;
    double fps = 0;              ///< cuadros recibidos (armados) por segundo
    double fpsDecodificados = 0; ///< los que salieron del decodificador (por el sumidero)
    int ancho = 0, alto = 0;
    std::int64_t paquetes = 0, perdidos = 0; ///< en este intervalo
    double jitterMs = -1;
    std::uint32_t congelamientos = 0; ///< freeze_count en este intervalo
    double nivelDb = -100;            ///< audio: RMS de lo decodificado
    double ocultamientoPct = 0;       ///< audio: muestras inventadas por pérdida / total
    bool cortado = false;             ///< audio: 200 ms o más sin nada, o video congelado
    bool decodifica = true;           ///< si no, se recibe y se descarta (--decodificar)
    std::string codec;                ///< el negociado (etiquetaCodec)
    std::uint32_t nackEnviados = 0, pliEnviados = 0; ///< los que pidió este receptor (en el intervalo)
    double bufferMs = -1;             ///< jitter buffer: jitterBufferDelay / emitidos (en el intervalo)
    double edadMs = -1;               ///< de la captura en el servidor a la reproducción acá (estimatedPlayoutTimestamp; mismo reloj)
};

struct MuestraParticipante {
    std::string identidad, grupo;
    std::string estado; ///< conectando, conectado, reconectando, caido, terminado
    double subidaKbps = 0, bajadaKbps = 0; ///< por el transporte (todo lo de WebRTC)
    double rttMs = -1;                     ///< del par de candidatos ICE
    double bweSalidaKbps = -1;             ///< available_outgoing_bitrate
    double senalRttMs = -1;                ///< ping/pong de la señalización
    std::uint32_t dynacast = 0;            ///< pedidos de calidad del servidor (en el intervalo)
    std::uint32_t reconexiones = 0;        ///< acumulado
    double unionMs = -1;                   ///< cuánto tardó en conectar (la primera vez)
    std::string error;                     ///< el último, legible
    /// El códec de video negociado en cada sentido (de getStats: el codec de outbound-rtp
    /// e inbound-rtp): lo que sube y lo que recibe del servidor (el retorno). Si hay más
    /// de uno, separados por « + »; vacío si todavía no hay (o no hay video).
    std::string codecSubida, codecBajada;
    /// Por dónde va el medio (el par de candidatos elegido): «relay/udp», «relay/tcp»,
    /// «host», «srflx»… (el tipo del candidato local y, si es relay, cómo llega al TURN).
    std::string camino;
    /// Cuándo salió del decodificador el primer cuadro recibido (el retorno), en ms desde que
    /// empezó a entrar (−1: todavía no).
    double primerCuadroMs = -1;
    std::vector<StreamSalida> salidas;
    std::vector<StreamEntrada> entradas;
    /// --servidor integrantes: su ficha (lo que le pasó: entró, esperó, lo habilitaron, pidió
    /// la palabra, votó…; ParticipanteIntegrante). null en los demás.
    nlohmann::json integrante;
};

/// Lo que recibe cada invitado de vuelta (el retorno del gateway): sumable.
struct RetornoRecibido {
    std::int64_t nack = 0, pli = 0;          ///< pedidos de retransmisión y de cuadro clave que mandó
    double bufferMsSuma = 0;                 ///< jitter buffer del video (ms) por stream
    std::int64_t bufferN = 0;
    std::map<std::string, std::int64_t> resoluciones; ///< «1280x720» → streams de video recibidos
    double fpsMin = -1;                      ///< el stream de video que menos cuadros recibe
    double primerCuadroMsSuma = 0;           ///< primer cuadro del retorno (de los que ya lo tienen)
    std::int64_t primerCuadroN = 0;
    double primerCuadroMsMax = -1;
    double edadAudioMsSuma = 0, edadVideoMsSuma = 0; ///< StreamEntrada::edadMs del retorno
    std::int64_t edadAudioN = 0, edadVideoN = 0;
    double edadAudioMsMax = -1, edadVideoMsMax = -1;
};

/// Sumable. Ver el comentario de arriba.
struct Totales {
    std::int64_t objetivo = 0, conectados = 0, conectando = 0, caidos = 0, fallidos = 0, reconexiones = 0;
    double subidaKbps = 0, bajadaKbps = 0;
    double videoSubidaKbps = 0, audioSubidaKbps = 0, videoBajadaKbps = 0, audioBajadaKbps = 0;
    std::int64_t videoSalidas = 0, videoSalidasActivas = 0, audioSalidas = 0;
    std::array<std::int64_t, 3> capas{0, 0, 0};        ///< capas activas q/h/f
    std::array<std::int64_t, 3> capasTotal{0, 0, 0};   ///< capas publicadas q/h/f
    std::array<double, 3> capasKbps{0, 0, 0};
    std::int64_t videoEntradas = 0, audioEntradas = 0, entradasCortadas = 0;
    double fpsEnviados = 0, fpsRecibidos = 0, fpsDecodificados = 0;
    std::int64_t paquetesRecibidos = 0, paquetesPerdidos = 0;
    double rttSuma = 0;
    std::int64_t rttN = 0;
    double rttMax = 0;
    double jitterSuma = 0;
    std::int64_t jitterN = 0;
    std::int64_t congelamientos = 0;
    double nivelSuma = 0;
    std::int64_t nivelN = 0;
    double ocultamientoSuma = 0; ///< % por stream de audio (se promedia)
    std::int64_t dynacast = 0;
    std::int64_t limitadosCpu = 0, limitadosRed = 0;
    double senalEntradaKbps = 0, senalSalidaKbps = 0;
    double unionMsSuma = 0;
    std::int64_t unionN = 0;
    std::int64_t saltosClave = 0;  ///< modo grabado: claves de entrada mandados (PLI/FIR, capa que se prende, cambio de tasa, fuera de fase, la costura tras otra entrada)
    std::int64_t cambiosTasa = 0;  ///< modo grabado: cambios de tasa grabada por la red
    /// Modo grabado: cuánto se aparta el intervalo entre cuadros entregados de su período
    /// (ms; −1 sin dato). Entre trabajadores se toma el peor.
    double ritmoP50Ms = -1, ritmoP95Ms = -1, ritmoMaxMs = -1;
    std::int64_t sinRespuesta = 0; ///< participantes que no dieron muestra a tiempo (se usó la anterior)
    /// Cuántos participantes suben / reciben video en cada códec (codecSubida/codecBajada
    /// de cada uno; los que todavía no tienen no cuentan).
    std::map<std::string, std::int64_t> codecsSubida, codecsBajada;
    /// Cuántos van por cada camino (MuestraParticipante::camino).
    std::map<std::string, std::int64_t> caminos;
    RetornoRecibido retorno;

    void sumar(const MuestraParticipante& m);
    void sumar(const Totales& o);
    double rttMedio() const { return rttN > 0 ? rttSuma / static_cast<double>(rttN) : -1; }
    double jitterMedio() const { return jitterN > 0 ? jitterSuma / static_cast<double>(jitterN) : -1; }
    double perdidaPct() const {
        const auto t = paquetesRecibidos + paquetesPerdidos;
        return t > 0 ? 100.0 * static_cast<double>(paquetesPerdidos) / static_cast<double>(t) : 0;
    }
    double nivelMedio() const { return nivelN > 0 ? nivelSuma / static_cast<double>(nivelN) : -100; }
    double ocultamientoMedio() const { return audioEntradas > 0 ? ocultamientoSuma / static_cast<double>(audioEntradas) : 0; }
};

/// Lo de la máquina (Sistema.hpp) y de los procesos vigilados.
struct ProcesoVigilado {
    std::string nombre;
    std::uint32_t pid = 0;
    double cpuPct = -1;   ///< % de toda la máquina
    double nucleos = -1;  ///< 1 = un núcleo entero
    double rssMb = -1;
};

struct Interfaz {
    std::string nombre;
    double entradaMbps = 0, salidaMbps = 0;
};

struct MuestraSistema {
    std::string maquina; ///< nombre del host
    std::string rol;     ///< probador, sonda
    int nucleos = 0;
    double cpuPct = -1;       ///< toda la máquina
    double ramUsadaMb = -1, ramTotalMb = -1;
    double redEntradaMbps = -1, redSalidaMbps = -1;
    std::vector<Interfaz> interfaces;
    std::vector<ProcesoVigilado> procesos; ///< el propio primero («probador»)
    double cpuLibrePct() const { return cpuPct >= 0 ? 100.0 - cpuPct : -1; }
};

/// Lo que manda cada trabajador por segundo (y lo que arma el que corre solo).
struct MuestraTrabajador {
    std::string trabajador;
    std::int64_t t = 0; ///< ms desde 1970
    Totales totales;
    MuestraSistema sistema;
    std::vector<MuestraParticipante> participantes; ///< con streams si «detalle»
};

nlohmann::json aJson(const StreamSalida& s);
nlohmann::json aJson(const StreamEntrada& s);
nlohmann::json aJson(const MuestraParticipante& m, bool streams);
nlohmann::json aJson(const Totales& t);
nlohmann::json aJson(const MuestraSistema& s);
nlohmann::json aJson(const MuestraTrabajador& m, bool streams);

Totales totalesDeJson(const nlohmann::json& j);
MuestraSistema sistemaDeJson(const nlohmann::json& j);
MuestraParticipante participanteDeJson(const nlohmann::json& j);
StreamSalida salidaDeJson(const nlohmann::json& j);
StreamEntrada entradaDeJson(const nlohmann::json& j);

/// La etiqueta corta de un códec de getStats a partir del mimeType y el sdpFmtpLine:
/// «H264 42e01f pm1» (profile-level-id y packetization-mode), «VP8», «VP9», «AV1», «opus»…
std::string etiquetaCodec(const std::string& mimeType, const std::string& fmtp);

/// Percentil `p` (0..100) de valores no negativos (los negativos no cuentan). −1 si no hay.
double percentil(std::vector<double> v, double p);

} // namespace hinchada
