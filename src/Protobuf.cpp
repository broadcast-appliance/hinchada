// ============================================================================
// src/Protobuf.cpp — ver Protobuf.hpp
// ============================================================================
#include "Protobuf.hpp"

#include <cstring>

namespace hinchada::pb {

void Escritor::crudo(std::uint64_t v) {
    while (v >= 0x80) {
        b_.push_back(static_cast<char>((v & 0x7F) | 0x80));
        v >>= 7;
    }
    b_.push_back(static_cast<char>(v));
}

void Escritor::varint(std::uint32_t campo, std::uint64_t v) {
    crudo((static_cast<std::uint64_t>(campo) << 3) | kVarint);
    crudo(v);
}

void Escritor::texto(std::uint32_t campo, std::string_view s) {
    crudo((static_cast<std::uint64_t>(campo) << 3) | kLargo);
    crudo(s.size());
    b_.append(s.data(), s.size());
}

void Escritor::flotante(std::uint32_t campo, float v) {
    crudo((static_cast<std::uint64_t>(campo) << 3) | k32);
    std::uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof bits);
    for (int i = 0; i < 4; ++i) b_.push_back(static_cast<char>((bits >> (8 * i)) & 0xFF));
}

float Campo::flotante() const {
    const auto bits = static_cast<std::uint32_t>(entero);
    float f = 0;
    std::memcpy(&f, &bits, sizeof f);
    return f;
}

bool Lector::varint(std::uint64_t& v) {
    v = 0;
    for (int corrimiento = 0; corrimiento < 64; corrimiento += 7) {
        if (p_ >= d_.size()) return false;
        const auto b = static_cast<std::uint8_t>(d_[p_++]);
        v |= static_cast<std::uint64_t>(b & 0x7F) << corrimiento;
        if ((b & 0x80) == 0) return true;
    }
    return false;
}

bool Lector::siguiente(Campo& c) {
    if (error_ || p_ >= d_.size()) return false;
    std::uint64_t clave = 0;
    if (!varint(clave)) {
        error_ = true;
        return false;
    }
    c = Campo{};
    c.numero = static_cast<std::uint32_t>(clave >> 3);
    c.tipo = static_cast<Tipo>(clave & 7);
    switch (c.tipo) {
        case kVarint:
            if (!varint(c.entero)) break;
            return true;
        case k64:
        case k32: {
            const std::size_t n = c.tipo == k64 ? 8 : 4;
            if (p_ + n > d_.size()) break;
            for (std::size_t i = 0; i < n; ++i)
                c.entero |= static_cast<std::uint64_t>(static_cast<std::uint8_t>(d_[p_ + i])) << (8 * i);
            p_ += n;
            return true;
        }
        case kLargo: {
            std::uint64_t n = 0;
            if (!varint(n) || n > d_.size() - p_) break;
            c.bytes = d_.substr(p_, static_cast<std::size_t>(n));
            p_ += static_cast<std::size_t>(n);
            return true;
        }
        default:
            break; // grupos (3/4): obsoletos, nadie los manda
    }
    error_ = true;
    return false;
}

} // namespace hinchada::pb
