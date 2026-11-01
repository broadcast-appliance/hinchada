// ============================================================================
// src/Ws.cpp — ver Ws.hpp
// ============================================================================
#include "Ws.hpp"

#include "Token.hpp"
#include "Plataforma.hpp"

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <psa/crypto.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <map>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using PollFd = WSAPOLLFD;
static int sondear(PollFd* f, unsigned long n, int ms) { return WSAPoll(f, n, ms); }
#else
#include <poll.h>
using PollFd = pollfd;
static int sondear(PollFd* f, unsigned long n, int ms) { return ::poll(f, static_cast<nfds_t>(n), ms); }
#endif

namespace hinchada {
namespace {

std::string errorTls(int codigo) {
    char buf[160] = {0};
    mbedtls_strerror(codigo, buf, sizeof buf);
    return buf;
}

/// Las raíces de certificados: una sola vez por proceso.
struct Raices {
    std::mutex mu;
    bool intentado = false, ok = false;
    mbedtls_x509_crt crt;

    bool cargar(const std::string& pedido) {
        std::lock_guard<std::mutex> l(mu);
        if (intentado) return ok;
        intentado = true;
        mbedtls_x509_crt_init(&crt);
        std::vector<std::string> donde;
        if (!pedido.empty()) donde.push_back(pedido);
        // Al lado del programa (viaja en el paquete).
        donde.push_back((carpetaPrograma() / "cacert.pem").string());
        // Del sistema solo si falta el propio (son datos, no código).
        for (const char* s : {"/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt",
                              "/etc/ssl/cert.pem"})
            donde.emplace_back(s);
        for (const std::string& p : donde) {
            std::error_code ec;
            if (!std::filesystem::exists(p, ec)) continue;
            if (mbedtls_x509_crt_parse_file(&crt, p.c_str()) >= 0 && crt.version != 0) return ok = true;
            if (!pedido.empty() && p == pedido) break; // la pedida no sirve: no seguir con otras en silencio
        }
        return ok = false;
    }
};
Raices& raices() {
    static Raices r;
    return r;
}

/// Una conexión TCP o TLS. Bloqueante mientras conecta; después, no bloqueante.
struct Socket {
    mbedtls_net_context net;
    bool tls = false;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_entropy_context entropia;

    Socket() { mbedtls_net_init(&net); }
    ~Socket() {
        if (tls) {
            mbedtls_ssl_close_notify(&ssl);
            mbedtls_ssl_free(&ssl);
            mbedtls_ssl_config_free(&conf);
            mbedtls_ctr_drbg_free(&drbg);
            mbedtls_entropy_free(&entropia);
        }
        mbedtls_net_free(&net);
    }

    bool abrir(const Url& u, const OpcionesTls& o, int timeoutMs, std::string& err) {
        const int r = mbedtls_net_connect(&net, u.host.c_str(), u.puerto.c_str(), MBEDTLS_NET_PROTO_TCP);
        if (r != 0) {
            err = "no se pudo conectar a " + u.host + ":" + u.puerto + " (" + errorTls(r) + ")";
            return false;
        }
        if (!u.tls) return true;
        static std::once_flag psa;
        std::call_once(psa, []() { psa_crypto_init(); }); // el TLS 1.3 de mbedtls usa PSA
        tls = true;
        mbedtls_ssl_init(&ssl);
        mbedtls_ssl_config_init(&conf);
        mbedtls_ctr_drbg_init(&drbg);
        mbedtls_entropy_init(&entropia);
        const char* pers = "hinchada";
        if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropia, reinterpret_cast<const unsigned char*>(pers),
                                  8) != 0 ||
            mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                        MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
            err = "no se pudo preparar TLS";
            return false;
        }
        if (o.inseguro) {
            mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_NONE);
        } else {
            if (!raices().cargar(o.cacert)) {
                err = "sin raíces de certificados (cacert.pem al lado del programa, --ca, o --inseguro)";
                return false;
            }
            mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_REQUIRED);
            mbedtls_ssl_conf_ca_chain(&conf, &raices().crt, nullptr);
        }
        mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &drbg);
        mbedtls_ssl_conf_read_timeout(&conf, static_cast<std::uint32_t>(timeoutMs));
        if (mbedtls_ssl_setup(&ssl, &conf) != 0 || mbedtls_ssl_set_hostname(&ssl, u.host.c_str()) != 0) {
            err = "no se pudo preparar TLS";
            return false;
        }
        mbedtls_ssl_set_bio(&ssl, &net, mbedtls_net_send, nullptr, mbedtls_net_recv_timeout);
        int h = 0;
        while ((h = mbedtls_ssl_handshake(&ssl)) != 0) {
            if (h == MBEDTLS_ERR_SSL_WANT_READ || h == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
            const std::uint32_t flags = mbedtls_ssl_get_verify_result(&ssl);
            if (flags != 0 && !o.inseguro) {
                char info[256] = {0};
                mbedtls_x509_crt_verify_info(info, sizeof info, "", flags);
                err = "certificado de " + u.host + " no válido: " + info;
            } else {
                err = "TLS con " + u.host + " falló: " + errorTls(h);
            }
            return false;
        }
        return true;
    }

    /// Bloqueante: todo o error.
    bool escribirTodo(const std::string& d) {
        std::size_t n = 0;
        while (n < d.size()) {
            const int r = escribir(d.data() + n, d.size() - n);
            if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
            if (r <= 0) return false;
            n += static_cast<std::size_t>(r);
        }
        return true;
    }
    int escribir(const char* d, std::size_t n) {
        const auto* p = reinterpret_cast<const unsigned char*>(d);
        return tls ? mbedtls_ssl_write(&ssl, p, n) : mbedtls_net_send(&net, p, n);
    }
    /// >0 leídos; 0 fin; WANT_READ/WANT_WRITE; <0 error.
    int leer(char* buf, std::size_t n, int timeoutMs) {
        auto* p = reinterpret_cast<unsigned char*>(buf);
        if (tls) {
            int r = mbedtls_ssl_read(&ssl, p, n);
#ifdef MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET
            while (r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) r = mbedtls_ssl_read(&ssl, p, n);
#endif
            if (r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return 0;
            return r;
        }
        if (timeoutMs >= 0) return mbedtls_net_recv_timeout(&net, p, n, static_cast<std::uint32_t>(timeoutMs));
        return mbedtls_net_recv(&net, p, n);
    }
    void noBloqueante() {
        mbedtls_net_set_nonblock(&net);
        if (tls) mbedtls_ssl_set_bio(&ssl, &net, mbedtls_net_send, mbedtls_net_recv, nullptr);
    }
};

/// Lee la respuesta HTTP hasta el fin de la cabecera. `resto`: lo que vino detrás.
bool leerCabecera(Socket& s, int timeoutMs, int& codigo, std::string& cabecera, std::string& resto, std::string& err) {
    const auto hasta = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    std::string buf;
    char tmp[4096];
    while (true) {
        const std::size_t fin = buf.find("\r\n\r\n");
        if (fin != std::string::npos) {
            cabecera = buf.substr(0, fin);
            resto = buf.substr(fin + 4);
            break;
        }
        if (buf.size() > 65536 || std::chrono::steady_clock::now() > hasta) {
            err = "respuesta HTTP incompleta";
            return false;
        }
        const int r = s.leer(tmp, sizeof tmp, timeoutMs);
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        if (r == MBEDTLS_ERR_SSL_TIMEOUT) {
            err = "el servidor no respondió";
            return false;
        }
        if (r <= 0) {
            err = buf.empty() ? "el servidor cerró sin responder" : "respuesta HTTP cortada";
            return false;
        }
        buf.append(tmp, static_cast<std::size_t>(r));
    }
    const std::size_t sp = cabecera.find(' ');
    codigo = sp == std::string::npos ? 0 : std::atoi(cabecera.c_str() + sp + 1);
    return codigo > 0;
}

std::string minusculas(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::size_t largoContenido(const std::string& cabecera) {
    const std::string m = minusculas(cabecera);
    const std::size_t p = m.find("\r\ncontent-length:");
    return p == std::string::npos ? std::string::npos : static_cast<std::size_t>(std::atoll(m.c_str() + p + 17));
}

/// El cuerpo (corto) de una respuesta: hasta Content-Length, el cierre o 64 KB.
std::string leerCuerpo(Socket& s, const std::string& cabecera, std::string ya, int timeoutMs, std::size_t tope) {
    const std::size_t largo = largoContenido(cabecera);
    char tmp[4096];
    const auto hasta = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while ((largo == std::string::npos || ya.size() < largo) && ya.size() < tope &&
           std::chrono::steady_clock::now() < hasta) {
        const int r = s.leer(tmp, sizeof tmp, timeoutMs);
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        if (r <= 0) break;
        ya.append(tmp, static_cast<std::size_t>(r));
    }
    if (largo != std::string::npos && ya.size() > largo) ya.resize(largo);
    return ya;
}

std::string recortar(std::string s, std::size_t n = 200) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    if (s.size() > n) s = s.substr(0, n) + "…";
    return s;
}

} // namespace

bool leerUrl(const std::string& texto, Url& u) {
    std::size_t p = 0;
    if (texto.rfind("wss://", 0) == 0) {
        u.tls = true;
        p = 6;
    } else if (texto.rfind("ws://", 0) == 0) {
        u.tls = false;
        p = 5;
    } else if (texto.rfind("https://", 0) == 0) {
        u.tls = true;
        p = 8;
    } else if (texto.rfind("http://", 0) == 0) {
        u.tls = false;
        p = 7;
    } else {
        return false;
    }
    const std::size_t barra = texto.find_first_of("/?", p);
    const std::string hp = texto.substr(p, barra == std::string::npos ? std::string::npos : barra - p);
    u.ruta = barra == std::string::npos ? "/" : texto.substr(barra);
    if (!u.ruta.empty() && u.ruta[0] == '?') u.ruta = "/" + u.ruta;
    const std::size_t dos = hp.rfind(':');
    if (dos != std::string::npos && hp.find(']') == std::string::npos) {
        u.host = hp.substr(0, dos);
        u.puerto = hp.substr(dos + 1);
    } else {
        u.host = hp;
        u.puerto = u.tls ? "443" : "80";
    }
    if (u.host.size() > 2 && u.host.front() == '[' && u.host.back() == ']') u.host = u.host.substr(1, u.host.size() - 2);
    return !u.host.empty();
}

std::string cuadroWs(int opcode, const std::string& datos, std::uint32_t mascara) {
    std::string f;
    f.push_back(static_cast<char>(0x80 | (opcode & 0x0F)));
    const std::uint64_t n = datos.size();
    if (n < 126) {
        f.push_back(static_cast<char>(0x80 | n));
    } else if (n < 65536) {
        f.push_back(static_cast<char>(0x80 | 126));
        f.push_back(static_cast<char>((n >> 8) & 0xFF));
        f.push_back(static_cast<char>(n & 0xFF));
    } else {
        f.push_back(static_cast<char>(0x80 | 127));
        for (int i = 7; i >= 0; --i) f.push_back(static_cast<char>((n >> (8 * i)) & 0xFF));
    }
    unsigned char m[4] = {static_cast<unsigned char>(mascara >> 24), static_cast<unsigned char>(mascara >> 16),
                          static_cast<unsigned char>(mascara >> 8), static_cast<unsigned char>(mascara)};
    f.append(reinterpret_cast<const char*>(m), 4);
    const std::size_t base = f.size();
    f.append(datos);
    for (std::size_t i = 0; i < datos.size(); ++i) f[base + i] = static_cast<char>(f[base + i] ^ m[i & 3]);
    return f;
}

long leerCuadroWs(const std::string& buf, int& opcode, bool& fin, std::string& datos) {
    if (buf.size() < 2) return 0;
    const auto b0 = static_cast<std::uint8_t>(buf[0]);
    const auto b1 = static_cast<std::uint8_t>(buf[1]);
    fin = (b0 & 0x80) != 0;
    opcode = b0 & 0x0F;
    const bool enmascarado = (b1 & 0x80) != 0;
    std::uint64_t n = b1 & 0x7F;
    std::size_t p = 2;
    if (n == 126) {
        if (buf.size() < 4) return 0;
        n = (static_cast<std::uint64_t>(static_cast<std::uint8_t>(buf[2])) << 8) | static_cast<std::uint8_t>(buf[3]);
        p = 4;
    } else if (n == 127) {
        if (buf.size() < 10) return 0;
        n = 0;
        for (int i = 0; i < 8; ++i) n = (n << 8) | static_cast<std::uint8_t>(buf[2 + i]);
        p = 10;
        if (n > (1ull << 31)) return -1;
    }
    unsigned char m[4] = {0, 0, 0, 0};
    if (enmascarado) {
        if (buf.size() < p + 4) return 0;
        for (int i = 0; i < 4; ++i) m[i] = static_cast<unsigned char>(buf[p + i]);
        p += 4;
    }
    if (buf.size() < p + n) return 0;
    datos.assign(buf, p, static_cast<std::size_t>(n));
    if (enmascarado)
        for (std::size_t i = 0; i < datos.size(); ++i) datos[i] = static_cast<char>(datos[i] ^ m[i & 3]);
    return static_cast<long>(p + n);
}

// ============================================================================

struct RedWs::Impl {
    RedWs* yo = nullptr;
    OpcionesTls tls;

    struct Pedido {
        std::uint64_t id = 0;
        std::string url;
        AlAbrir alAbrir;
        AlMensaje alMensaje;
        AlCerrar alCerrar;
    };
    struct Conexion {
        std::uint64_t id = 0;
        std::unique_ptr<Socket> s;
        std::string entrada, salida, mensaje;
        int opMensaje = 0;
        AlMensaje alMensaje;
        AlCerrar alCerrar;
        bool muerta = false;
    };
    struct Orden {
        enum class Tipo { Alta, Enviar, Cerrar } tipo;
        std::uint64_t id = 0;
        std::unique_ptr<Conexion> nueva;
        std::string datos;
    };

    std::mutex mu;
    std::condition_variable cv;
    std::deque<Pedido> pendientes;
    std::vector<Orden> ordenes;
    std::map<std::uint64_t, bool> cancelados; // cerrar() mientras conectaba
    bool parar = false;
    std::vector<std::thread> conectores;
    std::thread bucle;
    std::atomic<std::uint64_t> proximo{1};
    std::atomic<int> abiertas{0};
    std::mt19937 azar{std::random_device{}()};
    std::mutex azarMu;

    std::uint32_t mascara() {
        std::lock_guard<std::mutex> l(azarMu);
        return static_cast<std::uint32_t>(azar());
    }

    void conectar(Pedido p) {
        Url u;
        if (!leerUrl(p.url, u)) {
            p.alCerrar(0, "URL no válida");
            return;
        }
        auto s = std::make_unique<Socket>();
        std::string err;
        if (!s->abrir(u, tls, 10000, err)) {
            if (!cancelado(p.id)) p.alCerrar(0, err);
            return;
        }
        std::string clave;
        {
            std::lock_guard<std::mutex> l(azarMu);
            std::string crudo(16, '\0');
            for (char& c : crudo) c = static_cast<char>(azar() & 0xFF);
            clave = base64(crudo, false, true);
        }
        const std::string host = u.host.find(':') != std::string::npos ? "[" + u.host + "]" : u.host;
        const std::string pedido = "GET " + u.ruta + " HTTP/1.1\r\nHost: " + host + ":" + u.puerto +
                                   "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: " + clave +
                                   "\r\nSec-WebSocket-Version: 13\r\nUser-Agent: hinchada\r\n\r\n";
        if (!s->escribirTodo(pedido)) {
            if (!cancelado(p.id)) p.alCerrar(0, "no se pudo mandar el pedido de WebSocket");
            return;
        }
        int codigo = 0;
        std::string cabecera, resto;
        if (!leerCabecera(*s, 15000, codigo, cabecera, resto, err)) {
            if (!cancelado(p.id)) p.alCerrar(0, err);
            return;
        }
        if (codigo != 101) {
            const std::string cuerpo = leerCuerpo(*s, cabecera, resto, 2000, 4096);
            if (!cancelado(p.id)) p.alCerrar(codigo, recortar(cuerpo.empty() ? cabecera : cuerpo));
            return;
        }
        s->noBloqueante();
        auto c = std::make_unique<Conexion>();
        c->id = p.id;
        c->s = std::move(s);
        c->entrada = std::move(resto);
        c->alMensaje = std::move(p.alMensaje);
        c->alCerrar = std::move(p.alCerrar);
        if (cancelado(p.id)) return;
        abiertas.fetch_add(1);
        if (p.alAbrir) p.alAbrir();
        std::lock_guard<std::mutex> l(mu);
        Orden o{Orden::Tipo::Alta, p.id, std::move(c), {}};
        ordenes.push_back(std::move(o));
    }

    bool cancelado(std::uint64_t id) {
        std::lock_guard<std::mutex> l(mu);
        const auto it = cancelados.find(id);
        if (it == cancelados.end()) return false;
        cancelados.erase(it);
        return true;
    }

    void hiloConector() {
        while (true) {
            Pedido p;
            {
                std::unique_lock<std::mutex> l(mu);
                cv.wait(l, [&] { return parar || !pendientes.empty(); });
                if (parar) return;
                p = std::move(pendientes.front());
                pendientes.pop_front();
            }
            conectar(std::move(p));
        }
    }

    // --- El hilo de poll -------------------------------------------------------

    void morir(Conexion& c, const std::string& motivo) {
        if (c.muerta) return;
        c.muerta = true;
        abiertas.fetch_sub(1);
        if (c.alCerrar) c.alCerrar(0, motivo);
    }

    void vaciar(Conexion& c) {
        while (!c.salida.empty() && !c.muerta) {
            const int r = c.s->escribir(c.salida.data(), c.salida.size());
            if (r == MBEDTLS_ERR_SSL_WANT_WRITE || r == MBEDTLS_ERR_SSL_WANT_READ) return;
            if (r <= 0) {
                morir(c, "se cortó al escribir");
                return;
            }
            yo->salida_.fetch_add(static_cast<std::uint64_t>(r));
            c.salida.erase(0, static_cast<std::size_t>(r));
        }
    }

    void procesar(Conexion& c) {
        while (!c.muerta) {
            int op = 0;
            bool fin = false;
            std::string datos;
            const long n = leerCuadroWs(c.entrada, op, fin, datos);
            if (n == 0) return;
            if (n < 0) {
                morir(c, "cuadro WebSocket roto");
                return;
            }
            c.entrada.erase(0, static_cast<std::size_t>(n));
            switch (op) {
                case 0x0: // continuación
                case 0x1:
                case 0x2:
                    if (op != 0) c.opMensaje = op;
                    c.mensaje += datos;
                    if (fin) {
                        std::string m;
                        m.swap(c.mensaje);
                        if (c.alMensaje) c.alMensaje(std::move(m), c.opMensaje == 0x2);
                    }
                    break;
                case 0x8: {
                    std::string motivo = "el servidor cerró el WebSocket";
                    if (datos.size() >= 2) {
                        const int cod = (static_cast<std::uint8_t>(datos[0]) << 8) | static_cast<std::uint8_t>(datos[1]);
                        motivo += " (" + std::to_string(cod) + (datos.size() > 2 ? " " + recortar(datos.substr(2)) : "") + ")";
                    }
                    c.salida += cuadroWs(0x8, datos.substr(0, std::min<std::size_t>(2, datos.size())), mascara());
                    vaciar(c);
                    morir(c, motivo);
                    return;
                }
                case 0x9: c.salida += cuadroWs(0xA, datos, mascara()); break;
                default: break;
            }
        }
    }

    void leer(Conexion& c) {
        char buf[16384];
        while (!c.muerta) {
            const int r = c.s->leer(buf, sizeof buf, -1);
            if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) break;
            if (r <= 0) {
                morir(c, r == 0 ? "el servidor cortó la conexión" : "error de red: " + errorTls(r));
                return;
            }
            yo->entrada_.fetch_add(static_cast<std::uint64_t>(r));
            c.entrada.append(buf, static_cast<std::size_t>(r));
        }
        procesar(c);
    }

    void hiloBucle() {
        std::map<std::uint64_t, std::unique_ptr<Conexion>> conexiones;
        // Lo que se mandó antes de que la conexión terminara de abrirse (p. ej. el
        // primer mensaje del canal web): sale apenas abre.
        std::map<std::uint64_t, std::string> antesDeAbrir;
        std::vector<PollFd> fds;
        std::vector<Conexion*> deFd;
        while (true) {
            std::vector<Orden> tanda;
            {
                std::lock_guard<std::mutex> l(mu);
                if (parar) break;
                tanda.swap(ordenes);
            }
            for (Orden& o : tanda) {
                if (o.tipo == Orden::Tipo::Alta) {
                    Conexion* c = o.nueva.get();
                    if (const auto ya = antesDeAbrir.find(o.id); ya != antesDeAbrir.end()) {
                        c->salida += ya->second;
                        antesDeAbrir.erase(ya);
                    }
                    conexiones[o.id] = std::move(o.nueva);
                    procesar(*c); // lo que vino pegado a la cabecera (la primera respuesta)
                    continue;
                }
                const auto it = conexiones.find(o.id);
                if (it == conexiones.end()) {
                    if (o.tipo == Orden::Tipo::Enviar) antesDeAbrir[o.id] += o.datos;
                    else antesDeAbrir.erase(o.id);
                    continue;
                }
                if (o.tipo == Orden::Tipo::Enviar) {
                    it->second->salida += o.datos;
                } else {
                    it->second->salida += cuadroWs(0x8, std::string("\x03\xE8", 2), mascara());
                    vaciar(*it->second);
                    if (!it->second->muerta) abiertas.fetch_sub(1);
                    conexiones.erase(it);
                }
            }
            fds.clear();
            deFd.clear();
            for (auto& [id, c] : conexiones) {
                if (c->muerta) continue;
                vaciar(*c);
                PollFd f{};
                f.fd = c->s->net.fd;
                f.events = POLLIN;
                if (!c->salida.empty()) f.events |= POLLOUT;
                fds.push_back(f);
                deFd.push_back(c.get());
            }
            if (fds.empty()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            } else if (sondear(fds.data(), static_cast<unsigned long>(fds.size()), 10) > 0) {
                for (std::size_t i = 0; i < fds.size(); ++i) {
                    if (fds[i].revents & (POLLIN | POLLERR | POLLHUP)) leer(*deFd[i]);
                    if (fds[i].revents & POLLOUT) vaciar(*deFd[i]);
                }
            }
            for (auto it = conexiones.begin(); it != conexiones.end();)
                it = it->second->muerta ? conexiones.erase(it) : std::next(it);
        }
        conexiones.clear();
    }
};

RedWs::RedWs(OpcionesTls tls, int conectores) : d_(std::make_unique<Impl>()) {
    d_->yo = this;
    d_->tls = std::move(tls);
#if defined(_WIN32)
    WSADATA w;
    WSAStartup(MAKEWORD(2, 2), &w);
#endif
    for (int i = 0; i < std::max(1, conectores); ++i) d_->conectores.emplace_back([this] { d_->hiloConector(); });
    d_->bucle = std::thread([this] { d_->hiloBucle(); });
}

RedWs::~RedWs() {
    {
        std::lock_guard<std::mutex> l(d_->mu);
        d_->parar = true;
    }
    d_->cv.notify_all();
    for (auto& t : d_->conectores) t.join();
    d_->bucle.join();
}

std::uint64_t RedWs::abrir(const std::string& url, AlAbrir alAbrir, AlMensaje alMensaje, AlCerrar alCerrar) {
    const std::uint64_t id = d_->proximo.fetch_add(1);
    {
        std::lock_guard<std::mutex> l(d_->mu);
        d_->pendientes.push_back({id, url, std::move(alAbrir), std::move(alMensaje), std::move(alCerrar)});
    }
    d_->cv.notify_one();
    return id;
}

bool RedWs::enviar(std::uint64_t id, std::string datos, bool binario) {
    std::string cuadro = cuadroWs(binario ? 0x2 : 0x1, datos, d_->mascara());
    std::lock_guard<std::mutex> l(d_->mu);
    d_->ordenes.push_back({Impl::Orden::Tipo::Enviar, id, nullptr, std::move(cuadro)});
    return true;
}

void RedWs::cerrar(std::uint64_t id) {
    std::lock_guard<std::mutex> l(d_->mu);
    // Si todavía está en la cola de conexión, se saca; si ya se está conectando, se marca.
    const auto it = std::find_if(d_->pendientes.begin(), d_->pendientes.end(), [&](const Impl::Pedido& p) { return p.id == id; });
    if (it != d_->pendientes.end()) {
        d_->pendientes.erase(it);
        return;
    }
    d_->cancelados[id] = true;
    d_->ordenes.push_back({Impl::Orden::Tipo::Cerrar, id, nullptr, {}});
}

int RedWs::abiertas() const { return d_->abiertas.load(); }

bool httpGet(const std::string& url, const OpcionesTls& tls, int timeoutMs, std::string& cuerpo, std::string& error,
             const std::string& autorizacion) {
    return httpPedir("GET", url, {}, tls, timeoutMs, cuerpo, error, autorizacion);
}

bool httpPedir(const std::string& metodo, const std::string& url, const std::string& json, const OpcionesTls& tls,
               int timeoutMs, std::string& cuerpo, std::string& error, const std::string& autorizacion) {
    Url u;
    if (!leerUrl(url, u)) {
        error = "URL no válida";
        return false;
    }
    Socket s;
    if (!s.abrir(u, tls, timeoutMs, error)) return false;
    std::string pedido = metodo + " " + u.ruta + " HTTP/1.1\r\nHost: " + u.host + ":" + u.puerto +
                         "\r\nConnection: close\r\nUser-Agent: hinchada\r\n";
    if (!autorizacion.empty()) pedido += "Authorization: " + autorizacion + "\r\n";
    if (!json.empty())
        pedido += "Content-Type: application/json\r\nContent-Length: " + std::to_string(json.size()) + "\r\n";
    pedido += "\r\n" + json;
    if (!s.escribirTodo(pedido)) {
        error = "no se pudo mandar el pedido";
        return false;
    }
    int codigo = 0;
    std::string cabecera, resto;
    if (!leerCabecera(s, timeoutMs, codigo, cabecera, resto, error)) return false;
    if (minusculas(cabecera).find("transfer-encoding: chunked") != std::string::npos) {
        // Prometheus contesta «chunked»: se junta hasta el cierre y se desarma.
        std::string crudo = leerCuerpo(s, "", resto, timeoutMs, 64u << 20);
        cuerpo.clear();
        std::size_t p = 0;
        while (p < crudo.size()) {
            const std::size_t eol = crudo.find("\r\n", p);
            if (eol == std::string::npos) break;
            const std::size_t n = std::strtoul(crudo.c_str() + p, nullptr, 16);
            if (n == 0) break;
            cuerpo.append(crudo, eol + 2, n);
            p = eol + 2 + n + 2;
        }
    } else {
        cuerpo = leerCuerpo(s, cabecera, resto, timeoutMs, 64u << 20);
    }
    if (codigo < 200 || codigo >= 300) {
        error = "HTTP " + std::to_string(codigo) + ": " + recortar(cuerpo);
        return false;
    }
    return true;
}

} // namespace hinchada
