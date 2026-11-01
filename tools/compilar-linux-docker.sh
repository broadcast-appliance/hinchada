#!/usr/bin/env bash
# ============================================================================
# tools/compilar-linux-docker.sh — el paquete de Linux (x86_64) armado en Docker
#
# Compila el commit actual (git archive HEAD) dentro de un Ubuntu 24.04 x86_64 con
# clang, CMake y Ninja, en un volumen que persiste (hinchada-linux): extern/ y el
# build se reusan entre corridas. Deja dist/hinchada-linux-x86_64.tar.gz acá.
#
# Uso: tools/compilar-linux-docker.sh
#   IMAGEN=…            la imagen (por defecto ubuntu:24.04; se le instala lo que falta)
#   CACHE_VOLUMEN=v:/r  un volumen de Docker con archivos ya bajados (HINCHADA_CACHE=/r)
#   JOBS=N              compilaciones a la vez (2)
# En una Mac con Apple Silicon el contenedor x86_64 corre emulado: tarda.
# ============================================================================
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
IMAGEN="${IMAGEN:-ubuntu:24.04}"
cd "$ROOT"
mkdir -p dist
CACHE_ARGS=()
CACHE_ENV=""
if [ -n "${CACHE_VOLUMEN:-}" ]; then
    CACHE_ARGS=(-v "${CACHE_VOLUMEN%%:*}:/cache:ro")
    CACHE_ENV="HINCHADA_CACHE=/cache/${CACHE_VOLUMEN#*:}"
fi
git archive --format=tar HEAD > dist/.fuente.tar
docker run --rm --platform linux/amd64 \
    -v hinchada-linux:/trabajo -v "$ROOT/dist:/salida" "${CACHE_ARGS[@]}" \
    "$IMAGEN" bash -euc "
        if ! command -v clang >/dev/null || ! command -v cmake >/dev/null || ! command -v ninja >/dev/null; then
            apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq clang cmake ninja-build curl make git ca-certificates >/dev/null
        fi
        mkdir -p /trabajo/hinchada && cd /trabajo/hinchada
        find . -mindepth 1 -maxdepth 1 ! -name extern ! -name build -exec rm -rf {} +
        tar xf /salida/.fuente.tar
        $CACHE_ENV make deps
        CC=clang CXX=clang++ make pruebas paquete JOBS=${JOBS:-2}
        cp dist/hinchada-linux-*.tar.gz /salida/
    "
rm -f dist/.fuente.tar
ls -la dist/hinchada-linux-*.tar.gz
