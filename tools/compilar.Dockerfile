# La imagen para compilar hinchada en Docker (Linux y Windows cruzado): Ubuntu 24.04
# x86_64 con las herramientas ya instaladas, para no bajarlas en cada corrida.
# La arman solos tools/compilar-linux-docker.sh y tools/compilar-windows-docker.sh si no está.
FROM ubuntu:24.04
RUN apt-get update -qq \
 && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
      clang cmake ninja-build make git curl ca-certificates unzip zip xz-utils rsync ccache \
 && rm -rf /var/lib/apt/lists/*
