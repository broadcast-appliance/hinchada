// ============================================================================
// src/Metricas.cpp — ver Metricas.hpp
// ============================================================================
#include "Metricas.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace hinchada {

// Las claves del JSON son los nombres de los campos: el JSONL, el informe y lo que
// viaja entre coordinador y trabajadores usan los mismos.
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(StreamSalida, pista, tipo, rid, activo, kbps, fps, fpsCodificados, ancho,
                                                alto, rttMs, perdidaPct, limitacion, pli, nack, codec)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(StreamEntrada, pista, de, tipo, kbps, fps, fpsDecodificados, ancho, alto,
                                                paquetes, perdidos, jitterMs, congelamientos, nivelDb, ocultamientoPct,
                                                cortado, decodifica, codec, nackEnviados, pliEnviados, bufferMs, edadMs)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(MuestraParticipante, identidad, grupo, estado, subidaKbps, bajadaKbps,
                                                rttMs, bweSalidaKbps, senalRttMs, dynacast, reconexiones, unionMs, error,
                                                codecSubida, codecBajada, camino, primerCuadroMs, salidas, entradas,
                                                integrante)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(RetornoRecibido, nack, pli, bufferMsSuma, bufferN, resoluciones, fpsMin,
                                                primerCuadroMsSuma, primerCuadroN, primerCuadroMsMax, edadAudioMsSuma, edadVideoMsSuma,
                                                edadAudioN, edadVideoN, edadAudioMsMax, edadVideoMsMax)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Totales, objetivo, conectados, conectando, caidos, fallidos, reconexiones,
                                                subidaKbps, bajadaKbps, videoSubidaKbps, audioSubidaKbps,
                                                videoBajadaKbps, audioBajadaKbps, videoSalidas, videoSalidasActivas,
                                                audioSalidas, capas, capasTotal, capasKbps, videoEntradas,
                                                audioEntradas, entradasCortadas, fpsEnviados, fpsRecibidos,
                                                fpsDecodificados, paquetesRecibidos, paquetesPerdidos, rttSuma, rttN,
                                                rttMax, jitterSuma, jitterN, congelamientos, nivelSuma, nivelN,
                                                ocultamientoSuma, dynacast, limitadosCpu, limitadosRed,
                                                senalEntradaKbps, senalSalidaKbps, unionMsSuma, unionN, saltosClave, cambiosTasa,
                                                ritmoP50Ms, ritmoP95Ms, ritmoMaxMs,
                                                sinRespuesta, codecsSubida, codecsBajada, caminos, retorno)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(ProcesoVigilado, nombre, pid, cpuPct, nucleos, rssMb)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Interfaz, nombre, entradaMbps, salidaMbps)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(MuestraSistema, maquina, rol, nucleos, cpuPct, ramUsadaMb, ramTotalMb,
                                                redEntradaMbps, redSalidaMbps, interfaces, procesos)

void Totales::sumar(const MuestraParticipante& m) {
    ++objetivo;
    if (m.estado == "conectado") ++conectados;
    else if (m.estado == "conectando" || m.estado == "reconectando" || m.estado == "esperando" ||
             m.estado == "sin-respuesta")
        ++conectando;
    else if (m.estado == "caido") ++caidos;
    else if (m.estado == "fallido") ++fallidos;
    reconexiones += m.reconexiones;
    subidaKbps += m.subidaKbps;
    bajadaKbps += m.bajadaKbps;
    if (m.rttMs >= 0) {
        rttSuma += m.rttMs;
        ++rttN;
        rttMax = std::max(rttMax, m.rttMs);
    }
    dynacast += m.dynacast;
    if (m.unionMs >= 0) {
        unionMsSuma += m.unionMs;
        ++unionN;
    }
    if (!m.codecSubida.empty()) ++codecsSubida[m.codecSubida];
    if (!m.codecBajada.empty()) ++codecsBajada[m.codecBajada];
    if (!m.camino.empty()) ++caminos[m.camino];
    if (m.primerCuadroMs >= 0) {
        retorno.primerCuadroMsSuma += m.primerCuadroMs;
        ++retorno.primerCuadroN;
        retorno.primerCuadroMsMax = std::max(retorno.primerCuadroMsMax, m.primerCuadroMs);
    }
    for (const StreamSalida& s : m.salidas) {
        if (s.tipo == "audio") {
            ++audioSalidas;
            audioSubidaKbps += s.kbps;
            continue;
        }
        ++videoSalidas;
        videoSubidaKbps += s.kbps;
        fpsEnviados += s.fps;
        const int c = s.rid == "f" ? 2 : s.rid == "h" ? 1 : s.rid == "q" ? 0 : 2;
        ++capasTotal[static_cast<std::size_t>(c)];
        if (s.activo) {
            ++videoSalidasActivas;
            ++capas[static_cast<std::size_t>(c)];
        }
        capasKbps[static_cast<std::size_t>(c)] += s.kbps;
        if (s.limitacion == "cpu") ++limitadosCpu;
        else if (s.limitacion == "bandwidth") ++limitadosRed;
    }
    for (const StreamEntrada& e : m.entradas) {
        paquetesRecibidos += e.paquetes;
        paquetesPerdidos += std::max<std::int64_t>(0, e.perdidos);
        if (e.jitterMs >= 0) {
            jitterSuma += e.jitterMs;
            ++jitterN;
        }
        if (e.cortado) ++entradasCortadas;
        if (e.edadMs >= 0) {
            const bool audio = e.tipo == "audio";
            (audio ? retorno.edadAudioMsSuma : retorno.edadVideoMsSuma) += e.edadMs;
            ++(audio ? retorno.edadAudioN : retorno.edadVideoN);
            double& mx = audio ? retorno.edadAudioMsMax : retorno.edadVideoMsMax;
            mx = std::max(mx, e.edadMs);
        }
        if (e.tipo == "audio") {
            ++audioEntradas;
            audioBajadaKbps += e.kbps;
            ocultamientoSuma += e.ocultamientoPct;
            if (e.nivelDb > -100) {
                nivelSuma += e.nivelDb;
                ++nivelN;
            }
            continue;
        }
        ++videoEntradas;
        videoBajadaKbps += e.kbps;
        fpsRecibidos += e.fps;
        retorno.nack += e.nackEnviados;
        retorno.pli += e.pliEnviados;
        if (e.bufferMs >= 0) {
            retorno.bufferMsSuma += e.bufferMs;
            ++retorno.bufferN;
        }
        if (e.ancho > 0 && e.alto > 0) ++retorno.resoluciones[std::to_string(e.ancho) + "x" + std::to_string(e.alto)];
        retorno.fpsMin = retorno.fpsMin < 0 ? e.fps : std::min(retorno.fpsMin, e.fps);
        fpsDecodificados += e.fpsDecodificados;
        congelamientos += e.congelamientos;
    }
}

void Totales::sumar(const Totales& o) {
    objetivo += o.objetivo;
    conectados += o.conectados;
    conectando += o.conectando;
    caidos += o.caidos;
    fallidos += o.fallidos;
    reconexiones += o.reconexiones;
    subidaKbps += o.subidaKbps;
    bajadaKbps += o.bajadaKbps;
    videoSubidaKbps += o.videoSubidaKbps;
    audioSubidaKbps += o.audioSubidaKbps;
    videoBajadaKbps += o.videoBajadaKbps;
    audioBajadaKbps += o.audioBajadaKbps;
    videoSalidas += o.videoSalidas;
    videoSalidasActivas += o.videoSalidasActivas;
    audioSalidas += o.audioSalidas;
    for (std::size_t i = 0; i < 3; ++i) {
        capas[i] += o.capas[i];
        capasTotal[i] += o.capasTotal[i];
        capasKbps[i] += o.capasKbps[i];
    }
    videoEntradas += o.videoEntradas;
    audioEntradas += o.audioEntradas;
    entradasCortadas += o.entradasCortadas;
    fpsEnviados += o.fpsEnviados;
    fpsRecibidos += o.fpsRecibidos;
    fpsDecodificados += o.fpsDecodificados;
    paquetesRecibidos += o.paquetesRecibidos;
    paquetesPerdidos += o.paquetesPerdidos;
    rttSuma += o.rttSuma;
    rttN += o.rttN;
    rttMax = std::max(rttMax, o.rttMax);
    jitterSuma += o.jitterSuma;
    jitterN += o.jitterN;
    congelamientos += o.congelamientos;
    nivelSuma += o.nivelSuma;
    nivelN += o.nivelN;
    ocultamientoSuma += o.ocultamientoSuma;
    dynacast += o.dynacast;
    limitadosCpu += o.limitadosCpu;
    limitadosRed += o.limitadosRed;
    senalEntradaKbps += o.senalEntradaKbps;
    senalSalidaKbps += o.senalSalidaKbps;
    unionMsSuma += o.unionMsSuma;
    unionN += o.unionN;
    saltosClave += o.saltosClave;
    cambiosTasa += o.cambiosTasa;
    ritmoP50Ms = std::max(ritmoP50Ms, o.ritmoP50Ms);
    ritmoP95Ms = std::max(ritmoP95Ms, o.ritmoP95Ms);
    ritmoMaxMs = std::max(ritmoMaxMs, o.ritmoMaxMs);
    sinRespuesta += o.sinRespuesta;
    for (const auto& [k, v] : o.codecsSubida) codecsSubida[k] += v;
    for (const auto& [k, v] : o.codecsBajada) codecsBajada[k] += v;
    for (const auto& [k, v] : o.caminos) caminos[k] += v;
    retorno.nack += o.retorno.nack;
    retorno.pli += o.retorno.pli;
    retorno.bufferMsSuma += o.retorno.bufferMsSuma;
    retorno.bufferN += o.retorno.bufferN;
    for (const auto& [k, v] : o.retorno.resoluciones) retorno.resoluciones[k] += v;
    if (o.retorno.fpsMin >= 0) retorno.fpsMin = retorno.fpsMin < 0 ? o.retorno.fpsMin : std::min(retorno.fpsMin, o.retorno.fpsMin);
    retorno.primerCuadroMsSuma += o.retorno.primerCuadroMsSuma;
    retorno.primerCuadroN += o.retorno.primerCuadroN;
    retorno.primerCuadroMsMax = std::max(retorno.primerCuadroMsMax, o.retorno.primerCuadroMsMax);
    retorno.edadAudioMsSuma += o.retorno.edadAudioMsSuma;
    retorno.edadVideoMsSuma += o.retorno.edadVideoMsSuma;
    retorno.edadAudioN += o.retorno.edadAudioN;
    retorno.edadVideoN += o.retorno.edadVideoN;
    retorno.edadAudioMsMax = std::max(retorno.edadAudioMsMax, o.retorno.edadAudioMsMax);
    retorno.edadVideoMsMax = std::max(retorno.edadVideoMsMax, o.retorno.edadVideoMsMax);
}

std::string etiquetaCodec(const std::string& mimeType, const std::string& fmtp) {
    const std::size_t barra = mimeType.find('/');
    std::string n = barra == std::string::npos ? mimeType : mimeType.substr(barra + 1);
    if (n.empty()) return {};
    std::string mayus = n;
    for (char& c : mayus) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (mayus != "H264") return mayus == "OPUS" || mayus == "RED" ? n : mayus;
    // «a=fmtp»: «clave=valor;clave=valor».
    const auto valor = [&](const std::string& clave) {
        std::size_t p = 0;
        while (p < fmtp.size()) {
            const std::size_t fin = std::min(fmtp.find(';', p), fmtp.size());
            std::string par = fmtp.substr(p, fin - p);
            while (!par.empty() && par.front() == ' ') par.erase(par.begin());
            if (par.rfind(clave + "=", 0) == 0) return par.substr(clave.size() + 1);
            p = fin + 1;
        }
        return std::string();
    };
    std::string e = "H264";
    std::string pl = valor("profile-level-id");
    for (char& c : pl) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (!pl.empty()) e += " " + pl;
    const std::string pm = valor("packetization-mode");
    e += " pm" + (pm.empty() ? std::string("0") : pm); // sin el parámetro, el modo es 0 (RFC 6184)
    return e;
}

nlohmann::json aJson(const StreamSalida& s) { return s; }
nlohmann::json aJson(const StreamEntrada& s) { return s; }
nlohmann::json aJson(const Totales& t) { return t; }
nlohmann::json aJson(const MuestraSistema& s) { return s; }

nlohmann::json aJson(const MuestraParticipante& m, bool streams) {
    nlohmann::json j = m;
    if (!streams) {
        j.erase("salidas");
        j.erase("entradas");
    }
    return j;
}

nlohmann::json aJson(const MuestraTrabajador& m, bool streams) {
    nlohmann::json ps = nlohmann::json::array();
    for (const auto& p : m.participantes) ps.push_back(aJson(p, streams));
    return {{"trabajador", m.trabajador},
            {"t", m.t},
            {"totales", m.totales},
            {"sistema", m.sistema},
            {"participantes", std::move(ps)}};
}

Totales totalesDeJson(const nlohmann::json& j) { return j.get<Totales>(); }
MuestraSistema sistemaDeJson(const nlohmann::json& j) { return j.get<MuestraSistema>(); }
MuestraParticipante participanteDeJson(const nlohmann::json& j) { return j.get<MuestraParticipante>(); }
StreamSalida salidaDeJson(const nlohmann::json& j) { return j.get<StreamSalida>(); }
StreamEntrada entradaDeJson(const nlohmann::json& j) { return j.get<StreamEntrada>(); }

double percentil(std::vector<double> v, double p) {
    v.erase(std::remove_if(v.begin(), v.end(), [](double x) { return x < 0 || !std::isfinite(x); }), v.end());
    if (v.empty()) return -1;
    std::sort(v.begin(), v.end());
    const double pos = std::clamp(p, 0.0, 100.0) / 100.0 * static_cast<double>(v.size() - 1);
    const auto a = static_cast<std::size_t>(pos);
    const std::size_t b = std::min(a + 1, v.size() - 1);
    return v[a] + (v[b] - v[a]) * (pos - static_cast<double>(a));
}

} // namespace hinchada
