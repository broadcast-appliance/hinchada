// ============================================================================
// src/Token.hpp — el token de acceso de LiveKit (JWT HS256) y base64
//
// LiveKit firma con HMAC-SHA256 (mbedtls) usando el
// par API key / secreto del servidor. El secreto nunca se escribe en un archivo
// en claro ni se imprime: llega por variable de entorno o desde el almacén de
// credenciales cifrado (ver Opciones.hpp) y solo vive en memoria. Con varios
// procesos, los tokens los firma el coordinador: los trabajadores no lo ven.
// ============================================================================
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace hinchada {

/// base64 (RFC 4648). `url`: el alfabeto de URL («-», «_»); `relleno`: con «=».
std::string base64(std::string_view datos, bool url, bool relleno);
inline std::string base64Url(std::string_view datos, bool relleno = false) { return base64(datos, true, relleno); }

/// Lo que puede hacer el participante en la sala (VideoGrant).
struct Permisos {
    std::string sala;
    bool publicar = true;
    bool suscribir = true;
    bool datos = true;
};

/// Un token de acceso firmado: `iss` = apiKey, `sub` = identidad, válido por
/// `segundos` desde `ahora` (segundos Unix; 0 = el reloj).
std::string tokenLiveKit(const std::string& apiKey, const std::string& secreto, const std::string& identidad,
                         const std::string& nombre, const Permisos& permisos, int segundos = 6 * 3600,
                         std::int64_t ahora = 0);

/// «%XX» para lo que no va suelto en una URL.
std::string codificarUrl(std::string_view s);

} // namespace hinchada
