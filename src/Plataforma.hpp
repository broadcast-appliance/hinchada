// ============================================================================
// src/Plataforma.hpp — lo poco que depende del sistema (fuera de la medición)
// ============================================================================
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace hinchada {

/// La carpeta donde está el programa (el paquete se copia entero: ahí están
/// cacert.pem, los perfiles y el almacén de credenciales).
std::filesystem::path carpetaPrograma();
std::filesystem::path rutaPrograma();
std::string nombreHost();
std::uint32_t pidPropio();

/// Sube el límite de archivos abiertos (macOS arranca en 256): cada participante
/// usa un socket de señalización y uno o dos de medios.
void subirLimiteArchivos();

/// Escribe el archivo entero de forma atómica (temporal + rename). `privado`: 0600.
bool escribirArchivo(const std::filesystem::path& ruta, std::string_view datos, bool privado = false);
/// Agrega al final (un diario de líneas).
bool agregarArchivo(const std::filesystem::path& ruta, std::string_view datos);
bool leerArchivo(const std::filesystem::path& ruta, std::string& out);

/// Lee una línea de la entrada sin mostrarla (para el secreto).
std::string leerSinEco(const std::string& pregunta);

} // namespace hinchada
