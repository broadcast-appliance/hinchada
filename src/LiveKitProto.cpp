// ============================================================================
// src/LiveKitProto.cpp — ver LiveKitProto.hpp
//
// Los números de campo de cada mensaje van al lado, con el nombre del .proto.
// ============================================================================
#include "LiveKitProto.hpp"

#include "Protobuf.hpp"
#include "Token.hpp"

#include <nlohmann/json.hpp>

namespace hinchada::lk {
namespace {

using pb::Campo;
using pb::Escritor;
using pb::Lector;

CapaVideo leerCapa(std::string_view d) {
    CapaVideo c;
    Lector l(d);
    Campo f;
    while (l.siguiente(f)) {
        switch (f.numero) {
            case 1: c.calidad = static_cast<int>(f.entero); break;       // quality
            case 2: c.ancho = static_cast<std::uint32_t>(f.entero); break; // width
            case 3: c.alto = static_cast<std::uint32_t>(f.entero); break;  // height
            case 4: c.bitrate = static_cast<std::uint32_t>(f.entero); break;
            case 5: c.ssrc = static_cast<std::uint32_t>(f.entero); break;
            case 6: c.capaEspacial = static_cast<int>(f.conSigno()); break;
            case 7: c.rid = f.texto(); break;
            default: break;
        }
    }
    return c;
}

Escritor escribirCapa(const CapaVideo& c) {
    Escritor e;
    e.varintSi(1, static_cast<std::uint64_t>(c.calidad));
    e.varintSi(2, c.ancho);
    e.varintSi(3, c.alto);
    e.varintSi(4, c.bitrate);
    e.varintSi(5, c.ssrc);
    e.textoSi(7, c.rid);
    return e;
}

CodecSimulcast leerCodec(std::string_view d) { // SimulcastCodecInfo
    CodecSimulcast c;
    Lector l(d);
    Campo f;
    while (l.siguiente(f)) {
        switch (f.numero) {
            case 1: c.mime = f.texto(); break;
            case 2: c.mid = f.texto(); break;
            case 3: c.cid = f.texto(); break;
            case 4: c.capas.push_back(leerCapa(f.bytes)); break;
            default: break;
        }
    }
    return c;
}

Pista leerPista(std::string_view d) { // TrackInfo
    Pista p;
    Lector l(d);
    Campo f;
    while (l.siguiente(f)) {
        switch (f.numero) {
            case 1: p.sid = f.texto(); break;
            case 2: p.tipo = static_cast<int>(f.entero); break;
            case 3: p.nombre = f.texto(); break;
            case 4: p.silenciada = f.entero != 0; break;
            case 5: p.ancho = static_cast<std::uint32_t>(f.entero); break;
            case 6: p.alto = static_cast<std::uint32_t>(f.entero); break;
            case 9: p.fuente = static_cast<int>(f.entero); break;
            case 10: p.capas.push_back(leerCapa(f.bytes)); break;
            case 11: p.mime = f.texto(); break;
            case 12: p.mid = f.texto(); break;
            case 13: p.codecs.push_back(leerCodec(f.bytes)); break;
            case 17: p.stream = f.texto(); break;
            default: break;
        }
    }
    return p;
}

Participante leerParticipante(std::string_view d) { // ParticipantInfo
    Participante p;
    Lector l(d);
    Campo f;
    while (l.siguiente(f)) {
        switch (f.numero) {
            case 1: p.sid = f.texto(); break;
            case 2: p.identidad = f.texto(); break;
            case 3: p.estado = static_cast<int>(f.entero); break;
            case 4: p.pistas.push_back(leerPista(f.bytes)); break;
            case 9: p.nombre = f.texto(); break;
            case 13: p.publica = f.entero != 0; break;
            default: break;
        }
    }
    return p;
}

ServidorIce leerIce(std::string_view d) {
    ServidorIce s;
    Lector l(d);
    Campo f;
    while (l.siguiente(f)) {
        if (f.numero == 1) s.urls.push_back(f.texto());
        else if (f.numero == 2) s.usuario = f.texto();
        else if (f.numero == 3) s.credencial = f.texto();
    }
    return s;
}

Descripcion leerDescripcion(std::string_view d) {
    Descripcion s;
    Lector l(d);
    Campo f;
    while (l.siguiente(f)) {
        switch (f.numero) {
            case 1: s.tipo = f.texto(); break;
            case 2: s.sdp = f.texto(); break;
            case 3: s.id = static_cast<std::uint32_t>(f.entero); break;
            case 4: { // map<string,string>: entradas {1: clave, 2: valor}
                std::string k, v;
                Lector e(f.bytes);
                Campo g;
                while (e.siguiente(g)) {
                    if (g.numero == 1) k = g.texto();
                    else if (g.numero == 2) v = g.texto();
                }
                s.midAPista[k] = v;
                break;
            }
            default: break;
        }
    }
    return s;
}

Escritor escribirDescripcion(const Descripcion& d) {
    Escritor e;
    e.textoSi(1, d.tipo);
    e.textoSi(2, d.sdp);
    e.varintSi(3, d.id);
    for (const auto& [k, v] : d.midAPista) {
        Escritor m;
        m.texto(1, k);
        m.texto(2, v);
        e.mensaje(4, m);
    }
    return e;
}

std::string leerSalaNombre(std::string_view d, std::string& sid) { // Room
    std::string nombre;
    Lector l(d);
    Campo f;
    while (l.siguiente(f)) {
        if (f.numero == 1) sid = f.texto();
        else if (f.numero == 2) nombre = f.texto();
    }
    return nombre;
}

RespuestaUnion leerUnion(std::string_view d) { // JoinResponse
    RespuestaUnion u;
    Lector l(d);
    Campo f;
    while (l.siguiente(f)) {
        switch (f.numero) {
            case 1: u.sala = leerSalaNombre(f.bytes, u.salaSid); break;
            case 2: u.yo = leerParticipante(f.bytes); break;
            case 3: u.otros.push_back(leerParticipante(f.bytes)); break;
            case 4: u.versionServidor = f.texto(); break;
            case 5: u.ice.push_back(leerIce(f.bytes)); break;
            case 6: u.suscriptorPrimario = f.entero != 0; break;
            case 7: u.urlAlternativa = f.texto(); break;
            case 8: { // ClientConfiguration { force_relay = 5 (ClientConfigSetting: ENABLED = 2) }
                Lector c(f.bytes);
                Campo g;
                while (c.siguiente(g))
                    if (g.numero == 5) u.soloRelay = g.entero == 2;
                break;
            }
            case 9: u.regionServidor = f.texto(); break;
            case 10: u.pingTimeout = static_cast<int>(f.entero); break;
            case 11: u.pingIntervalo = static_cast<int>(f.entero); break;
            case 12: { // ServerInfo { version = 2, protocol = 3, region = 4 }
                Lector c(f.bytes);
                Campo g;
                while (c.siguiente(g)) {
                    if (g.numero == 2) u.versionServidor = g.texto();
                    else if (g.numero == 3) u.protocoloServidor = static_cast<int>(g.entero);
                    else if (g.numero == 4) u.regionServidor = g.texto();
                }
                break;
            }
            case 14: { // Codec { mime = 1 }
                Lector c(f.bytes);
                Campo g;
                while (c.siguiente(g))
                    if (g.numero == 1) u.codecsPublicables.push_back(g.texto());
                break;
            }
            case 15: u.publicacionRapida = f.entero != 0; break;
            default: break;
        }
    }
    return u;
}

void leerCalidades(std::string_view d, std::vector<CalidadPedida>& out) {
    CalidadPedida q;
    Lector l(d);
    Campo f;
    while (l.siguiente(f)) {
        if (f.numero == 1) q.calidad = static_cast<int>(f.entero);
        else if (f.numero == 2) q.habilitada = f.entero != 0;
    }
    out.push_back(q);
}

ActualizacionCalidad leerCalidad(std::string_view d) { // SubscribedQualityUpdate
    ActualizacionCalidad a;
    Lector l(d);
    Campo f;
    while (l.siguiente(f)) {
        if (f.numero == 1) {
            a.pista = f.texto();
        } else if (f.numero == 2) {
            leerCalidades(f.bytes, a.calidades);
        } else if (f.numero == 3) { // SubscribedCodec { codec = 1, qualities = 2 }
            CalidadesPorCodec c;
            Lector e(f.bytes);
            Campo g;
            while (e.siguiente(g)) {
                if (g.numero == 1) c.codec = g.texto();
                else if (g.numero == 2) leerCalidades(g.bytes, c.calidades);
            }
            a.porCodec.push_back(std::move(c));
        }
    }
    return a;
}

std::string envolver(std::uint32_t campo, const Escritor& m) { // SignalRequest { oneof message }
    Escritor e;
    e.mensaje(campo, m);
    return e.datos();
}

} // namespace

Calidad calidadDeRid(std::string_view rid) {
    if (rid == "f") return kAlta;
    if (rid == "h") return kMedia;
    return kBaja; // «q» y sin rid
}

const char* nombreCalidad(int calidad) {
    switch (calidad) {
        case kBaja: return "q";
        case kMedia: return "h";
        case kAlta: return "f";
        default: return "-";
    }
}

Respuesta leerRespuesta(std::string_view datos) {
    Respuesta r;
    Lector l(datos);
    Campo f;
    using T = Respuesta::Tipo;
    while (l.siguiente(f)) {
        r.campo = f.numero;
        switch (f.numero) {
            case 1: r.tipo = T::Union; r.union_ = leerUnion(f.bytes); break;
            case 2: r.tipo = T::Respuesta; r.descripcion = leerDescripcion(f.bytes); break;
            case 3: r.tipo = T::Oferta; r.descripcion = leerDescripcion(f.bytes); break;
            case 4: { // TrickleRequest
                r.tipo = T::Trickle;
                Lector e(f.bytes);
                Campo g;
                while (e.siguiente(g)) {
                    if (g.numero == 1) r.candidato = g.texto();
                    else if (g.numero == 2) r.destino = static_cast<int>(g.entero);
                    else if (g.numero == 3) r.ultimo = g.entero != 0;
                }
                break;
            }
            case 5: { // ParticipantUpdate
                r.tipo = T::Participantes;
                Lector e(f.bytes);
                Campo g;
                while (e.siguiente(g))
                    if (g.numero == 1) r.participantes.push_back(leerParticipante(g.bytes));
                break;
            }
            case 6: { // TrackPublishedResponse
                r.tipo = T::PistaPublicada;
                Lector e(f.bytes);
                Campo g;
                while (e.siguiente(g)) {
                    if (g.numero == 1) r.cid = g.texto();
                    else if (g.numero == 2) r.pista = leerPista(g.bytes);
                }
                break;
            }
            case 8: { // LeaveRequest
                r.tipo = T::Salida;
                Lector e(f.bytes);
                Campo g;
                while (e.siguiente(g)) {
                    if (g.numero == 1) r.salida.puedeReconectar = g.entero != 0;
                    else if (g.numero == 2) r.salida.razon = static_cast<int>(g.entero);
                    else if (g.numero == 3) r.salida.accion = static_cast<int>(g.entero);
                }
                break;
            }
            case 9: { // MuteTrackRequest
                r.tipo = T::Silencio;
                Lector e(f.bytes);
                Campo g;
                while (e.siguiente(g)) {
                    if (g.numero == 1) r.pistaSid = g.texto();
                    else if (g.numero == 2) r.silenciada = g.entero != 0;
                }
                break;
            }
            case 10: { // SpeakersChanged { SpeakerInfo { sid, level, active } }
                r.tipo = T::Oradores;
                Lector e(f.bytes);
                Campo g;
                while (e.siguiente(g)) {
                    if (g.numero != 1) continue;
                    Orador o;
                    Lector s(g.bytes);
                    Campo h;
                    while (s.siguiente(h)) {
                        if (h.numero == 1) o.sid = h.texto();
                        else if (h.numero == 2) o.nivel = h.flotante();
                        else if (h.numero == 3) o.activo = h.entero != 0;
                    }
                    r.oradores.push_back(std::move(o));
                }
                break;
            }
            case 11: r.tipo = T::Participantes; break; // RoomUpdate: no se usa
            case 12: r.tipo = T::CalidadConexion; break;
            case 13: { // StreamStateUpdate { StreamStateInfo { participant_sid, track_sid, state } }
                r.tipo = T::EstadoStreams;
                Lector e(f.bytes);
                Campo g;
                while (e.siguiente(g)) {
                    if (g.numero != 1) continue;
                    EstadoStream s;
                    Lector x(g.bytes);
                    Campo h;
                    while (x.siguiente(h)) {
                        if (h.numero == 1) s.participante = h.texto();
                        else if (h.numero == 2) s.pista = h.texto();
                        else if (h.numero == 3) s.pausado = h.entero == 1;
                    }
                    r.streams.push_back(std::move(s));
                }
                break;
            }
            case 14: r.tipo = T::CalidadPedida; r.calidad = leerCalidad(f.bytes); break;
            case 15: r.tipo = T::PermisoSuscripcion; break;
            case 16: r.tipo = T::TokenNuevo; r.token = f.texto(); break;
            case 17: { // TrackUnpublishedResponse
                r.tipo = T::PistaDespublicada;
                Lector e(f.bytes);
                Campo g;
                while (e.siguiente(g))
                    if (g.numero == 1) r.pistaSid = g.texto();
                break;
            }
            case 18: r.tipo = T::Pong; r.pongUltimoPing = f.conSigno(); break;
            case 19: r.tipo = T::Reconexion; break;
            case 20: { // Pong
                r.tipo = T::Pong;
                Lector e(f.bytes);
                Campo g;
                while (e.siguiente(g)) {
                    if (g.numero == 1) r.pongUltimoPing = g.conSigno();
                    else if (g.numero == 2) r.pongHora = g.conSigno();
                }
                break;
            }
            case 21: { // SubscriptionResponse { track_sid, err }
                r.tipo = T::RespuestaSuscripcion;
                Lector e(f.bytes);
                Campo g;
                while (e.siguiente(g)) {
                    if (g.numero == 1) r.pistaSid = g.texto();
                    else if (g.numero == 2) r.razon = static_cast<int>(g.entero);
                }
                break;
            }
            case 22: { // RequestResponse { request_id, reason, message }
                r.tipo = T::RespuestaPedido;
                Lector e(f.bytes);
                Campo g;
                while (e.siguiente(g)) {
                    if (g.numero == 1) r.pedidoId = static_cast<std::uint32_t>(g.entero);
                    else if (g.numero == 2) r.razon = static_cast<int>(g.entero);
                    else if (g.numero == 3) r.error = g.texto();
                }
                break;
            }
            case 23: { // TrackSubscribed { track_sid }
                r.tipo = T::PistaSuscripta;
                Lector e(f.bytes);
                Campo g;
                while (e.siguiente(g))
                    if (g.numero == 1) r.pistaSid = g.texto();
                break;
            }
            case 25: { // MediaSectionsRequirement { num_audios, num_videos }
                r.tipo = T::SeccionesMedios;
                Lector e(f.bytes);
                Campo g;
                while (e.siguiente(g)) {
                    if (g.numero == 1) r.audios = static_cast<std::uint32_t>(g.entero);
                    else if (g.numero == 2) r.videos = static_cast<std::uint32_t>(g.entero);
                }
                break;
            }
            default: r.tipo = T::Desconocida; break;
        }
    }
    return r;
}

// --- Pedidos (SignalRequest: offer=1, answer=2, trickle=3, add_track=4, mute=5,
//     subscription=6, track_setting=7, leave=8, ping=14, ping_req=16) ------------------

std::string pedidoOferta(const Descripcion& d) { return envolver(1, escribirDescripcion(d)); }
std::string pedidoRespuesta(const Descripcion& d) { return envolver(2, escribirDescripcion(d)); }

std::string pedidoTrickle(const std::string& candidatoJson, int destino, bool ultimo) {
    Escritor t;
    t.texto(1, candidatoJson);
    t.varintSi(2, static_cast<std::uint64_t>(destino));
    if (ultimo) t.booleano(3, true);
    return envolver(3, t);
}

std::string pedidoAgregarPista(const PedidoPista& p) {
    Escritor e;
    e.textoSi(1, p.cid);
    e.textoSi(2, p.nombre);
    e.varintSi(3, static_cast<std::uint64_t>(p.tipo));
    e.varintSi(4, p.ancho);
    e.varintSi(5, p.alto);
    if (p.silenciada) e.booleano(6, true);
    e.varintSi(8, static_cast<std::uint64_t>(p.fuente));
    for (const CapaVideo& c : p.capas) e.mensaje(9, escribirCapa(c));
    if (!p.codec.empty()) { // SimulcastCodec { codec = 1, cid = 2, layers = 4 }
        Escritor sc;
        sc.texto(1, p.codec);
        sc.texto(2, p.cid);
        for (const CapaVideo& c : p.capas) sc.mensaje(4, escribirCapa(c));
        e.mensaje(10, sc);
    }
    if (p.sinRed) e.booleano(13, true);
    e.textoSi(15, p.stream);
    return envolver(4, e);
}

std::string pedidoSilencio(const std::string& sid, bool silenciada) {
    Escritor e;
    e.texto(1, sid);
    e.booleano(2, silenciada);
    return envolver(5, e);
}

std::string pedidoSuscripcion(const std::vector<std::string>& pistas, bool suscribir) {
    Escritor e;
    for (const auto& s : pistas) e.texto(1, s);
    e.booleano(2, suscribir);
    return envolver(6, e);
}

std::string pedidoAjustes(const AjustesPista& a) {
    Escritor e;
    for (const auto& s : a.pistas) e.texto(1, s);
    if (a.deshabilitada) e.booleano(3, true);
    e.varintSi(4, static_cast<std::uint64_t>(a.calidad));
    e.varintSi(5, a.ancho);
    e.varintSi(6, a.alto);
    e.varintSi(7, a.fps);
    e.varintSi(8, a.prioridad);
    return envolver(7, e);
}

std::string pedidoSalir() {
    Escritor e;
    e.booleano(1, false);
    e.varint(2, 1); // DisconnectReason.CLIENT_INITIATED
    return envolver(8, e);
}

std::string pedidoPingViejo(std::int64_t ms) {
    Escritor e;
    e.entero(14, ms);
    return e.datos();
}

std::string pedidoPing(std::int64_t ms, std::int64_t rttMs) {
    Escritor p;
    p.entero(1, ms);
    if (rttMs > 0) p.entero(2, rttMs);
    return envolver(16, p);
}

std::string joinRequestBase64(const PedidoUnion& p) {
    Escritor info; // ClientInfo
    info.varint(1, 10); // SDK.CPP: un cliente nativo de libwebrtc
    info.textoSi(2, p.version);
    info.varint(3, kProtocolo);
    info.textoSi(4, p.so);
    info.texto(6, "hinchada");
    info.varint(12, kProtocoloCliente);

    Escritor ajustes; // ConnectionSettings
    ajustes.booleano(1, p.autoSuscribir);
    ajustes.booleano(2, p.streamAdaptativo);

    Escritor j; // JoinRequest
    j.mensaje(1, info);
    j.mensaje(2, ajustes);
    if (!p.ofertaPublicador.sdp.empty()) j.mensaje(6, escribirDescripcion(p.ofertaPublicador));
    if (p.reconectar) j.booleano(7, true);
    j.textoSi(9, p.participanteSid);

    Escritor w; // WrappedJoinRequest { compression = NONE (0), join_request = 2 }
    w.texto(2, j.datos());
    // Go lo lee con base64.URLEncoding: con relleno («=»), que en la URL va escapado.
    return codificarUrl(base64Url(w.datos(), true));
}

std::string parametrosV0(const PedidoUnion& p) {
    std::string q = "auto_subscribe=";
    q += p.autoSuscribir ? "1" : "0";
    q += "&sdk=cpp&version=" + (p.version.empty() ? std::string("0") : p.version);
    q += "&protocol=" + std::to_string(kProtocolo);
    q += "&client_protocol=" + std::to_string(kProtocoloCliente);
    if (!p.so.empty()) q += "&os=" + p.so;
    if (p.streamAdaptativo) q += "&adaptive_stream=1";
    if (p.reconectar) {
        q += "&reconnect=1";
        if (!p.participanteSid.empty()) q += "&sid=" + p.participanteSid;
    }
    return q;
}

std::string candidatoAJson(const std::string& candidato, const std::string& mid, int indice) {
    nlohmann::json j = {{"candidate", candidato}, {"sdpMid", mid}, {"sdpMLineIndex", indice}};
    return j.dump();
}

bool candidatoDeJson(const std::string& json, std::string& candidato, std::string& mid, int& indice) {
    const auto j = nlohmann::json::parse(json, nullptr, false);
    if (!j.is_object() || !j.contains("candidate") || !j["candidate"].is_string()) return false;
    candidato = j["candidate"].get<std::string>();
    mid = j.contains("sdpMid") && j["sdpMid"].is_string() ? j["sdpMid"].get<std::string>() : std::string();
    indice = j.contains("sdpMLineIndex") && j["sdpMLineIndex"].is_number_integer() ? j["sdpMLineIndex"].get<int>() : 0;
    return true;
}

} // namespace hinchada::lk
