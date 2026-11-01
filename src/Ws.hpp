// ============================================================================
// src/Ws.hpp — clientes WebSocket (ws:// y wss://) para miles de conexiones
//
// Cada participante de la prueba tiene su WebSocket de señalización. Con 2000
// participantes no se puede un hilo por conexión: un solo hilo atiende todas con
// poll() (sockets no bloqueantes; TLS de mbedtls con su BIO no bloqueante). Lo
// lento de abrir (DNS, TCP, TLS, el pedido HTTP de upgrade) lo hace un grupo
// chico de hilos «conectores»; lo abierto pasa al hilo de poll.
//
// Los avisos (abierta, mensaje, cerrada) llegan en el hilo de poll: quien los
// recibe tiene que pasarlos a su hilo y volver rápido.
//
// También un GET HTTP(S) simple y bloqueante (para leer Prometheus).
// ============================================================================
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace hinchada {

struct OpcionesTls {
    std::string cacert;     ///< raíces (PEM); vacío = buscar (ver Ws.cpp)
    bool inseguro = false;  ///< no verificar el certificado (servidor propio con certificado autofirmado)
};

struct Url {
    bool tls = false;
    std::string host, puerto, ruta; ///< ruta incluye la consulta
};
/// ws://, wss://, http://, https://. false si no se entiende.
bool leerUrl(const std::string& texto, Url& u);

class RedWs {
   public:
    using AlAbrir = std::function<void()>;
    using AlMensaje = std::function<void(std::string datos, bool binario)>;
    /// `codigoHttp`: el del rechazo (401, 404…) si no llegó a abrirse; 0 si se
    /// cortó después o no hubo respuesta HTTP. `motivo`: legible (sin secretos).
    using AlCerrar = std::function<void(int codigoHttp, const std::string& motivo)>;

    explicit RedWs(OpcionesTls tls, int conectores = 8);
    ~RedWs();
    RedWs(const RedWs&) = delete;
    RedWs& operator=(const RedWs&) = delete;

    /// Abre en el fondo. Devuelve el id (nunca 0). `alCerrar` se llama siempre
    /// una vez (también si no llegó a abrirse), salvo después de `cerrar`.
    std::uint64_t abrir(const std::string& url, AlAbrir alAbrir, AlMensaje alMensaje, AlCerrar alCerrar);
    /// Encola un mensaje (binario o texto). false si la conexión no existe.
    bool enviar(std::uint64_t id, std::string datos, bool binario = true);
    /// Cierra (manda el cuadro de cierre y suelta). No llama a `alCerrar`.
    void cerrar(std::uint64_t id);

    std::uint64_t bytesEntrada() const { return entrada_.load(); }
    std::uint64_t bytesSalida() const { return salida_.load(); }
    int abiertas() const;

   private:
    struct Impl;
    std::unique_ptr<Impl> d_;
    std::atomic<std::uint64_t> entrada_{0}, salida_{0};
};

/// GET bloqueante. false si no hubo respuesta 2xx (con `error` legible).
bool httpGet(const std::string& url, const OpcionesTls& tls, int timeoutMs, std::string& cuerpo, std::string& error,
             const std::string& autorizacion = {});

/// Un pedido HTTP(S) con cuerpo JSON (vacío: sin cuerpo). Igual que httpGet.
bool httpPedir(const std::string& metodo, const std::string& url, const std::string& json, const OpcionesTls& tls,
               int timeoutMs, std::string& cuerpo, std::string& error, const std::string& autorizacion = {});

/// Un cuadro WebSocket de cliente (enmascarado). Público para los tests.
std::string cuadroWs(int opcode, const std::string& datos, std::uint32_t mascara);

/// Lee un cuadro de servidor (sin máscara) del principio de `buf`. Devuelve los
/// bytes consumidos (0 = falta), o -1 si está roto.
long leerCuadroWs(const std::string& buf, int& opcode, bool& fin, std::string& datos);

} // namespace hinchada
