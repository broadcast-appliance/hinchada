// ============================================================================
// src/Integrantes.hpp — los integrantes de la asamblea (--servidor integrantes)
//
// La sesión remota de BroadcastAppliance (docs/funciones/SESION-REMOTA.md de
// broadcast-appliance): cada integrante entra desde el navegador a /sesion/ con su
// link personal (…/sesion/#i=<id>&t=<token>) y su PIN, o con usuario y contraseña;
// espera que la presidencia lo vea por la cámara y lo HABILITE; habilitado cuenta
// como presente, pide la palabra, habla con cámara y micrófono y vota. El camino
// del navegador lo hace ParticipanteIntegrante.cpp; acá está lo que no necesita
// libwebrtc (y se prueba solo):
//
//   - El archivo de credenciales que arma la app («Prueba de asamblea»):
//       {"version": 1, "integrantes": [{"id", "nombre", "banca", "link" | "i" + "t",
//         "pin", "usuario"?, "clave"?}, …]}
//     Son credenciales de PRUEBA (la app las revoca al terminar), pero son secretos
//     igual: el archivo no se copia al informe ni se muestra.
//   - A quién le toca cada cosa del guion (toca) y qué vota cada uno (elegirVoto).
//   - La foto de la cámara con su número (un JPEG en gris, hecho acá: jpegGris).
//   - El resumen de lo que pasó (resumenIntegrantes), para la consola y el informe.
// ============================================================================
#pragma once

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace hinchada {

struct CredencialIntegrante {
    std::string id, nombre, banca;
    std::string i, t;          ///< del link personal (#i=…&t=…)
    std::string pin;
    std::string usuario, clave; ///< opcionales: para entrar tipeando
    bool conLink() const { return !i.empty() && t.size() == 64; }
    bool conUsuario() const { return !usuario.empty() && !clave.empty(); }
};

/// Lee una credencial ({id, nombre, banca, link | i + t, pin, usuario?, clave?}). Sin `i`/`t`
/// los saca del fragmento del link. false si no sirve para entrar ni con link ni con usuario.
bool credencialDeJson(const nlohmann::json& j, CredencialIntegrante& c);
/// El archivo entero. false con `error` (sin mostrar ningún secreto).
bool leerIntegrantes(const nlohmann::json& archivo, std::vector<nlohmann::json>& lista, std::string& error);

/// ¿Al integrante `indice` (de `total`) le toca algo que hace el `pct` %? Exacto (con 30 %
/// de 10 le toca a 3) y repartido parejo; `salto` corre la cuenta para que a los mismos no
/// les toque todo.
bool toca(int indice, int total, double pct, int salto);
/// Qué vota: entre las `ofrecidas`, según las proporciones (las que no se ofrecen no
/// cuentan; si no queda ninguna, parejo). `u` en [0, 1). "" si no hay opciones.
std::string elegirVoto(const std::vector<std::pair<std::string, double>>& proporciones,
                       const std::vector<std::string>& ofrecidas, double u);

/// Un JPEG «baseline» en gris (un solo plano), sin bibliotecas. `calidad` de 1 a 100.
std::string jpegGris(const std::vector<std::uint8_t>& gris, int ancho, int alto, int calidad = 70);
/// La foto de la cámara del integrante `numero` (320×240): su número grande y su banca.
std::string fotoIntegrante(int numero, const std::string& banca);

/// Lo que pasó con todos, de las fichas de cada uno (ParticipanteIntegrante::ficha):
/// cuántos entraron, esperan, están habilitados, pidieron la palabra, la tuvieron,
/// votaron, se reconectaron (y volvieron habilitados), quedaron bloqueados; y las
/// latencias (entrar, la espera hasta que los habilitan, la palabra, el voto) en p50/p95/máx.
nlohmann::json resumenIntegrantes(const std::vector<nlohmann::json>& fichas);
/// Una línea para la consola con lo de resumenIntegrantes.
std::string lineaIntegrantes(const nlohmann::json& resumen);

} // namespace hinchada
