#!/usr/bin/env bash
# ============================================================================
# tools/compilar-linux-docker.sh — el paquete de Linux (x86_64) armado en Docker
#
# Compila el commit actual (git archive HEAD) dentro de un Ubuntu 24.04 x86_64 con
# clang, CMake y Ninja, en un volumen que persiste (hinchada-linux): extern/ y el
# build se reusan entre corridas. Deja dist/hinchada-linux-x86_64.tar.gz acá.
#
# Uso: tools/compilar-linux-docker.sh
#   IMAGEN=…            la imagen (por defecto hinchada-compilar, de tools/compilar.Dockerfile: se arma sola)
#   CACHE_VOLUMEN=v:/r  un volumen de Docker con archivos ya bajados (HINCHADA_CACHE=/r)
#   JOBS=N              compilaciones a la vez (2)
# En una Mac con Apple Silicon el contenedor x86_64 corre emulado: tarda.
# ============================================================================
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
IMAGEN="${IMAGEN:-hinchada-compilar}"
cd "$ROOT"
mkdir -p dist
CACHE_ARGS=()
CACHE_ENV=""
if [ -n "${CACHE_VOLUMEN:-}" ]; then
    CACHE_ARGS=(-v "${CACHE_VOLUMEN%%:*}:/cache:ro")
    CACHE_ENV="HINCHADA_CACHE=/cache/${CACHE_VOLUMEN#*:}"
fi
if [ "$IMAGEN" = hinchada-compilar ] && ! docker image inspect hinchada-compilar >/dev/null 2>&1; then
    echo "armando la imagen hinchada-compilar (una sola vez)"
    docker build -q --platform linux/amd64 -t hinchada-compilar -f "$ROOT/tools/compilar.Dockerfile" "$ROOT/tools" >/dev/null
fi
git archive --format=tar HEAD > dist/.fuente.tar
VERSION_GIT="$(git describe --always --dirty 2>/dev/null || echo sin-git)"
docker run --rm --platform linux/amd64 \
    -v hinchada-linux:/trabajo -v "$ROOT/dist:/salida" ${CACHE_ARGS[@]+"${CACHE_ARGS[@]}"} \
    -v hinchada-ccache:/ccache -e CCACHE_DIR=/ccache -e CCACHE_MAXSIZE=10G \
    "$IMAGEN" bash -euc "
        if ! command -v clang >/dev/null || ! command -v cmake >/dev/null || ! command -v ninja >/dev/null || ! command -v rsync >/dev/null; then
            apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq clang cmake ninja-build curl make git ca-certificates rsync ccache >/dev/null
        fi
        mkdir -p /trabajo/hinchada /trabajo/fuente && rm -rf /trabajo/fuente/* /trabajo/fuente/.[!.]* 2>/dev/null || true
        tar xf /salida/.fuente.tar -C /trabajo/fuente
        # Solo lo que cambió (por contenido): lo demás conserva su fecha y ninja no lo recompila.
        rsync -rc --delete --exclude=/extern --exclude=/build --exclude=/dist /trabajo/fuente/ /trabajo/hinchada/
        cd /trabajo/hinchada
        $CACHE_ENV make deps
        CC=clang CXX=clang++ HINCHADA_VERSION=$VERSION_GIT make pruebas paquete JOBS=${JOBS:-2}
        cp dist/hinchada-linux-*.tar.gz /salida/
    "
rm -f dist/.fuente.tar
ls -la dist/hinchada-linux-*.tar.gz
