// ============================================================================
// src/Token.cpp — ver Token.hpp
// ============================================================================
#include "Token.hpp"

#include <mbedtls/md.h>

#include <nlohmann/json.hpp>

#include <chrono>

namespace hinchada {

std::string base64(std::string_view datos, bool url, bool relleno) {
    static const char* kStd = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    static const char* kUrl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    const char* a = url ? kUrl : kStd;
    std::string out;
    out.reserve((datos.size() + 2) / 3 * 4);
    std::size_t i = 0;
    const auto b = [&](std::size_t k) { return static_cast<std::uint32_t>(static_cast<std::uint8_t>(datos[k])); };
    for (; i + 2 < datos.size(); i += 3) {
        const std::uint32_t v = (b(i) << 16) | (b(i + 1) << 8) | b(i + 2);
        out += a[(v >> 18) & 63];
        out += a[(v >> 12) & 63];
        out += a[(v >> 6) & 63];
        out += a[v & 63];
    }
    const std::size_t resto = datos.size() - i;
    if (resto > 0) {
        std::uint32_t v = b(i) << 16;
        if (resto == 2) v |= b(i + 1) << 8;
        out += a[(v >> 18) & 63];
        out += a[(v >> 12) & 63];
        if (resto == 2) out += a[(v >> 6) & 63];
        if (relleno) out.append(resto == 1 ? "==" : "=");
    }
    return out;
}

std::string codificarUrl(std::string_view s) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    for (const char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~') {
            out += ch;
        } else {
            out += '%';
            out += kHex[c >> 4];
            out += kHex[c & 15];
        }
    }
    return out;
}

std::string tokenLiveKit(const std::string& apiKey, const std::string& secreto, const std::string& identidad,
                         const std::string& nombre, const Permisos& permisos, int segundos, std::int64_t ahora) {
    if (ahora <= 0)
        ahora = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
                    .count();
    const nlohmann::json cabecera = {{"alg", "HS256"}, {"typ", "JWT"}};
    nlohmann::json video = {{"room", permisos.sala},
                            {"roomJoin", true},
                            {"canPublish", permisos.publicar},
                            {"canSubscribe", permisos.suscribir},
                            {"canPublishData", permisos.datos}};
    const nlohmann::json cuerpo = {{"iss", apiKey},     {"sub", identidad},          {"name", nombre},
                                   {"nbf", ahora - 10}, {"exp", ahora + segundos}, {"video", video}};
    const std::string firmado = base64Url(cabecera.dump()) + "." + base64Url(cuerpo.dump());
    unsigned char mac[32];
    mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), reinterpret_cast<const unsigned char*>(secreto.data()),
                    secreto.size(), reinterpret_cast<const unsigned char*>(firmado.data()), firmado.size(), mac);
    return firmado + "." + base64Url(std::string_view(reinterpret_cast<const char*>(mac), sizeof mac));
}

} // namespace hinchada
