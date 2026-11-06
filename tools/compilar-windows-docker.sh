#!/usr/bin/env bash
# ============================================================================
# tools/compilar-windows-docker.sh — el paquete de Windows (x64) armado en Docker
#
# Cross desde Linux con clang-cl + lld-link y el CRT/SDK de Microsoft (como en
# broadcast-appliance), dentro de un Ubuntu 24.04 x86_64. Deja
# dist/hinchada-windows-x86_64.zip acá.
#
# Uso: tools/compilar-windows-docker.sh
#   IMAGEN=…              la imagen (hinchada-compilar, de tools/compilar.Dockerfile: se arma sola)
#   CACHE_VOLUMEN=v:/r    un volumen de Docker con archivos ya bajados (HINCHADA_CACHE=/r)
#   MSVC_DESDE=/ruta      (dentro de ese volumen) un extern/msvc ya armado para copiar
#   HINCHADA_ACEPTO_LICENCIA_MSVC=1  si no: bajar el CRT/SDK implica aceptar su licencia
# ============================================================================
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
IMAGEN="${IMAGEN:-hinchada-compilar}"
cd "$ROOT"
mkdir -p dist
CACHE_ARGS=()
ENTORNO="HINCHADA_ACEPTO_LICENCIA_MSVC=${HINCHADA_ACEPTO_LICENCIA_MSVC:-}"
if [ -n "${CACHE_VOLUMEN:-}" ]; then
    CACHE_ARGS=(-v "${CACHE_VOLUMEN%%:*}:/cache:ro")
    ENTORNO="$ENTORNO HINCHADA_CACHE=/cache/${CACHE_VOLUMEN#*:}"
fi
[ -n "${MSVC_DESDE:-}" ] && ENTORNO="$ENTORNO HINCHADA_MSVC_DESDE=/cache/$MSVC_DESDE"
if [ "$IMAGEN" = hinchada-compilar ] && ! docker image inspect hinchada-compilar >/dev/null 2>&1; then
    echo "armando la imagen hinchada-compilar (una sola vez)"
    docker build -q --platform linux/amd64 -t hinchada-compilar -f "$ROOT/tools/compilar.Dockerfile" "$ROOT/tools" >/dev/null
fi
git archive --format=tar HEAD > dist/.fuente.tar
VERSION_GIT="$(git describe --always --dirty 2>/dev/null || echo sin-git)"
docker run --rm --platform linux/amd64 \
    -v hinchada-windows:/trabajo -v "$ROOT/dist:/salida" ${CACHE_ARGS[@]+"${CACHE_ARGS[@]}"} \
    -v hinchada-ccache:/ccache -e CCACHE_DIR=/ccache -e CCACHE_MAXSIZE=10G \
    "$IMAGEN" bash -euc "
        if ! command -v cmake >/dev/null || ! command -v ninja >/dev/null || ! command -v rsync >/dev/null || ! command -v unzip >/dev/null; then
            apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq cmake ninja-build curl make git unzip zip xz-utils ca-certificates rsync ccache >/dev/null
        fi
        mkdir -p /trabajo/hinchada /trabajo/fuente && rm -rf /trabajo/fuente/* /trabajo/fuente/.[!.]* 2>/dev/null || true
        tar xf /salida/.fuente.tar -C /trabajo/fuente
        # Solo lo que cambió (por contenido): lo demás conserva su fecha y ninja no lo recompila.
        rsync -rc --delete --exclude=/extern --exclude=/build-windows --exclude=/dist /trabajo/fuente/ /trabajo/hinchada/
        cd /trabajo/hinchada
        $ENTORNO HINCHADA_VERSION=$VERSION_GIT make windows JOBS=${JOBS:-2}
        cp dist/hinchada-windows-x86_64.* /salida/
    "
rm -f dist/.fuente.tar
ls -la dist/hinchada-windows-x86_64.*
