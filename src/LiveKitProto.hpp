// ============================================================================
// src/LiveKitProto.hpp — los mensajes de señalización de LiveKit
//
// Contra la definición oficial: github.com/livekit/protocol, protobufs/
// livekit_rtc.proto y livekit_models.proto del commit 46332a036e25 (el que usa
// livekit-server v1.13.11, «@livekit/protocol@1.53.1»). Solo los mensajes y
// campos que un participante usa; el resto se saltea al leer (ver Protobuf.hpp).
// Los números de campo están copiados del .proto: si LiveKit los cambiara
// rompería a todos sus clientes, así que no pasa.
//
// Protocolo de cliente que se anuncia: 17 (el del SDK de JavaScript 2.23).
// ============================================================================
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace hinchada::lk {

inline constexpr int kProtocolo = 17;
inline constexpr int kProtocoloCliente = 2; ///< CLIENT_PROTOCOL_DATA_STREAM_V2

enum TipoPista { kAudio = 0, kVideo = 1, kDatos = 2 };
enum Fuente { kFuenteDesconocida = 0, kCamara = 1, kMicrofono = 2, kPantalla = 3, kPantallaAudio = 4 };
enum Calidad { kBaja = 0, kMedia = 1, kAlta = 2, kApagada = 3 };
enum Destino { kPublicador = 0, kSuscriptor = 1 };
enum EstadoParticipante { kUniendose = 0, kUnido = 1, kActivo = 2, kDesconectado = 3 };
enum AccionSalida { kDesconectar = 0, kReanudar = 1, kReconectar = 2 };

/// La calidad de una capa de simulcast por su rid («q», «h», «f»), como el SDK.
Calidad calidadDeRid(std::string_view rid);
const char* nombreCalidad(int calidad);

// --- Modelos ---------------------------------------------------------------------

struct CapaVideo {
    int calidad = kAlta;
    std::uint32_t ancho = 0, alto = 0, bitrate = 0, ssrc = 0;
    int capaEspacial = 0;
    std::string rid;
};

struct CodecSimulcast { ///< SimulcastCodecInfo (en TrackInfo)
    std::string mime, mid, cid;
    std::vector<CapaVideo> capas;
};

struct Pista { ///< TrackInfo
    std::string sid, nombre, mime, mid, stream;
    int tipo = kAudio;
    int fuente = kFuenteDesconocida;
    bool silenciada = false;
    std::uint32_t ancho = 0, alto = 0;
    std::vector<CapaVideo> capas;
    std::vector<CodecSimulcast> codecs;
};

struct Participante { ///< ParticipantInfo
    std::string sid, identidad, nombre;
    int estado = kUniendose;
    std::vector<Pista> pistas;
    bool publica = false;
};

struct ServidorIce {
    std::vector<std::string> urls;
    std::string usuario, credencial;
};

struct Descripcion { ///< SessionDescription
    std::string tipo, sdp;
    std::uint32_t id = 0;
    std::map<std::string, std::string> midAPista;
};

// --- Lo que manda el servidor (SignalResponse) -----------------------------------

struct RespuestaUnion { ///< JoinResponse
    std::string sala, salaSid;
    Participante yo;
    std::vector<Participante> otros;
    std::vector<ServidorIce> ice;
    bool suscriptorPrimario = false;
    std::string urlAlternativa;
    int pingTimeout = 0, pingIntervalo = 0;
    std::string versionServidor, regionServidor;
    int protocoloServidor = 0;
    std::vector<std::string> codecsPublicables; ///< enabled_publish_codecs (mime)
    bool publicacionRapida = false;
    bool soloRelay = false; ///< client_configuration.force_relay == ENABLED
};

struct CalidadPedida {
    int calidad = kBaja;
    bool habilitada = false;
};

struct CalidadesPorCodec {
    std::string codec;
    std::vector<CalidadPedida> calidades;
};

struct ActualizacionCalidad { ///< SubscribedQualityUpdate (dynacast)
    std::string pista;
    std::vector<CalidadPedida> calidades; ///< el campo viejo (deprecated)
    std::vector<CalidadesPorCodec> porCodec;
};

struct Orador {
    std::string sid;
    float nivel = 0;
    bool activo = false;
};

struct EstadoStream {
    std::string participante, pista;
    bool pausado = false;
};

struct Salida { ///< LeaveRequest
    bool puedeReconectar = false;
    int razon = 0;
    int accion = kDesconectar;
};

struct Respuesta {
    enum class Tipo {
        Desconocida,
        Union,
        Respuesta,  ///< answer del servidor a nuestra offer (publicador)
        Oferta,     ///< offer del servidor (suscriptor, modo de dos conexiones)
        Trickle,
        Participantes,
        PistaPublicada,
        PistaDespublicada,
        Salida,
        Silencio,
        Oradores,
        CalidadConexion,
        EstadoStreams,
        CalidadPedida, ///< dynacast
        PermisoSuscripcion,
        TokenNuevo,
        Pong,
        Reconexion,
        RespuestaSuscripcion,
        RespuestaPedido,
        PistaSuscripta,
        SeccionesMedios,
    };
    Tipo tipo = Tipo::Desconocida;
    std::uint32_t campo = 0; ///< el número de campo del oneof (para lo desconocido)

    RespuestaUnion union_;
    Descripcion descripcion;
    std::string candidato; ///< trickle: candidateInit (JSON)
    int destino = kPublicador;
    bool ultimo = false;
    std::vector<Participante> participantes;
    std::string cid;
    Pista pista;
    std::string pistaSid;
    bool silenciada = false;
    Salida salida;
    std::vector<Orador> oradores;
    std::vector<EstadoStream> streams;
    ActualizacionCalidad calidad;
    std::string token; ///< refresh_token: nunca se imprime
    std::int64_t pongUltimoPing = 0, pongHora = 0;
    std::string error; ///< subscription_response.err / request_response.message
    std::uint32_t pedidoId = 0;
    int razon = 0;
    std::uint32_t audios = 0, videos = 0; ///< media_sections_requirement
};

/// Lee un SignalResponse. Tipo::Desconocida si el oneof es uno que no se usa.
Respuesta leerRespuesta(std::string_view datos);

// --- Lo que se le manda (SignalRequest) ------------------------------------------

struct PedidoPista { ///< AddTrackRequest
    std::string cid, nombre;
    int tipo = kAudio;
    int fuente = kFuenteDesconocida;
    std::uint32_t ancho = 0, alto = 0;
    bool silenciada = false;
    bool sinRed = false;
    std::string codec; ///< simulcast_codecs[0].codec («vp8»)
    std::vector<CapaVideo> capas;
    std::string stream;
};

struct AjustesPista { ///< UpdateTrackSettings
    std::vector<std::string> pistas;
    bool deshabilitada = false;
    int calidad = kAlta;
    std::uint32_t ancho = 0, alto = 0, fps = 0, prioridad = 0;
};

std::string pedidoOferta(const Descripcion& d);
std::string pedidoRespuesta(const Descripcion& d);
std::string pedidoTrickle(const std::string& candidatoJson, int destino, bool ultimo = false);
std::string pedidoAgregarPista(const PedidoPista& p);
std::string pedidoSilencio(const std::string& sid, bool silenciada);
std::string pedidoSuscripcion(const std::vector<std::string>& pistas, bool suscribir);
std::string pedidoAjustes(const AjustesPista& a);
std::string pedidoSalir();
/// Los dos pings, como el SDK: `ping` (viejo) y `ping_req` (con el RTT medido).
std::string pedidoPingViejo(std::int64_t ms);
std::string pedidoPing(std::int64_t ms, std::int64_t rttMs);

// --- La unión ----------------------------------------------------------------------

struct PedidoUnion { ///< JoinRequest (camino /rtc/v1)
    bool autoSuscribir = true;
    bool streamAdaptativo = true;
    std::string version; ///< del programa (client_info.version)
    std::string so;      ///< client_info.os
    Descripcion ofertaPublicador; ///< vacía si no va con la unión
    bool reconectar = false;
    std::string participanteSid;
};

/// `join_request` para /rtc/v1: WrappedJoinRequest sin comprimir, en base64url.
std::string joinRequestBase64(const PedidoUnion& p);
/// Los parámetros de /rtc (camino viejo, dos conexiones) sin el token.
std::string parametrosV0(const PedidoUnion& p);

// --- JSON de candidatos (RTCIceCandidateInit) -----------------------------------------

std::string candidatoAJson(const std::string& candidato, const std::string& mid, int indice);
/// false si no se entiende.
bool candidatoDeJson(const std::string& json, std::string& candidato, std::string& mid, int& indice);

} // namespace hinchada::lk
