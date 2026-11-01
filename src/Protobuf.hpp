// ============================================================================
// src/Protobuf.hpp — el formato de cable de protobuf, a mano
//
// LiveKit habla protobuf (SignalRequest/SignalResponse) por el WebSocket. En vez
// de vendorear protobuf-lite y protoc (dos dependencias más, una de ellas una
// herramienta de compilación por plataforma, y código generado de ~10.000 líneas
// para usar veinte mensajes), se escribe y se lee el formato de cable a mano: son
// cinco tipos de campo (varint, 64 bits, largo, 32 bits) y está congelado desde
// proto2. Lo que no se conoce se saltea solo (un servidor más nuevo que agrega
// campos no rompe nada), que es lo que hace protobuf de todos modos.
// ============================================================================
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace hinchada::pb {

enum Tipo : std::uint8_t { kVarint = 0, k64 = 1, kLargo = 2, k32 = 5 };

/// Arma un mensaje campo por campo. Proto3: quien escribe decide si omite los
/// valores por defecto (los campos de un `oneof` se escriben siempre).
class Escritor {
   public:
    void varint(std::uint32_t campo, std::uint64_t v);
    /// Un int32/int64 negativo va como varint de 10 bytes (complemento a dos).
    void entero(std::uint32_t campo, std::int64_t v) { varint(campo, static_cast<std::uint64_t>(v)); }
    void booleano(std::uint32_t campo, bool v) { varint(campo, v ? 1 : 0); }
    void texto(std::uint32_t campo, std::string_view s);
    void mensaje(std::uint32_t campo, const Escritor& sub) { texto(campo, sub.datos()); }
    void flotante(std::uint32_t campo, float v);

    // Proto3: solo si no es el valor por defecto.
    void varintSi(std::uint32_t campo, std::uint64_t v) {
        if (v != 0) varint(campo, v);
    }
    void textoSi(std::uint32_t campo, std::string_view s) {
        if (!s.empty()) texto(campo, s);
    }

    const std::string& datos() const { return b_; }

   private:
    void crudo(std::uint64_t v);
    std::string b_;
};

/// Un campo leído. `bytes` apunta adentro del búfer original (no lo copia).
struct Campo {
    std::uint32_t numero = 0;
    Tipo tipo = kVarint;
    std::uint64_t entero = 0; ///< varint, 64 o 32 bits
    std::string_view bytes;   ///< largo

    std::string texto() const { return std::string(bytes); }
    std::int64_t conSigno() const { return static_cast<std::int64_t>(entero); }
    float flotante() const;
};

/// Recorre los campos de un mensaje. `siguiente` da false al final o ante un
/// mensaje roto (`error()` lo distingue).
class Lector {
   public:
    explicit Lector(std::string_view datos) : d_(datos) {}
    bool siguiente(Campo& c);
    bool error() const { return error_; }

   private:
    bool varint(std::uint64_t& v);
    std::string_view d_;
    std::size_t p_ = 0;
    bool error_ = false;
};

} // namespace hinchada::pb
