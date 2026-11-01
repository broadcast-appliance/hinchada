// ============================================================================
// src/Credenciales.cpp — ver Credenciales.hpp
// ============================================================================
#include "Credenciales.hpp"

#include "Plataforma.hpp"

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/gcm.h>
#include <mbedtls/md.h>
#include <mbedtls/pkcs5.h>

#include <cstdlib>
#include <cstring>

namespace hinchada {
namespace {

constexpr char kMagia[] = "HINCRED1";

bool azar(unsigned char* out, std::size_t n) {
    mbedtls_entropy_context e;
    mbedtls_ctr_drbg_context d;
    mbedtls_entropy_init(&e);
    mbedtls_ctr_drbg_init(&d);
    const char* pers = "hinchada-cred";
    bool ok = mbedtls_ctr_drbg_seed(&d, mbedtls_entropy_func, &e, reinterpret_cast<const unsigned char*>(pers),
                                    std::strlen(pers)) == 0 &&
              mbedtls_ctr_drbg_random(&d, out, n) == 0;
    mbedtls_ctr_drbg_free(&d);
    mbedtls_entropy_free(&e);
    return ok;
}

void borrarMemoria(void* p, std::size_t n) {
    volatile unsigned char* v = static_cast<volatile unsigned char*>(p);
    while (n--) *v++ = 0;
}

} // namespace

bool Credenciales::nombreValido(const std::string& n) {
    if (n.empty() || n.size() > 64 || n[0] == '.') return false;
    for (const char c : n)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-')) return false;
    return true;
}

bool Credenciales::clave(unsigned char out[32], bool crear, std::string* error) const {
    if (const char* frase = std::getenv("HINCHADA_FRASE"); frase != nullptr && *frase) {
        const unsigned char sal[] = "hinchada-credenciales-v1";
        const bool ok = mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256, reinterpret_cast<const unsigned char*>(frase),
                                                      std::strlen(frase), sal, sizeof sal - 1, 200000, 32, out) == 0;
        if (!ok && error) *error = "no se pudo derivar la clave de HINCHADA_FRASE";
        return ok;
    }
    std::string k;
    if (leerArchivo(dir_ / "clave", k) && k.size() == 32) {
        std::memcpy(out, k.data(), 32);
        borrarMemoria(k.data(), k.size());
        return true;
    }
    if (!crear) {
        if (error) *error = "no hay clave en " + (dir_ / "clave").string();
        return false;
    }
    if (!azar(out, 32) ||
        !escribirArchivo(dir_ / "clave", std::string_view(reinterpret_cast<const char*>(out), 32), true)) {
        if (error) *error = "no se pudo crear la clave en " + dir_.string();
        return false;
    }
    return true;
}

bool Credenciales::guardar(const std::string& nombre, const std::string& valor, std::string* error) const {
    if (!nombreValido(nombre)) {
        if (error) *error = "nombre no válido (a-z, 0-9, «.», «_», «-»)";
        return false;
    }
    unsigned char k[32];
    if (!clave(k, true, error)) return false;
    unsigned char nonce[12], tag[16];
    std::string cifrado(valor.size(), '\0');
    bool ok = azar(nonce, sizeof nonce);
    mbedtls_gcm_context g;
    mbedtls_gcm_init(&g);
    ok = ok && mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, k, 256) == 0 &&
         mbedtls_gcm_crypt_and_tag(&g, MBEDTLS_GCM_ENCRYPT, valor.size(), nonce, sizeof nonce,
                                   reinterpret_cast<const unsigned char*>(nombre.data()), nombre.size(),
                                   reinterpret_cast<const unsigned char*>(valor.data()),
                                   reinterpret_cast<unsigned char*>(cifrado.data()), sizeof tag, tag) == 0;
    mbedtls_gcm_free(&g);
    borrarMemoria(k, sizeof k);
    if (!ok) {
        if (error) *error = "no se pudo cifrar";
        return false;
    }
    std::string archivo(kMagia, 8);
    archivo.append(reinterpret_cast<const char*>(nonce), sizeof nonce);
    archivo.append(reinterpret_cast<const char*>(tag), sizeof tag);
    archivo += cifrado;
    if (!escribirArchivo(dir_ / (nombre + ".cred"), archivo, true)) {
        if (error) *error = "no se pudo escribir en " + dir_.string();
        return false;
    }
    return true;
}

bool Credenciales::leer(const std::string& nombre, std::string& out, std::string* error) const {
    std::string a;
    if (!nombreValido(nombre) || !leerArchivo(dir_ / (nombre + ".cred"), a) || a.size() < 36 ||
        a.compare(0, 8, kMagia) != 0) {
        if (error) *error = "no hay credencial «" + nombre + "» en " + dir_.string();
        return false;
    }
    unsigned char k[32];
    if (!clave(k, false, error)) return false;
    const auto* nonce = reinterpret_cast<const unsigned char*>(a.data() + 8);
    const auto* tag = reinterpret_cast<const unsigned char*>(a.data() + 20);
    const std::size_t n = a.size() - 36;
    out.assign(n, '\0');
    mbedtls_gcm_context g;
    mbedtls_gcm_init(&g);
    const bool ok = mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, k, 256) == 0 &&
                    mbedtls_gcm_auth_decrypt(&g, n, nonce, 12, reinterpret_cast<const unsigned char*>(nombre.data()),
                                             nombre.size(), tag, 16, reinterpret_cast<const unsigned char*>(a.data() + 36),
                                             reinterpret_cast<unsigned char*>(out.data())) == 0;
    mbedtls_gcm_free(&g);
    borrarMemoria(k, sizeof k);
    if (!ok) {
        out.clear();
        if (error) *error = "la credencial «" + nombre + "» no descifra (¿otra clave o HINCHADA_FRASE distinta?)";
    }
    return ok;
}

bool Credenciales::borrar(const std::string& nombre) const {
    std::error_code ec;
    return nombreValido(nombre) && std::filesystem::remove(dir_ / (nombre + ".cred"), ec);
}

} // namespace hinchada
