// ============================================================================
// tests/test_nucleo.cpp — lo que no necesita libwebrtc: protobuf, mensajes de
// LiveKit, token, WebSocket, opciones, métricas, generadores, credenciales.
// Devuelve 0 si todo pasa.
// ============================================================================
#include "Credenciales.hpp"
#include "Generadores.hpp"
#include "Grabacion.hpp"
#include "H264Lazo.hpp"
#include "Informe.hpp"
#include "Integrantes.hpp"
#include "LiveKitProto.hpp"
#include "Metricas.hpp"
#include "Opciones.hpp"
#include "Plataforma.hpp"
#include "Protobuf.hpp"
#include "Simulcast.hpp"
#include "Sistema.hpp"
#include "Token.hpp"
#include "Ws.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

using namespace hinchada;

static int fallas = 0;
#define CHEQUEAR(c)                                                        \
    do {                                                                   \
        if (!(c)) {                                                        \
            std::fprintf(stderr, "FALLA %s:%d: %s\n", __FILE__, __LINE__, #c); \
            ++fallas;                                                      \
        }                                                                  \
    } while (0)

static std::string hex(const std::string& s) {
    static const char* h = "0123456789abcdef";
    std::string o;
    for (unsigned char c : s) {
        o += h[c >> 4];
        o += h[c & 15];
    }
    return o;
}

static void protobuf() {
    pb::Escritor e;
    e.varint(1, 150);
    CHEQUEAR(hex(e.datos()) == "089601"); // el ejemplo de la documentación de protobuf
    pb::Escritor t;
    t.texto(2, "testing");
    CHEQUEAR(hex(t.datos()) == "120774657374696e67");
    pb::Escritor n;
    n.entero(3, -1);
    pb::Lector l(n.datos());
    pb::Campo c;
    CHEQUEAR(l.siguiente(c) && c.numero == 3 && c.conSigno() == -1);
    pb::Escritor f;
    f.flotante(4, 0.5f);
    pb::Lector lf(f.datos());
    CHEQUEAR(lf.siguiente(c) && c.tipo == pb::k32 && c.flotante() == 0.5f);
    // Roto: largo que se pasa.
    const std::string rotoDatos("\x12\x09hola", 6);
    pb::Lector roto(rotoDatos);
    CHEQUEAR(!roto.siguiente(c) && roto.error());
}

static void livekit() {
    // Un JoinResponse armado a mano, como lo manda el servidor.
    pb::Escritor sala;
    sala.texto(1, "RM_x");
    sala.texto(2, "carga");
    pb::Escritor yo;
    yo.texto(1, "PA_yo");
    yo.texto(2, "carga-0001");
    pb::Escritor pista;
    pista.texto(1, "TR_v");
    pista.varint(2, lk::kVideo);
    pb::Escritor capa;
    capa.varint(1, lk::kAlta);
    capa.varint(2, 1280);
    capa.varint(3, 720);
    capa.texto(7, "f");
    pista.mensaje(10, capa);
    pb::Escritor otro;
    otro.texto(1, "PA_otro");
    otro.texto(2, "carga-0002");
    otro.mensaje(4, pista);
    pb::Escritor ice;
    ice.texto(1, "stun:1.2.3.4:3478");
    pb::Escritor info;
    info.texto(2, "1.13.11");
    info.varint(3, 16);
    pb::Escritor j;
    j.mensaje(1, sala);
    j.mensaje(2, yo);
    j.mensaje(3, otro);
    j.mensaje(5, ice);
    j.varint(6, 1);
    j.varint(10, 15);
    j.varint(11, 5);
    j.mensaje(12, info);
    j.varint(99, 7); // un campo nuevo que no conocemos: se saltea
    pb::Escritor r;
    r.mensaje(1, j);
    const lk::Respuesta resp = lk::leerRespuesta(r.datos());
    CHEQUEAR(resp.tipo == lk::Respuesta::Tipo::Union);
    CHEQUEAR(resp.union_.sala == "carga" && resp.union_.salaSid == "RM_x");
    CHEQUEAR(resp.union_.yo.sid == "PA_yo" && resp.union_.yo.identidad == "carga-0001");
    CHEQUEAR(resp.union_.otros.size() == 1 && resp.union_.otros[0].pistas.size() == 1);
    CHEQUEAR(resp.union_.otros[0].pistas[0].capas.size() == 1 && resp.union_.otros[0].pistas[0].capas[0].rid == "f");
    CHEQUEAR(resp.union_.ice.size() == 1 && resp.union_.ice[0].urls[0] == "stun:1.2.3.4:3478");
    CHEQUEAR(resp.union_.suscriptorPrimario && resp.union_.pingTimeout == 15 && resp.union_.pingIntervalo == 5);
    CHEQUEAR(resp.union_.versionServidor == "1.13.11" && resp.union_.protocoloServidor == 16);

    // SubscribedQualityUpdate (dynacast): f apagada.
    pb::Escritor q1, q2, sc, u, rr;
    q1.varint(1, lk::kBaja);
    q1.varint(2, 1);
    q2.varint(1, lk::kAlta);
    q2.varint(2, 0);
    sc.texto(1, "vp8");
    sc.mensaje(2, q1);
    sc.mensaje(2, q2);
    u.texto(1, "TR_v");
    u.mensaje(3, sc);
    rr.mensaje(14, u);
    const lk::Respuesta d = lk::leerRespuesta(rr.datos());
    CHEQUEAR(d.tipo == lk::Respuesta::Tipo::CalidadPedida && d.calidad.pista == "TR_v");
    CHEQUEAR(d.calidad.porCodec.size() == 1 && d.calidad.porCodec[0].calidades.size() == 2);
    CHEQUEAR(d.calidad.porCodec[0].calidades[0].habilitada && !d.calidad.porCodec[0].calidades[1].habilitada);

    // Un AddTrackRequest se lee como lo escribimos.
    lk::PedidoPista p;
    p.cid = "cid1";
    p.tipo = lk::kVideo;
    p.ancho = 1280;
    p.alto = 720;
    p.codec = "vp8";
    p.capas = {{lk::kBaja, 320, 180, 160000, 0, 0, "q"}, {lk::kAlta, 1280, 720, 1700000, 0, 0, "f"}};
    const std::string add = lk::pedidoAgregarPista(p);
    pb::Campo c;
    pb::Lector la(add);
    CHEQUEAR(la.siguiente(c) && c.numero == 4);
    int capas = 0, codecs = 0;
    pb::Lector lb(c.bytes);
    while (lb.siguiente(c)) {
        if (c.numero == 9) ++capas;
        if (c.numero == 10) ++codecs;
    }
    CHEQUEAR(capas == 2 && codecs == 1);
    CHEQUEAR(lk::calidadDeRid("q") == lk::kBaja && lk::calidadDeRid("h") == lk::kMedia && lk::calidadDeRid("f") == lk::kAlta);

    // Candidatos.
    std::string cand, mid;
    int idx = -1;
    CHEQUEAR(lk::candidatoDeJson(lk::candidatoAJson("candidate:1 1 udp 1 1.2.3.4 5 typ host", "0", 0), cand, mid, idx));
    CHEQUEAR(cand.rfind("candidate:1", 0) == 0 && mid == "0" && idx == 0);
    // La unión por /rtc/v1 va en base64url con relleno escapado.
    lk::PedidoUnion pu;
    pu.version = "x";
    const std::string jr = lk::joinRequestBase64(pu);
    CHEQUEAR(jr.find('=') == std::string::npos && jr.find('+') == std::string::npos);
}

static void token() {
    CHEQUEAR(base64("", false, true).empty());
    CHEQUEAR(base64("f", false, true) == "Zg==");
    CHEQUEAR(base64("fo", false, true) == "Zm8=");
    CHEQUEAR(base64("foo", false, true) == "Zm9v");
    CHEQUEAR(base64("\xfb\xff", true, false) == "-_8");
    CHEQUEAR(codificarUrl("a=b/c") == "a%3Db%2Fc");
    // Un JWT de LiveKit verificado contra el de la referencia (HS256 de "secreto").
    Permisos per;
    per.sala = "carga";
    const std::string t = tokenLiveKit("devkey", "secret", "id1", "id1", per, 3600, 1700000000);
    CHEQUEAR(std::count(t.begin(), t.end(), '.') == 2);
    CHEQUEAR(t.rfind("eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.", 0) == 0);
    // Determinista: misma entrada, mismo token.
    CHEQUEAR(t == tokenLiveKit("devkey", "secret", "id1", "id1", per, 3600, 1700000000));
    CHEQUEAR(t != tokenLiveKit("devkey", "otro", "id1", "id1", per, 3600, 1700000000));
}

static void ws() {
    Url u;
    CHEQUEAR(leerUrl("wss://lk.ejemplo.com/rtc/v1?x=1", u) && u.tls && u.host == "lk.ejemplo.com" && u.puerto == "443" &&
             u.ruta == "/rtc/v1?x=1");
    CHEQUEAR(leerUrl("ws://127.0.0.1:7880", u) && !u.tls && u.puerto == "7880" && u.ruta == "/");
    CHEQUEAR(!leerUrl("ftp://x", u));
    // Un cuadro de cliente enmascarado se desenmascara bien (como si lo leyera el servidor).
    const std::string m = cuadroWs(0x2, std::string(300, 'a'), 0x01020304);
    int op = 0;
    bool fin = false;
    std::string datos;
    CHEQUEAR(leerCuadroWs(m, op, fin, datos) == static_cast<long>(m.size()) && op == 2 && fin && datos == std::string(300, 'a'));
    CHEQUEAR(leerCuadroWs(m.substr(0, 3), op, fin, datos) == 0);
}

static void opciones() {
    int w = 0, h = 0, fps = 0;
    CHEQUEAR(leerResolucion("720p", w, h, fps) && w == 1280 && h == 720 && fps == 30);
    CHEQUEAR(leerResolucion("640x360@15", w, h, fps) && w == 640 && h == 360 && fps == 15);
    CHEQUEAR(std::fabs(leerDuracion("2m") - 120) < 1e-9 && std::fabs(leerDuracion("500ms") - 0.5) < 1e-9);
    CHEQUEAR(leerDuracion("x") < 0);
    CHEQUEAR(leerCantidad("25%", 40) == 10 && leerCantidad("7", 40) == 7);
    const char* argv[] = {"hinchada", "--participantes", "10", "--publicadores", "30%", "--solo-audio", "2",
                          "--vista", "320x180", "--durante", "90s", "--vigilar", "livekit-server", "--vigilar", "ba-gateway"};
    Opciones o;
    std::string err;
    CHEQUEAR(leerOpciones(15, const_cast<char**>(argv), o, err));
    CHEQUEAR(o.grupos.size() == 3 && totalParticipantes(o) == 10);
    CHEQUEAR(o.grupos[0].cantidad == 3 && o.grupos[0].video && o.grupos[1].cantidad == 2 && !o.grupos[1].video);
    CHEQUEAR(o.grupos[2].cantidad == 5 && o.grupos[2].vistaAncho == 320);
    CHEQUEAR(std::fabs(o.duracionS - 90) < 1e-9 && o.vigilar.size() == 2);
    CHEQUEAR(o.rotuloCapa); // prendido por omisión
    const char* sinRotulo[] = {"hinchada", "--rotulo-capa", "no"};
    Opciones o3;
    CHEQUEAR(leerOpciones(3, const_cast<char**>(sinRotulo), o3, err) && !o3.rotuloCapa);
    // El secreto no se acepta por línea de comandos.
    const char* malo[] = {"hinchada", "--secreto", "x"};
    Opciones o2;
    CHEQUEAR(!leerOpciones(3, const_cast<char**>(malo), o2, err));
}

static void metricas() {
    MuestraParticipante a;
    a.estado = "conectado";
    a.subidaKbps = 1000;
    a.rttMs = 10;
    StreamSalida s;
    s.tipo = "video";
    s.rid = "f";
    s.activo = false;
    s.kbps = 0;
    a.salidas.push_back(s);
    s.rid = "q";
    s.activo = true;
    s.kbps = 150;
    a.salidas.push_back(s);
    StreamEntrada e;
    e.tipo = "audio";
    e.paquetes = 90;
    e.perdidos = 10;
    e.nivelDb = -20;
    a.entradas.push_back(e);
    a.codecSubida = "H264 42e01f pm1";
    a.codecBajada = "VP8";
    Totales t;
    t.sumar(a);
    CHEQUEAR(t.codecsSubida.size() == 1 && t.codecsSubida["H264 42e01f pm1"] == 1 && t.codecsBajada["VP8"] == 1);
    CHEQUEAR(t.conectados == 1 && t.capas[2] == 0 && t.capas[0] == 1 && t.capasTotal[2] == 1);
    CHEQUEAR(std::fabs(t.perdidaPct() - 10) < 1e-9 && std::fabs(t.nivelMedio() + 20) < 1e-9);
    Totales u;
    u.sumar(t);
    u.sumar(t);
    CHEQUEAR(u.conectados == 2 && std::fabs(u.subidaKbps - 2000) < 1e-9 && std::fabs(u.rttMedio() - 10) < 1e-9);
    // Ida y vuelta por JSON (lo que viaja del trabajador al coordinador).
    const Totales v = totalesDeJson(aJson(u));
    CHEQUEAR(v.conectados == 2 && v.capas[0] == 2);
    CHEQUEAR(v.codecsSubida.at("H264 42e01f pm1") == 2 && v.codecsBajada.at("VP8") == 2);
    const MuestraParticipante b = participanteDeJson(aJson(a, true));
    CHEQUEAR(b.salidas.size() == 2 && b.entradas.size() == 1 && b.salidas[0].rid == "f");
    CHEQUEAR(b.codecSubida == "H264 42e01f pm1" && b.codecBajada == "VP8");
    // La etiqueta del códec negociado (getStats: mimeType + sdpFmtpLine).
    CHEQUEAR(etiquetaCodec("video/H264", "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e01f") ==
             "H264 42e01f pm1");
    CHEQUEAR(etiquetaCodec("video/H264", "profile-level-id=640C1F") == "H264 640c1f pm0");
    CHEQUEAR(etiquetaCodec("video/VP8", "") == "VP8" && etiquetaCodec("audio/opus", "minptime=10") == "opus");
    CHEQUEAR(etiquetaCodec("", "").empty());
    CHEQUEAR(std::fabs(percentil({1, 2, 3, 4, 5}, 50) - 3) < 1e-9 && percentil({-1}, 50) < 0);
}

static void generadores() {
    GeneradorVideo g(320, 180);
    CuadroI420 c;
    g.cuadro(0, c);
    CHEQUEAR(c.ancho == 320 && c.alto == 180 && c.y.size() == 320u * 180u && c.u.size() == 160u * 90u);
    CuadroI420 d;
    g.cuadro(1, d);
    CHEQUEAR(c.y != d.y); // se mueve
    // El rótulo de la capa: una caja negra en el centro con la definición en blanco, sin
    // color, y no toca nada fuera de la caja (28–72 % del ancho, 30–70 % del alto).
    for (const auto& [w, h] : {std::pair{1280, 720}, std::pair{640, 360}, std::pair{320, 180}}) {
        GeneradorVideo sin(w, h), con(w, h);
        con.rotulo(RotuloCapa::detalle(w, h, 30, 1700));
        CuadroI420 a, b;
        sin.cuadro(5, a);
        con.cuadro(5, b);
        const auto adentro = [&](int x, int y) {
            return x >= w * 28 / 100 - 1 && x <= w * 72 / 100 + 1 && y >= h * 30 / 100 - 1 && y <= h * 70 / 100 + 1;
        };
        bool fuera = true, blanco = false, negro = false;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const std::uint8_t v = b.y[static_cast<std::size_t>(y) * w + x];
                if (!adentro(x, y)) fuera = fuera && v == a.y[static_cast<std::size_t>(y) * w + x];
                else if (v == 235) blanco = true;
                else if (v == 16) negro = true;
            }
        CHEQUEAR(fuera && blanco && negro);
        CHEQUEAR(b.u[static_cast<std::size_t>(h / 4) * (w / 2) + w / 4] == 128 && b.v[static_cast<std::size_t>(h / 4) * (w / 2) + w / 4] == 128);
    }
    CHEQUEAR(RotuloCapa::detalle(640, 360, 20) == "640x360 20fps" && RotuloCapa::detalle(1280, 720, 30, 1700) == "1280x720 30fps 1700k");
    CHEQUEAR(RotuloCapa(16, 9, "x").vacio()); // demasiado chico: nada
    GeneradorAudio a("", false); // el tono continuo
    std::int16_t m[GeneradorAudio::kMuestras10ms];
    a.siguiente(m);
    const double nivel = nivelDbfs(m, GeneradorAudio::kMuestras10ms);
    CHEQUEAR(nivel > -26 && nivel < -16);
}

static void credenciales() {
    const auto dir = std::filesystem::temp_directory_path() / ("hinchada-test-" + std::to_string(std::rand()));
    Credenciales c(dir);
    std::string out, err;
    CHEQUEAR(!c.leer("lk", out));
    CHEQUEAR(c.guardar("lk", "s3cr3t0", &err));
    CHEQUEAR(c.leer("lk", out, &err) && out == "s3cr3t0");
    // En disco no está en claro.
    std::string crudo;
    CHEQUEAR(leerArchivo(dir / "lk.cred", crudo) && crudo.find("s3cr3t0") == std::string::npos);
    // Renombrado no descifra.
    std::filesystem::copy_file(dir / "lk.cred", dir / "otro.cred");
    CHEQUEAR(!c.leer("otro", out));
    CHEQUEAR(!Credenciales::nombreValido("../x") && Credenciales::nombreValido("livekit-propio"));
    std::filesystem::remove_all(dir);
}

static void simulcast() {
    // 720p como el SDK de JavaScript: q 320x180 160k 20 fps, h 640x360 450k 20 fps, f 1280x720 1,7M 30 fps.
    auto c = capasComoElSdk(1280, 720, 30, true, "vp8");
    CHEQUEAR(c.size() == 3);
    CHEQUEAR(c[0].rid == "q" && c[0].ancho == 320 && c[0].alto == 180 && c[0].bps == 160000 && c[0].fps == 20 && c[0].escala == 4);
    CHEQUEAR(c[1].rid == "h" && c[1].ancho == 640 && c[1].bps == 450000 && c[1].fps == 20 && c[1].escala == 2);
    CHEQUEAR(c[2].rid == "f" && c[2].ancho == 1280 && c[2].bps == 1700000 && c[2].fps == 30);
    // 360p: dos capas (q y la original como «h»).
    c = capasComoElSdk(640, 360, 30, true, "vp8");
    CHEQUEAR(c.size() == 2 && c[0].rid == "q" && c[1].rid == "h" && c[1].bps == 450000 && c[1].fps == 20);
    // VP9 baja el bitrate (×0,85) y sin simulcast hay una sola.
    c = capasComoElSdk(1280, 720, 30, false, "vp9");
    CHEQUEAR(c.size() == 1 && c[0].rid.empty() && c[0].bps == 1445000);
    // 4:3.
    c = capasComoElSdk(960, 720, 30, true, "vp8");
    CHEQUEAR(c.size() == 3 && c[0].ancho == 240 && c[2].bps == 1300000);
}

static void locutores() {
    // De a K: en cada instante hablan exactamente K de los N.
    for (std::int64_t ms = 0; ms < 60000; ms += 1700) {
        int n = 0;
        for (int i = 0; i < 20; ++i) n += hablando(i, 20, 3, ms) ? 1 : 0;
        CHEQUEAR(n == 3);
    }
    // A su ritmo: cada uno habla un rato y calla otro; nunca todos a la vez todo el tiempo.
    int hablaron = 0, total = 0;
    for (int i = 0; i < 20; ++i) {
        int si = 0;
        for (std::int64_t ms = 0; ms < 200000; ms += 100) si += hablando(i, 20, 0, ms) ? 1 : 0;
        CHEQUEAR(si > 0 && si < 2000);
        hablaron += si;
        total += 2000;
    }
    CHEQUEAR(hablaron > total / 8 && hablaron < total / 2);
    CHEQUEAR(hablando(5, 20, -1, 12345));
    // La voz tiene pausas (respiros) y suena cuando habla.
    GeneradorAudio voz;
    std::int16_t b[GeneradorAudio::kMuestras10ms];
    int callados = 0, sonando = 0;
    for (int i = 0; i < 1060; ++i) {
        voz.siguiente(b);
        const double db = nivelDbfs(b, GeneradorAudio::kMuestras10ms);
        if (db < -60) ++callados;
        if (db > -35) ++sonando;
    }
    CHEQUEAR(callados > 50 && sonando > 500);
    // El número sobreimpreso cambia el cuadro; el patrón periódico vuelve al principio.
    GeneradorVideo g(320, 180), h(320, 180);
    g.periodico(60);
    h.periodico(60);
    h.numero(7);
    CuadroI420 a, c, d;
    g.cuadro(0, a);
    g.cuadro(60, c);
    h.cuadro(0, d);
    CHEQUEAR(a.y == c.y && a.u == c.u);
    CHEQUEAR(a.y != d.y);
    // Velocidad constante: la caja y la textura avanzan lo mismo en cada par de cuadros,
    // también en la costura (59 → 0); solo cambia el sentido en el rebote.
    for (int n : {60, 80, 120}) {
        GeneradorVideo v(1280, 720);
        v.periodico(n);
        const auto m0 = v.movimiento(0);
        CHEQUEAR(m0.pasoCaja > 0);
        for (int k = 0; k < n; ++k) {
            const auto x = v.movimiento(k), y = v.movimiento(k + 1);
            CHEQUEAR(std::abs(y.bx - x.bx) == m0.pasoCaja);
            CHEQUEAR(y.dx != x.dx);
        }
        CHEQUEAR(v.movimiento(n).bx == m0.bx && v.movimiento(n).by == m0.by && v.movimiento(n).dx == m0.dx);
    }
    // La marca de sincronía: blanca solo en el cuadro 0 del loop.
    GeneradorVideo s(640, 360);
    s.periodico(60);
    s.sincronia(true);
    const auto caja = GeneradorVideo::marcaSincronia(640, 360);
    auto medio = [&](const CuadroI420& q) {
        long suma = 0;
        for (int yy = caja.y; yy < caja.y + caja.h; ++yy)
            for (int xx = caja.x; xx < caja.x + caja.w; ++xx) suma += q.y[static_cast<std::size_t>(yy) * 640 + xx];
        return suma / (caja.w * caja.h);
    };
    s.cuadro(0, a);
    s.cuadro(1, c);
    s.cuadro(59, d);
    CHEQUEAR(medio(a) == 235 && medio(c) == 16 && medio(d) == 16);
    // El audio periódico: la vuelta repite exacto (sin el ruido, que es aleatorio: en el
    // respiro del principio todo es cero salvo el pitido).
    GeneradorAudio loop;
    const std::int64_t largo = 4 * GeneradorAudio::kTasa;
    loop.periodico(largo, true);
    std::vector<std::int16_t> pcm(static_cast<std::size_t>(largo) * 2);
    for (std::size_t i = 0; i < pcm.size(); i += GeneradorAudio::kMuestras10ms) loop.siguiente(&pcm[i]);
    CHEQUEAR(pcm[60] != 0 && std::abs(pcm[60]) <= 32767 / 2 + 1); // el pitido, al principio
    const std::size_t finPitido = GeneradorAudio::kTasa * GeneradorAudio::kPitidoMs / 1000;
    CHEQUEAR(pcm[finPitido + 10] == 0 && pcm[static_cast<std::size_t>(largo) + finPitido + 10] == 0); // respiro
    CHEQUEAR(pcm[static_cast<std::size_t>(largo) + 60] == pcm[60]);
}

static void h264Lazo() {
    using namespace hinchada::h264;
    // Escapar y desescapar: ida y vuelta, sin 00 00 0x en lo escapado.
    const std::vector<std::uint8_t> crudo = {0x65, 0, 0, 0, 0, 0, 1, 0, 0, 3, 0, 0, 2, 7};
    const auto esc = escapar(crudo);
    CHEQUEAR(desescapar(esc.data(), esc.size()) == crudo);
    for (std::size_t i = 0; i + 2 < esc.size(); ++i) CHEQUEAR(!(esc[i] == 0 && esc[i + 1] == 0 && esc[i + 2] <= 2));
    // Un SPS/PPS de baseline como los de VideoToolbox (1280x720, POC tipo 0) y un IDR con un
    // slice mínimo: normalizar y armar la costura.
    const std::vector<std::uint8_t> au = {0, 0, 0, 1, 0x27, 0x42, 0x00, 0x1f, 0xab, 0x40, 0x28, 0x02, 0xdd, 0x37, 0x02, 0x02,
                                          0x02, 0x02, 0, 0, 0, 1, 0x28, 0xce, 0x3c, 0x80};
    Normalizador nz;
    std::vector<std::uint8_t> out;
    std::string err;
    CHEQUEAR(!nz.normalizar(au.data(), au.size(), Rol::Entrada, 0, out, err)); // sin slice
    CHEQUEAR(nz.macrobloques() == 80 * 45);
    const auto cos = nz.costura();
    CHEQUEAR(cos.size() > 6 && cos[4] == 0x21 && (cos[5] & 0xE0) == 0xE0);
    std::vector<std::uint8_t> p = cos;
    CHEQUEAR(ponerFrameNum(p.data(), p.size(), 13));
    CHEQUEAR(((p[5] >> 1) & 15) == 13 && (p[5] & 0xE1) == (cos[5] & 0xE1));
    std::vector<std::uint8_t> idr = {0, 0, 0, 1, 0x65, 0x88};
    CHEQUEAR(!ponerFrameNum(idr.data(), idr.size(), 1)); // un IDR no se toca
}

static void grabacion() {
    Grabacion g;
    g.entradaCadaS = 1;
    g.largoS = 2;
    auto pista = [&](const char* codec, int ancho, int alto, int fps, int kbps) {
        PistaGrabada p;
        p.codec = codec;
        p.ancho = ancho;
        p.alto = alto;
        p.fps = fps;
        p.kbps = kbps;
        p.entradaCada = 2;
        for (int i = 0; i < 4; ++i) {
            CuadroGrabado c;
            c.desde = static_cast<std::uint32_t>(g.datos.size());
            c.largo = 3;
            g.datos.insert(g.datos.end(), {1, 2, static_cast<std::uint8_t>(i)});
            p.cuadros.push_back(c);
            if (i % 2 == 0) {
                c.desde = static_cast<std::uint32_t>(g.datos.size());
                c.clave = true;
                g.datos.insert(g.datos.end(), {9, 9, static_cast<std::uint8_t>(i)});
                p.entradas.push_back(c);
            }
        }
        g.pistas.push_back(p);
    };
    pista("VP8", 1280, 720, 30, 1700);
    pista("VP8", 1280, 720, 30, 800);
    pista("VP8", 320, 180, 15, 150);
    pista("H264", 1280, 720, 30, 1500);
    g.rotulo = true;
    g.sincronia = true;
    CuadroGrabado a;
    a.desde = 0;
    a.largo = 2;
    g.audio.push_back(a);
    const std::string ruta = (std::filesystem::temp_directory_path() / "hinchada-test.hgr").string();
    std::string err;
    CHEQUEAR(g.guardar(ruta, err));
    Grabacion h;
    CHEQUEAR(h.cargar(ruta, err));
    Grabacion indice;
    CHEQUEAR(indice.cargar(ruta, err, /*soloIndice=*/true) && indice.datos.empty() && indice.pistas.size() == 4 && indice.rotulo);
    std::filesystem::remove(ruta);
    CHEQUEAR(h.pistas.size() == 4 && h.audio.size() == 1 && h.datos == g.datos && h.rotulo && h.sincronia);
    CHEQUEAR(h.pistas[0].entradas.size() == 2 && h.pistas[0].entradas[1].clave && !h.pistas[0].cuadros[1].clave);
    CHEQUEAR(h.pistas[0].entradaEn(2) == 1 && h.pistas[0].entradaEn(0) == 0 && h.pistas[0].entradaEn(1) == -1);
    const PistaGrabada* p = h.elegir("vp8", 720, 30, 1700);
    CHEQUEAR(p && p->kbps == 1700);
    p = h.elegir("vp8", 720, 30, 1000); // no entra la de 1700: la de 800
    CHEQUEAR(p && p->kbps == 800);
    p = h.elegir("vp8", 720, 30, 100); // ninguna entra: la más baja
    CHEQUEAR(p && p->kbps == 800);
    p = h.elegir("VP8", 180, 15, 150);
    CHEQUEAR(p && p->alto == 180);
    p = h.elegir("h264", 360, 30, 500); // la única de H.264
    CHEQUEAR(p && p->codec == "H264");
    CHEQUEAR(h.elegir("vp9", 720, 30, 1000) == nullptr);
    CHEQUEAR(h.tasas(h.pistas[1]).size() == 2);
    Grabacion mala;
    CHEQUEAR(!mala.cargar("/no/existe.hgr", err));
}

static void sistema() {
    Sistema s({}, "probador");
    s.medir();
    MuestraSistema m = s.medir();
    CHEQUEAR(m.nucleos > 0 && m.ramTotalMb > 0 && !m.procesos.empty() && m.procesos[0].rssMb > 0);
}

/// Los integrantes de la asamblea: el guion (perfil y línea de comandos), a quién le toca
/// qué, el voto, las credenciales, la foto y el resumen.
static void integrantes() {
    // Porcentajes y proporciones.
    CHEQUEAR(leerPorcentaje("30") == 30 && leerPorcentaje("12.5%") == 12.5 && leerPorcentaje("0") == 0);
    CHEQUEAR(leerPorcentaje("101") < 0 && leerPorcentaje("-1") < 0 && leerPorcentaje("mucho") < 0 && leerPorcentaje("") < 0);
    std::vector<std::pair<std::string, double>> p;
    std::string err;
    CHEQUEAR(leerProporciones("si:60,no:30,abs:10", p, err) && p.size() == 3);
    CHEQUEAR(p[0].first == "afirmativo" && p[1].first == "negativo" && p[2].first == "abstencion" && p[0].second == 60);
    CHEQUEAR(textoProporciones(p) == "afirmativo:60,negativo:30,abstencion:10");
    CHEQUEAR(leerProporciones("azar", p, err) && p.empty() && textoProporciones(p) == "azar");
    CHEQUEAR(!leerProporciones("afirmativo", p, err));
    CHEQUEAR(!leerProporciones("si:-1", p, err));
    CHEQUEAR(!leerProporciones("si:0,no:0", p, err));
    CHEQUEAR(!leerProporciones("si:1,afirmativo:2", p, err)); // la misma opción dos veces

    // El perfil: todas las claves del guion, y que vuelvan iguales por aJson (los trabajadores).
    Opciones o;
    const nlohmann::json perfil = {{"servidor", "integrantes"}, {"integrantes", "/tmp/x.json"}, {"afuera", "20%"},
                                   {"piden-palabra", 50},       {"votan", "80"},              {"voto", "si:2,no:1"},
                                   {"reconectan", 10},          {"pin-errado", 10},           {"pin-errado-intentos", 3},
                                   {"con-usuario", 25},         {"programa", false},          {"fotos", "no"}};
    CHEQUEAR(aplicarPerfil(perfil, o, err));
    CHEQUEAR(o.servidor == "integrantes" && o.integrantesArchivo == "/tmp/x.json");
    CHEQUEAR(o.guion.afueraPct == 20 && o.guion.pidenPalabraPct == 50 && o.guion.votanPct == 80);
    CHEQUEAR(o.guion.voto.size() == 2 && o.guion.voto[0].first == "afirmativo" && o.guion.voto[1].second == 1);
    CHEQUEAR(o.guion.reconectanPct == 10 && o.guion.pinErradoPct == 10 && o.guion.pinErradoIntentos == 3);
    CHEQUEAR(o.guion.conUsuarioPct == 25 && !o.guion.programa && !o.guion.fotos);
    Opciones o2;
    CHEQUEAR(aplicarPerfil(aJson(o), o2, err));
    CHEQUEAR(o2.guion.afueraPct == 20 && o2.guion.voto == o.guion.voto && o2.guion.pinErradoIntentos == 3 && !o2.guion.programa);
    Opciones mal;
    CHEQUEAR(!aplicarPerfil({{"votan", "150"}}, mal, err));
    CHEQUEAR(!aplicarPerfil({{"pin-errado-intentos", 0}}, mal, err));
    CHEQUEAR(!aplicarPerfil({{"voto", "afirmativo"}}, mal, err));
    {
        // Sin el archivo de credenciales no arranca; con él, --participantes queda anotado.
        Opciones sin;
        const char* argv[] = {"hinchada", "--servidor", "integrantes", "--url", "https://127.0.0.1:8789"};
        CHEQUEAR(!leerOpciones(5, const_cast<char**>(argv), sin, err));
        Opciones con;
        const char* argv2[] = {"hinchada", "--servidor", "integrantes", "--url", "https://127.0.0.1:8789",
                               "--integrantes", "x.json", "--participantes", "4", "--votan", "50%"};
        CHEQUEAR(leerOpciones(11, const_cast<char**>(argv2), con, err) && con.pedidos == 4 && con.guion.votanPct == 50);
    }

    // A quién le toca: exacto, parejo y lo mismo siempre.
    for (const int total : {1, 7, 10, 33, 100}) {
        for (const double pct : {0.0, 10.0, 30.0, 50.0, 90.0, 100.0}) {
            int n = 0;
            for (int i = 0; i < total; ++i) n += toca(i, total, pct, 2) ? 1 : 0;
            CHEQUEAR(n == static_cast<int>(std::floor(total * pct / 100.0 + 1e-9)));
        }
    }
    CHEQUEAR(toca(3, 10, 30, 1) == toca(3, 10, 30, 1));
    {
        // Con distinto salto no les toca a los mismos.
        int iguales = 0;
        for (int i = 0; i < 10; ++i) iguales += toca(i, 10, 30, 0) && toca(i, 10, 30, 1) ? 1 : 0;
        CHEQUEAR(iguales < 3);
    }

    // El voto: según las proporciones, entre las que se ofrecen.
    const std::vector<std::string> ofrecidas = {"afirmativo", "negativo", "abstencion"};
    const std::vector<std::pair<std::string, double>> prop = {{"afirmativo", 3}, {"negativo", 1}};
    int si = 0, no = 0, abs = 0;
    for (int k = 0; k < 400; ++k) {
        const std::string v = elegirVoto(prop, ofrecidas, (k + 0.5) / 400.0);
        si += v == "afirmativo";
        no += v == "negativo";
        abs += v == "abstencion";
    }
    CHEQUEAR(si == 300 && no == 100 && abs == 0);
    CHEQUEAR(elegirVoto({}, ofrecidas, 0.0) == "afirmativo" && elegirVoto({}, ofrecidas, 0.99) == "abstencion");
    CHEQUEAR(elegirVoto({{"no_participa", 1}}, ofrecidas, 0.5) == "negativo"); // no se ofrece: parejo
    CHEQUEAR(elegirVoto(prop, {}, 0.5).empty());

    // Las credenciales: del link (con el PIN adentro si vino así), o usuario y contraseña.
    const std::string t(64, 'a');
    CredencialIntegrante c;
    CHEQUEAR(credencialDeJson({{"link", "https://10.0.0.2:8789/sesion/#i=prueba-01&t=" + t}, {"pin", "123456"}}, c));
    CHEQUEAR(c.i == "prueba-01" && c.t == t && c.id == "prueba-01" && c.conLink() && !c.conUsuario());
    CHEQUEAR(credencialDeJson({{"link", "https://x/sesion/#i=a&t=" + t + "&p=000111"}}, c) && c.pin == "000111");
    CHEQUEAR(credencialDeJson({{"id", "b"}, {"usuario", "banca7"}, {"clave", "abcdefghjkmn"}}, c) && c.conUsuario() && !c.conLink());
    CHEQUEAR(!credencialDeJson({{"id", "c"}, {"pin", "1"}}, c));
    std::vector<nlohmann::json> lista;
    CHEQUEAR(!leerIntegrantes({{"integrantes", nlohmann::json::array()}}, lista, err));
    err.clear();
    const nlohmann::json archivo = {{"version", 1},
                                    {"integrantes", nlohmann::json::array({{{"i", "a"}, {"t", t}, {"pin", "1"}}, {{"id", "roto"}}})}};
    CHEQUEAR(leerIntegrantes(archivo, lista, err) && lista.size() == 1 && !err.empty());

    // La foto: un JPEG entero (SOI, JFIF, EOI), chico y distinto para cada uno.
    const std::string f1 = fotoIntegrante(7, "P07"), f2 = fotoIntegrante(8, "P08");
    CHEQUEAR(f1.size() > 500 && f1.size() < 64 * 1024);
    CHEQUEAR(static_cast<unsigned char>(f1[0]) == 0xFF && static_cast<unsigned char>(f1[1]) == 0xD8);
    CHEQUEAR(static_cast<unsigned char>(f1[f1.size() - 2]) == 0xFF && static_cast<unsigned char>(f1[f1.size() - 1]) == 0xD9);
    CHEQUEAR(f1.substr(6, 4) == "JFIF" && f1 != f2);
    CHEQUEAR(jpegGris({}, 0, 0).empty());
    // Para mirarla con un visor: HINCHADA_FOTO_PRUEBA=/ruta/foto.jpg
    if (const char* d = std::getenv("HINCHADA_FOTO_PRUEBA")) escribirArchivo(d, f1);

    // El resumen.
    const std::vector<nlohmann::json> fichas = {
        {{"estado", "habilitado"}, {"entroMs", 200}, {"esperaHabilitacionMs", 4000}, {"lugar", "sala"}, {"pidioPalabra", true},
         {"palabras", 1}, {"palabraTrasMs", 9000}, {"mediosMs", 300},
         {"votos", nlohmann::json::array({{{"numero", 1}, {"opcion", "afirmativo"}, {"ok", true}, {"ackMs", 40},
                                            {"trasAperturaMs", 2000}}})},
         {"cortes", 1}, {"volvioHabilitado", true}},
        {{"estado", "esperando"}, {"entroMs", 300}, {"esperaHabilitacionMs", -1}, {"lugar", "afuera"},
         {"votos", nlohmann::json::array({{{"numero", 1}, {"opcion", "negativo"}, {"ok", false}}})}},
        {{"estado", "bloqueado"}, {"entroMs", -1}, {"bloqueado", true}}};
    const nlohmann::json r = resumenIntegrantes(fichas);
    CHEQUEAR(r["integrantes"] == 3 && r["entraron"] == 2 && r["habilitados"] == 1 && r["esperando"] == 1);
    CHEQUEAR(r["bloqueados"] == 1 && r["afuera"] == 1 && r["pidieronPalabra"] == 1 && r["tuvieronPalabra"] == 1);
    CHEQUEAR(r["votaron"] == 1 && r["votos"] == 1 && r["votosRechazados"] == 1 && r["porOpcion"]["afirmativo"] == 1);
    CHEQUEAR(r["cortesSimulados"] == 1 && r["volvieronHabilitados"] == 1);
    CHEQUEAR(r["latencias"]["esperaHabilitacionS"]["p50"] == 4.0 && r["latencias"]["entrarMs"]["n"] == 2);
    CHEQUEAR(lineaIntegrantes(r).find("2 adentro") != std::string::npos);
}

int main() {
    integrantes();
    protobuf();
    livekit();
    token();
    ws();
    opciones();
    metricas();
    generadores();
    credenciales();
    simulcast();
    grabacion();
    h264Lazo();
    locutores();
    sistema();
    if (fallas == 0) std::printf("test_nucleo: todo bien\n");
    return fallas == 0 ? 0 : 1;
}
