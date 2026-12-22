# ============================================================================
# hinchada — prueba de carga WebRTC (LiveKit y el gateway de BroadcastAppliance)
#
# Todo vendoreado en extern/ (make deps): libwebrtc M123 precompilada, mbedtls,
# nlohmann-json, cacert.pem. Nada del sistema en runtime: el binario y cacert.pem
# se copian a otra máquina y andan. Una dependencia que falta frena acá.
#
#   macOS:   Apple clang; libwebrtc de Shiguredo usa la libc++ del sistema (std::__1).
#   Linux:   clang con la libc++ de Chromium (std::__Cr), que viene adentro de libwebrtc.a.
#   Windows: clang-cl o MSVC con CRT estática (/MT), como libwebrtc.
# ============================================================================
cmake_minimum_required(VERSION 3.24)
# ccache si está en el PATH (también en los contenedores de tools/: volumen hinchada-ccache).
# Si no está, se compila igual; un launcher fijado a mano manda.
find_program(HINCHADA_CCACHE ccache)
if(HINCHADA_CCACHE AND NOT CMAKE_CXX_COMPILER_LAUNCHER)
    set(CMAKE_C_COMPILER_LAUNCHER "${HINCHADA_CCACHE}")
    set(CMAKE_CXX_COMPILER_LAUNCHER "${HINCHADA_CCACHE}")
    set(CMAKE_OBJCXX_COMPILER_LAUNCHER "${HINCHADA_CCACHE}")
endif()
if(WIN32)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
project(hinchada LANGUAGES C CXX)
if(APPLE)
    enable_language(OBJCXX)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

set(EXTERN "${CMAKE_SOURCE_DIR}/extern")
if(APPLE)
    set(HINCHADA_SO macos)
elseif(WIN32)
    set(HINCHADA_SO windows)
else()
    set(HINCHADA_SO linux)
endif()
set(WRTC "${EXTERN}/webrtc/${HINCHADA_SO}")

# --- Lo que tiene que estar --------------------------------------------------------
set(_faltan "")
foreach(f "${WRTC}/include/api/peer_connection_interface.h" "${EXTERN}/mbedtls/CMakeLists.txt"
          "${EXTERN}/mbedtls/framework/CMakeLists.txt" "${EXTERN}/nlohmann-json/single_include/nlohmann/json.hpp"
          "${EXTERN}/cacert/cacert.pem")
    if(NOT EXISTS "${f}")
        list(APPEND _faltan "${f}")
    endif()
endforeach()
if(APPLE OR (UNIX AND NOT APPLE))
    set(WRTC_LIB "${WRTC}/lib/libwebrtc.a")
else()
    set(WRTC_LIB "${WRTC}/lib/webrtc.lib")
endif()
if(NOT EXISTS "${WRTC_LIB}")
    list(APPEND _faltan "${WRTC_LIB}")
endif()
if(UNIX AND NOT APPLE)
    foreach(f "${WRTC}/libcxx/include/vector" "${WRTC}/buildtools-libcxx/__config_site")
        if(NOT EXISTS "${f}")
            list(APPEND _faltan "${f}")
        endif()
    endforeach()
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        list(APPEND _faltan "clang (en Linux libwebrtc solo enlaza con clang: CC=clang CXX=clang++)")
    endif()
endif()
if(_faltan)
    list(JOIN _faltan "\n  - " _lista)
    message(FATAL_ERROR "A hinchada le faltan dependencias (make deps):\n  - ${_lista}")
endif()

# --- Linux: la libc++ de Chromium para TODO el C++ ----------------------------------
if(UNIX AND NOT APPLE)
    add_compile_options(
        "$<$<COMPILE_LANGUAGE:CXX>:-nostdinc++>"
        "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-isystem ${WRTC}/buildtools-libcxx>"
        "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-isystem ${WRTC}/libcxx/include>"
        "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-isystem ${WRTC}/include/third_party/libc++abi/src/include>")
    add_compile_definitions("$<$<COMPILE_LANGUAGE:CXX>:_LIBCPP_HARDENING_MODE_DEFAULT=_LIBCPP_HARDENING_MODE_NONE>")
    add_link_options(-nostdlib++ -static-libgcc)
endif()

# --- mbedtls (C) y nlohmann-json --------------------------------------------------------
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
set(USE_SHARED_MBEDTLS_LIBRARY OFF CACHE BOOL "" FORCE)
set(USE_STATIC_MBEDTLS_LIBRARY ON CACHE BOOL "" FORCE)
add_subdirectory("${EXTERN}/mbedtls" mbedtls EXCLUDE_FROM_ALL)
add_library(nlohmann_json INTERFACE)
target_include_directories(nlohmann_json SYSTEM INTERFACE "${EXTERN}/nlohmann-json/single_include")
find_package(Threads REQUIRED)

# --- El núcleo: todo lo que no toca libwebrtc (se prueba solo) ----------------------
add_library(hinchada_nucleo STATIC
    src/Credenciales.cpp src/Generadores.cpp src/Grabacion.cpp src/H264Lazo.cpp src/Informe.cpp src/Integrantes.cpp src/LiveKitProto.cpp src/Metricas.cpp
    src/Opciones.cpp src/Plataforma.cpp src/Protobuf.cpp src/Coordinacion.cpp src/Simulcast.cpp src/Sistema.cpp
    src/Token.cpp src/Ws.cpp)
target_include_directories(hinchada_nucleo PUBLIC src)
target_link_libraries(hinchada_nucleo PUBLIC nlohmann_json mbedtls mbedx509 mbedcrypto Threads::Threads)
if(WIN32)
    target_link_libraries(hinchada_nucleo PUBLIC ws2_32 iphlpapi bcrypt)
    target_compile_definitions(hinchada_nucleo PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
endif()

# --- libwebrtc ----------------------------------------------------------------------
# El SDK se compiló con un clang más viejo: el actual rechaza [[clang::lifetimebound]]
# en parámetros de funciones void (api/candidate.h). Copia de absl/base/attributes.h
# sin ese atributo, delante del SDK (solo avisos de análisis; mismo ABI).
set(_sombra "${CMAKE_BINARY_DIR}/webrtc-sombra")
file(READ "${WRTC}/include/third_party/abseil-cpp/absl/base/attributes.h" _attr)
string(REPLACE "#define ABSL_ATTRIBUTE_LIFETIME_BOUND [[clang::lifetimebound]]" "#define ABSL_ATTRIBUTE_LIFETIME_BOUND"
       _attr "${_attr}")
file(WRITE "${_sombra}/absl/base/attributes.h" "${_attr}")

add_library(webrtc_sdk INTERFACE)
target_include_directories(webrtc_sdk SYSTEM BEFORE INTERFACE "${_sombra}" "${WRTC}/include"
                           "${WRTC}/include/third_party/abseil-cpp" "${WRTC}/include/third_party/libyuv/include")
if(APPLE)
    target_compile_definitions(webrtc_sdk INTERFACE WEBRTC_POSIX WEBRTC_MAC)
    target_include_directories(webrtc_sdk SYSTEM INTERFACE "${WRTC}/include/sdk/objc" "${WRTC}/include/sdk/objc/base")
    target_link_libraries(webrtc_sdk INTERFACE "${WRTC_LIB}"
        "-framework Foundation" "-framework CoreFoundation" "-framework CoreAudio" "-framework AudioToolbox"
        "-framework AudioUnit" "-framework CoreVideo" "-framework CoreMedia" "-framework VideoToolbox"
        "-framework AVFoundation" "-framework AppKit" "-framework Metal" "-framework MetalKit"
        "-framework IOSurface" "-framework ApplicationServices" "-framework CoreGraphics"
        "-framework QuartzCore" "-framework CoreServices" "-framework Security" "-framework SystemConfiguration")
    # Las categorías de Objective-C de libwebrtc.a no se enlazan solas («unrecognized selector»).
    target_link_options(webrtc_sdk INTERFACE "-Wl,-ObjC")
elseif(WIN32)
    target_compile_definitions(webrtc_sdk INTERFACE WEBRTC_WIN)
    target_link_libraries(webrtc_sdk INTERFACE "${WRTC_LIB}" winmm secur32 ws2_32 iphlpapi crypt32 dmoguids
        wmcodecdspuuid msdmo strmiids ole32 oleaut32 d3d11 dxgi advapi32 user32 gdi32 shell32)
else()
    target_compile_definitions(webrtc_sdk INTERFACE WEBRTC_POSIX WEBRTC_LINUX)
    # libwebrtc.a al FINAL: trae la libc++ que usa todo lo de arriba.
    target_link_libraries(webrtc_sdk INTERFACE "${WRTC_LIB}" Threads::Threads ${CMAKE_DL_LIBS} rt m)
endif()

set(HINCHADA_RTC src/Rtc.cpp src/Grabado.cpp src/Participantes.cpp src/ParticipanteLiveKit.cpp src/ParticipanteGateway.cpp src/ParticipanteIntegrante.cpp
                 src/Carga.cpp src/main.cpp)
if(APPLE)
    list(APPEND HINCHADA_RTC src/CodecsMac.mm)
    set_source_files_properties(src/CodecsMac.mm PROPERTIES COMPILE_OPTIONS "-fno-rtti;-fobjc-arc")
elseif(UNIX)
    list(APPEND HINCHADA_RTC cmake/x11_stubs.cpp cmake/glibc_compat.c)
    set_source_files_properties(cmake/glibc_compat.c PROPERTIES COMPILE_OPTIONS "-std=c11;-U_GNU_SOURCE")
endif()
add_executable(hinchada ${HINCHADA_RTC})
target_link_libraries(hinchada PRIVATE hinchada_nucleo webrtc_sdk)
# libwebrtc está compilada sin RTTI: lo que hereda de sus interfaces no puede pedir typeinfo.
if(MSVC)
    target_compile_options(hinchada PRIVATE /GR-)
else()
    target_compile_options(hinchada PRIVATE -fno-rtti)
endif()

# --- Tests ------------------------------------------------------------------------
include(CTest)
if(BUILD_TESTING)
    add_executable(test_nucleo tests/test_nucleo.cpp)
    target_link_libraries(test_nucleo PRIVATE hinchada_nucleo)
    if(UNIX AND NOT APPLE)
        # La libc++ de Chromium está adentro de libwebrtc.a: el test también la necesita.
        target_sources(test_nucleo PRIVATE cmake/glibc_compat.c)
        target_link_libraries(test_nucleo PRIVATE "${WRTC_LIB}" ${CMAKE_DL_LIBS} rt m)
    endif()
    add_test(NAME test_nucleo COMMAND test_nucleo)
endif()

# --- Paquete (make paquete): el binario, cacert.pem, perfiles y el README ------------
install(TARGETS hinchada RUNTIME DESTINATION .)
install(FILES "${EXTERN}/cacert/cacert.pem" README.md LICENSE DESTINATION .)
install(DIRECTORY perfiles/ DESTINATION perfiles)
