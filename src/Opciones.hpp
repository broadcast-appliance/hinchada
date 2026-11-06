// ============================================================================
// src/Opciones.hpp — qué prueba correr (línea de comandos y perfil JSON)
//
// Todo se puede dar por línea de comandos o en un perfil JSON (--perfil), con las
// mismas claves que las opciones sin los guiones («participantes», «video»…); lo
// de la línea de comandos pisa al perfil. Los grupos (roles con proporciones,
// distintas vistas, etc.) van en el perfil; la línea de comandos arma hasta tres
// grupos (publicadores, solo audio, suscriptores). Ver README.md.
//
// El secreto de LiveKit NUNCA va acá: se lee de una variable de entorno
// (--secreto-env, por defecto LIVEKIT_API_SECRET) o del almacén de credenciales
// cifrado (--credencial), y se guarda en memoria aparte (Secreto).
// ============================================================================
#pragma once

#include "Ws.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace hinchada {

struct Grupo {
    std::string nombre;
    int cantidad = 0;
    bool video = true;
    bool audio = true;
    int ancho = 1280, alto = 720, fps = 30;
    bool simulcast = true;
    /// H.264 «constrained baseline» (42e01f, packetization-mode 1): el que prefiere el gateway
    /// (VideoToolbox / Media Foundation). Donde no hay codificador H.264 (Linux, Windows: la
    /// libwebrtc sin OpenH264) va VP8 y se avisa. «vp8» sigue para comparar.
    std::string codec = "h264";
    /// "todos", "ninguno" o un número (cuántos publicadores ve cada uno).
    std::string suscribir = "todos";
    /// Lo que pide ver de cada video (stream adaptativo): 0×0 = el tamaño publicado.
    int vistaAncho = 0, vistaAlto = 0;
    /// Gateway: la calidad que el operador le pide al invitado («720p», «360p»).
    std::string calidad = "720p";
};

/// Lo que hacen los integrantes de la asamblea (--servidor integrantes): cuántos de cada
/// cosa, en % del total. A quién le toca cada cosa sale del número de cada uno (toca(),
/// Integrantes.hpp): es igual en todas las corridas y en todos los procesos, y el % es
/// exacto (30 % de 10 son 3).
struct Guion {
    double afueraPct = 0;          ///< dicen estar afuera (solo con credenciales de prueba)
    double pidenPalabraPct = 30;   ///< piden la palabra una vez habilitados
    double votanPct = 90;          ///< votan cuando hay una votación abierta
    /// Cómo votan: id de la opción -> proporción («afirmativo:60,negativo:30,abstencion:10»).
    /// Vacío = al azar, parejo entre las que ofrece la votación.
    std::vector<std::pair<std::string, double>> voto;
    double reconectanPct = 10;     ///< se les corta la red una vez y vuelven
    double pinErradoPct = 0;       ///< entran primero con el PIN (o la contraseña) errado
    int pinErradoIntentos = 5;     ///< cuántas veces: con 5 (el tope del gateway) quedan bloqueados
    double conUsuarioPct = 0;      ///< entran con usuario y contraseña en vez del link y el PIN
    bool programa = true;          ///< habilitados, reciben el programa (la vista de la página)
    bool fotos = true;             ///< mandan la foto de su cámara (1 por s esperando, cada 3 s habilitados)
};

struct Limites { ///< cuándo una rampa encontró el techo
    double cpuLibreMin = 10;     ///< % de CPU libre del probador (o del servidor si se mide)
    double perdidaMax = 5;       ///< % de paquetes perdidos
    double decodificadosMin = 80; ///< % de cuadros decodificados sobre recibidos
    double fallidosMax = 5;       ///< % de participantes que no conectan
};

struct Opciones {
    std::string comando = "correr"; ///< correr, coordinar, trabajar, sonda, clave, token, ayuda
    std::string subcomando;         ///< para «clave»: guardar, borrar

    // Servidor
    std::string servidor = "livekit"; ///< livekit | gateway | integrantes (la sesión remota del gateway)
    /// --servidor integrantes: el JSON con la credencial de cada integrante (lo arma la app:
    /// Asamblea → Conexiones remotas → Prueba de asamblea). Ver Integrantes.hpp.
    std::string integrantesArchivo;
    Guion guion;
    std::string url;                  ///< ws(s)://host:puerto (LiveKit) o https://host:puerto (gateway)
    std::string sala = "carga";
    std::string apiKey;
    std::string secretoEnv = "LIVEKIT_API_SECRET";
    std::string credencial;        ///< nombre en el almacén cifrado
    std::string credencialesDir;   ///< carpeta del almacén (vacío: la del bundle o al lado del programa)
    std::string livekitCamino = "auto"; ///< auto (v1 y si no, v0), v1 (una conexión), v0 (dos)
    std::string tokenEnv;          ///< gateway: variable con el token de invitado (o el PIN)
    OpcionesTls tls;
    /// Gateway: entrar por el TURN de la caja como un invitado que viene por pinggy
    /// (assets/web/comun/ice.js): los servidores de GET /api/ice y política «relay».
    /// «udp», «tcp» o «mezcla:PCT» (PCT % de los invitados por TCP, el resto por UDP); vacío = directo.
    std::string turn;
    /// Reemplaza el host de las URL del TURN que da /api/ice (p. ej. 127.0.0.1); vacío = el que viene.
    std::string turnHost;

    // Qué se manda y cómo
    std::string modo = "real";     ///< real (cada uno codifica) | compartido (una codificación por capa) | grabado (bytes ya codificados en loop)
    double decodificar = -1;       ///< % de los videos recibidos que se decodifican (−1: 100, o 5 en modo grabado)
    std::string grabadoArchivo;    ///< modo grabado y «grabar»: el archivo (vacío: grabado.hgr al lado del programa)
    double entradaCadaS = 0.5;     ///< grabar (--clave-cada): un clave de ENTRADA cada tanto de fase (no van en el loop: ver README)
    double largoGrabadoS = 4;      ///< grabar: cuánto dura el loop (múltiplo de 0,4 s; el patrón es periódico: no se nota la vuelta)
    double claveMax = 3;           ///< grabar: tope de cada clave, en cuadros promedio de la tasa (0: sin tope)
    bool sincronia = false;        ///< grabar y modo grabado: destello y pitido una vez por vuelta (desfase audio/video)
    std::vector<std::string> codecsGrabar = {"vp8", "h264"};
    int numeros = 40;              ///< grabar: invitados con su número sobreimpreso (0: ninguno)
    std::vector<std::string> codecsNumeros = {"vp8", "h264"}; ///< grabar: en qué codecs van las variantes con número
    int hablan = 0;                ///< audio: −1 todos siempre; 0 cada uno a su ritmo; K de a K por vez
    bool voz = true;               ///< audio sintético: una voz con frases (si no, un tono continuo)
    bool decodificarAudio = true;
    /// Cada capa de video con su definición en números grandes en el centro («720p») y abajo
    /// «1280x720 30fps» (RotuloCapa): en los tres modos (en el grabado, adentro del .hgr).
    bool rotuloCapa = true;
    std::string videoArchivo;      ///< .y4m
    std::string audioArchivo;      ///< .wav
    std::vector<Grupo> grupos;
    int pedidos = 0;               ///< lo que se dio en --participantes (0: no se dio)
    std::string prefijo = "carga"; ///< de las identidades: carga-0001…

    // Tiempos
    double duracionS = 120;
    double entradaCadaMs = 100;    ///< entre la entrada de un participante y la siguiente
    int rampaPaso = 0;             ///< 0 = sin rampa
    double rampaCadaS = 30;
    Limites limites;

    // Escala
    int fabricas = 0;              ///< PeerConnectionFactory por proceso (0 = según núcleos)
    int porProceso = 0;            ///< participantes por proceso (0 = el defecto de la plataforma)
    int procesos = 0;              ///< procesos locales (0 = los que hagan falta)

    // Medición y salida
    std::vector<std::string> vigilar; ///< nombres de procesos a medir (livekit-server, ba-gateway…)
    std::string prometheus;           ///< URL de /metrics del servidor
    std::string salida;               ///< carpeta del informe (vacío: ./carga-<fecha>)
    bool detalle = false;             ///< cada stream en el JSONL
    int mostrar = 6;                  ///< streams que se muestran en consola
    bool silencioso = false;

    // Coordinación
    std::string coordinador;          ///< host:puerto (trabajar, sonda)
    int puerto = 7890;                ///< el del coordinador
    int trabajadores = 0;             ///< coordinar: cuántos esperar (además de los locales)
    std::string nombre;               ///< del trabajador o la sonda (vacío: el host)
    std::string claveCoordinacion;    ///< para que no se sume cualquiera (variable HINCHADA_CLAVE)
    bool abierto = false;             ///< correr: aceptar sondas de otras máquinas (si no, solo 127.0.0.1)
};

/// Lee la línea de comandos (y el perfil, si hay). false con `error`.
bool leerOpciones(int argc, char** argv, Opciones& o, std::string& error);
/// Aplica un perfil JSON (mismas claves que las opciones). false con `error`.
bool aplicarPerfil(const nlohmann::json& j, Opciones& o, std::string& error);
/// El perfil completo (para el informe y para pasárselo a los trabajadores).
nlohmann::json aJson(const Opciones& o);
nlohmann::json aJson(const Grupo& g);

/// «2m», «90s», «1h», «500ms» o un número (segundos). −1 si no se entiende.
double leerDuracion(const std::string& s);
/// «720p», «360p», «1280x720», «1280x720@30». false si no se entiende.
bool leerResolucion(const std::string& s, int& ancho, int& alto, int& fps);
/// «10», «25%» sobre `total`.
int leerCantidad(const std::string& s, int total);
/// Un porcentaje («30», «30%»), entre 0 y 100. −1 si no se entiende.
double leerPorcentaje(const std::string& s);
/// «afirmativo:60,negativo:30,abstencion:10» (también «si», «no», «abs») o «azar» (vacío).
/// false con `error`.
bool leerProporciones(const std::string& s, std::vector<std::pair<std::string, double>>& out, std::string& error);
/// Lo contrario de leerProporciones (para el perfil de los trabajadores y el informe).
std::string textoProporciones(const std::vector<std::pair<std::string, double>>& p);

std::string ayuda();

/// El total de participantes de todos los grupos.
int totalParticipantes(const Opciones& o);

/// El secreto de la API de LiveKit, de la variable de entorno o del almacén
/// cifrado. Nunca se imprime ni se escribe en claro.
class Secreto {
   public:
    /// false con `error` (sin el valor).
    bool cargar(const Opciones& o, std::string& error);
    const std::string& valor() const { return v_; }
    bool vacio() const { return v_.empty(); }
    ~Secreto();

   private:
    std::string v_;
};

/// La carpeta del almacén de credenciales: --credenciales o «credenciales» al
/// lado del programa.
std::string carpetaCredenciales(const Opciones& o);

} // namespace hinchada
