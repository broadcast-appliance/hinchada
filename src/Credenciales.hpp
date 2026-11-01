// ============================================================================
// src/Credenciales.hpp — el secreto de la API de LiveKit, cifrado en disco
//
// Cada credencial es `<carpeta>/<nombre>.cred`, cifrada con AES-256-GCM (mbedtls)
// con una clave de 32 bytes al azar que vive en `<carpeta>/clave` (se crea la
// primera vez, 0600). El nombre va como dato asociado: un archivo renombrado no
// descifra. Formato: "HINCRED1" (8) | nonce (12) | tag (16) | cifrado.
//
// Sin contraseña (corre solo, en máquinas de prueba): el cifrado evita que el
// secreto quede legible en un archivo, en una copia de la carpeta o en la
// historia de la consola, pero quien tenga la carpeta entera tiene la clave.
// Para más, la variable de entorno (que no toca el disco) o HINCHADA_FRASE: si
// está, la clave sale de esa frase (PBKDF2-SHA256) y no se guarda.
// ============================================================================
#pragma once

#include <filesystem>
#include <string>

namespace hinchada {

class Credenciales {
   public:
    explicit Credenciales(std::filesystem::path carpeta) : dir_(std::move(carpeta)) {}
    const std::filesystem::path& carpeta() const { return dir_; }
    bool leer(const std::string& nombre, std::string& out, std::string* error = nullptr) const;
    bool guardar(const std::string& nombre, const std::string& valor, std::string* error = nullptr) const;
    bool borrar(const std::string& nombre) const;
    /// [a-z0-9._-], 1..64.
    static bool nombreValido(const std::string& nombre);

   private:
    bool clave(unsigned char out[32], bool crear, std::string* error) const;
    std::filesystem::path dir_;
};

} // namespace hinchada
