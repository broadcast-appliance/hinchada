# hinchada — Makefile
#
#   make deps       baja (o toma de la caché) y verifica las dependencias en extern/
#   make            compila (build/hinchada)
#   make pruebas    compila y corre los tests
#   make paquete    arma dist/hinchada-<so>-<arq>/ (y su .tar.gz o .zip): todo adentro,
#                   para copiar a otra máquina y correr sin instalar nada
#
# Todo se vendorea en extern/ (nada del sistema en runtime). Una dependencia que
# falta frena la configuración de CMake (no se compila «a medias»).
#
# HINCHADA_CACHE=<carpeta>: otra carpeta con los archivos ya bajados (se copian de
# ahí si coinciden con el hash, antes de ir a internet).

SHELL        := /bin/bash
SHA256       := $(shell sha256sum --version 2>/dev/null | grep -q GNU && echo sha256sum || echo "shasum -a 256")
EXTERN       := extern
DESCARGAS    := $(EXTERN)/.downloads
BUILD        ?= build
JOBS         ?= 2
UNAME_S      := $(shell uname -s)
UNAME_M      := $(shell uname -m)

ifeq ($(UNAME_S),Darwin)
  SO ?= macos
else ifeq ($(UNAME_S),Linux)
  SO ?= linux
else
  SO ?= windows
endif

# --- libwebrtc M123 precompilada (Shiguredo webrtc-build m123.6312.3.5) ----------
WEBRTC_TAG := m123.6312.3.5
WEBRTC_BASE := https://github.com/shiguredo-webrtc-build/webrtc-build/releases/download/$(WEBRTC_TAG)
ifeq ($(SO),macos)
  WEBRTC_ARCH := webrtc.macos_arm64.tar.gz
  WEBRTC_SHA  := e88e16db18a4b0a6b3d21e332dc2937cb8b63ca52bf0ed6876da67c796be7a1e
else ifeq ($(SO),linux)
  WEBRTC_ARCH := webrtc.ubuntu-22.04_x86_64.tar.gz
  WEBRTC_SHA  := 5858e94f14d11da0612b24bd139664281db8e2278885587ef0d2ca614fb9d693
else
  WEBRTC_ARCH := webrtc.windows_x86_64.zip
  WEBRTC_SHA  := a56f41f40fb97e7016e5b2d0e0bf0394bcfc3a0833f5de2984eece8951f101c0
endif

# libwebrtc de Linux está compilada contra la libc++ de Chromium (std::__Cr): se
# compila con esos headers (los commits salen de VERSIONS del SDK).
LIBCXX_COMMIT     := 9d119c1f4a097b7d27210874f4eba3fc91a83a4e
LIBCXX_URL        := https://chromium.googlesource.com/external/github.com/llvm/llvm-project/libcxx/+archive/$(LIBCXX_COMMIT)/include.tar.gz
LIBCXX_TREE_SHA   := 501fb1f30f3d690019f488461af2453d9c5f508f3dd7ee12145da6e63151e425
BUILDTOOLS_COMMIT := f35a7d885ace0b7dd8e8ac2376ca759d3905f4dc
BUILDTOOLS_URL    := https://chromium.googlesource.com/chromium/src/buildtools/+/$(BUILDTOOLS_COMMIT)/third_party/libc++
LIBCXX_CFG_SHA    := 6feb8f5430ffa14ca3c32638ac55f40b8f513f615ed650a6f4bb99f35d92ca8e
LIBCXX_ASSERT_SHA := 84a4c12bc4870c0f5d23b940ce5f38248bc2d2abfdcd4462f81d3a2761e6f29a

# --- Las demás (código fuente) ---------------------------------------------------
MBEDTLS_URL    := https://codeload.github.com/Mbed-TLS/mbedtls/tar.gz/refs/tags/v3.6.2
MBEDTLS_ARCH   := mbedtls-v3.6.2.tar.gz
MBEDTLS_SHA    := f4a876b1f6921ad0aefb445f974ef62414d33928640b2c45555c5e64a196a1a8
MBEDTLS_FW_URL := https://codeload.github.com/Mbed-TLS/mbedtls-framework/tar.gz/94599c0e3b5036e086446a51a3f79640f70f22f6
MBEDTLS_FW_ARCH:= mbedtls-framework-94599c0e.tar.gz
MBEDTLS_FW_SHA := 632d5aa4dd2e4179f9d648be12af9a9c3158d7f503a93e70e651751b5f31257c
JSON_URL       := https://codeload.github.com/nlohmann/json/tar.gz/refs/tags/v3.11.3
JSON_ARCH      := nlohmann-json-v3.11.3.tar.gz
JSON_SHA       := 0d8ef5af7f9794e3263480193c491549b2ba6cc74bb018906202ada498a79406
CACERT_URL     := https://curl.se/ca/cacert-2026-08-13.pem
CACERT_SHA     := f66dff1bdf8f96060b8177976f8b7d9254bc89bc4db933d769f7384d28480bc9

.PHONY: all deps deps-webrtc deps-mbedtls deps-json deps-cacert configurar compilar pruebas paquete limpiar ayuda windows

all: compilar

ayuda:
	@sed -n '3,12p' Makefile

# bajar URL ARCHIVO SHA: de la caché, de HINCHADA_CACHE o de internet; siempre verificado.
define bajar
	@mkdir -p "$(DESCARGAS)"
	@a="$(DESCARGAS)/$(2)"; \
	if [ -f "$$a" ] && [ "$$($(SHA256) "$$a" | cut -d' ' -f1)" = "$(3)" ]; then \
	  echo "[deps] $(2): ya está y verifica"; \
	elif [ -n "$(HINCHADA_CACHE)" ] && [ -f "$(HINCHADA_CACHE)/$(2)" ] && [ "$$($(SHA256) "$(HINCHADA_CACHE)/$(2)" | cut -d' ' -f1)" = "$(3)" ]; then \
	  echo "[deps] $(2): copiado de $(HINCHADA_CACHE)"; cp "$(HINCHADA_CACHE)/$(2)" "$$a"; \
	else \
	  echo "[deps] $(2): bajando $(1)"; \
	  curl -fL --retry 3 --connect-timeout 30 -o "$$a.part" "$(1)" \
	    && [ "$$($(SHA256) "$$a.part" | cut -d' ' -f1)" = "$(3)" ] && mv "$$a.part" "$$a" \
	    || { echo "[deps] ERROR $(2): falló la descarga o no coincide el hash" >&2; rm -f "$$a.part"; exit 1; }; \
	fi
endef

deps: deps-webrtc deps-mbedtls deps-json deps-cacert
	@echo "[deps] listo ($(SO))"

deps-webrtc:
	$(call bajar,$(WEBRTC_BASE)/$(WEBRTC_ARCH),$(WEBRTC_ARCH),$(WEBRTC_SHA))
	@if [ -f "$(EXTERN)/webrtc/$(SO)/include/api/peer_connection_interface.h" ]; then \
	  echo "[deps] libwebrtc: ya extraída en $(EXTERN)/webrtc/$(SO)"; \
	else \
	  rm -rf "$(EXTERN)/webrtc/$(SO)" "$(EXTERN)/.webrtc-x" && mkdir -p "$(EXTERN)/.webrtc-x" "$(EXTERN)/webrtc"; \
	  case "$(WEBRTC_ARCH)" in *.zip) unzip -q -o "$(DESCARGAS)/$(WEBRTC_ARCH)" -d "$(EXTERN)/.webrtc-x";; \
	    *) tar xzf "$(DESCARGAS)/$(WEBRTC_ARCH)" -C "$(EXTERN)/.webrtc-x";; esac; \
	  mv "$(EXTERN)/.webrtc-x/webrtc" "$(EXTERN)/webrtc/$(SO)" && rm -rf "$(EXTERN)/.webrtc-x"; \
	  echo "[deps] libwebrtc: extraída en $(EXTERN)/webrtc/$(SO)"; \
	fi
ifeq ($(SO),linux)
	@d="$(EXTERN)/webrtc/linux"; \
	if [ -f "$$d/libcxx/include/vector" ]; then echo "[deps] libc++ (Chromium): ya está"; else \
	  mkdir -p "$$d/libcxx/include" && curl -fsSL --retry 5 "$(LIBCXX_URL)" | tar xz -C "$$d/libcxx/include" \
	  && test "$$(cd $$d/libcxx/include && find . -type f | LC_ALL=C sort | xargs $(SHA256) | $(SHA256) | cut -d' ' -f1)" = "$(LIBCXX_TREE_SHA)" \
	  || { echo "[deps] ERROR libc++: descarga o hash" >&2; rm -rf "$$d/libcxx"; exit 1; }; fi; \
	mkdir -p "$$d/buildtools-libcxx"; \
	for f in __config_site:$(LIBCXX_CFG_SHA) __assertion_handler:$(LIBCXX_ASSERT_SHA); do \
	  n=$${f%%:*}; h=$${f##*:}; o="$$d/buildtools-libcxx/$$n"; \
	  if [ -f "$$o" ] && [ "$$($(SHA256) "$$o" | cut -d' ' -f1)" = "$$h" ]; then continue; fi; \
	  curl -fsSL --retry 5 "$(BUILDTOOLS_URL)/$$n?format=TEXT" | base64 -d > "$$o.part" \
	    && [ "$$($(SHA256) "$$o.part" | cut -d' ' -f1)" = "$$h" ] && mv "$$o.part" "$$o" \
	    || { echo "[deps] ERROR libc++: $$n" >&2; rm -f "$$o.part"; exit 1; }; \
	done
endif

deps-mbedtls:
	$(call bajar,$(MBEDTLS_URL),$(MBEDTLS_ARCH),$(MBEDTLS_SHA))
	$(call bajar,$(MBEDTLS_FW_URL),$(MBEDTLS_FW_ARCH),$(MBEDTLS_FW_SHA))
	@if [ -f "$(EXTERN)/mbedtls/framework/CMakeLists.txt" ]; then echo "[deps] mbedtls: ya extraído"; else \
	  rm -rf "$(EXTERN)/mbedtls" && mkdir -p "$(EXTERN)/mbedtls" \
	  && tar xzf "$(DESCARGAS)/$(MBEDTLS_ARCH)" -C "$(EXTERN)/mbedtls" --strip-components=1 \
	  && rm -rf "$(EXTERN)/mbedtls/framework" && mkdir -p "$(EXTERN)/mbedtls/framework" \
	  && tar xzf "$(DESCARGAS)/$(MBEDTLS_FW_ARCH)" -C "$(EXTERN)/mbedtls/framework" --strip-components=1 \
	  && echo "[deps] mbedtls: extraído"; fi

deps-json:
	$(call bajar,$(JSON_URL),$(JSON_ARCH),$(JSON_SHA))
	@if [ -f "$(EXTERN)/nlohmann-json/single_include/nlohmann/json.hpp" ]; then echo "[deps] nlohmann-json: ya extraído"; else \
	  rm -rf "$(EXTERN)/nlohmann-json" && mkdir -p "$(EXTERN)/nlohmann-json" \
	  && tar xzf "$(DESCARGAS)/$(JSON_ARCH)" -C "$(EXTERN)/nlohmann-json" --strip-components=1 \
	  && echo "[deps] nlohmann-json: extraído"; fi

deps-cacert:
	@mkdir -p "$(EXTERN)/cacert"
	@a="$(EXTERN)/cacert/cacert.pem"; \
	if [ -f "$$a" ] && [ "$$($(SHA256) "$$a" | cut -d' ' -f1)" = "$(CACERT_SHA)" ]; then echo "[deps] cacert: ya está"; else \
	  curl -fL --retry 3 -o "$$a.part" "$(CACERT_URL)" && [ "$$($(SHA256) "$$a.part" | cut -d' ' -f1)" = "$(CACERT_SHA)" ] \
	  && mv "$$a.part" "$$a" || { echo "[deps] ERROR cacert" >&2; rm -f "$$a.part"; exit 1; }; fi

configurar:
	@test -f "$(BUILD)/build.ninja" || cmake -S . -B "$(BUILD)" -G Ninja -DCMAKE_BUILD_TYPE=Release -Wno-dev

compilar: configurar
	cmake --build "$(BUILD)" -j$(JOBS)

pruebas: compilar
	ctest --test-dir "$(BUILD)" -j$(JOBS) --output-on-failure

# En Docker no hay .git (se compila de un git archive): el script pasa HINCHADA_VERSION.
VERSION := $(or $(HINCHADA_VERSION),$(shell git describe --always --dirty 2>/dev/null),sin-git)
PAQUETE := hinchada-$(SO)-$(UNAME_M)
paquete: compilar
	rm -rf "dist/$(PAQUETE)" && mkdir -p "dist/$(PAQUETE)"
	cmake --install "$(BUILD)" --prefix "dist/$(PAQUETE)"
	@echo "$(VERSION)" > "dist/$(PAQUETE)/VERSION"
ifeq ($(SO),windows)
	cd dist && rm -f "$(PAQUETE).zip" && zip -qr "$(PAQUETE).zip" "$(PAQUETE)"
	@echo "dist/$(PAQUETE).zip"
else
	cd dist && tar czf "$(PAQUETE).tar.gz" "$(PAQUETE)"
	@echo "dist/$(PAQUETE).tar.gz"
endif

# Windows x64 desde Linux (o desde Docker: tools/compilar-windows-docker.sh): clang-cl +
# lld-link con el CRT/SDK de Microsoft en extern/msvc (tools/win-toolchain.sh).
windows:
	tools/win-toolchain.sh
	$(MAKE) deps SO=windows
	@test -f build-windows/build.ninja || cmake -S . -B build-windows -G Ninja -DCMAKE_BUILD_TYPE=Release \
	    -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/windows-clang-cl.cmake -DBUILD_TESTING=OFF
	cmake --build build-windows -j$(JOBS)
	rm -rf dist/hinchada-windows-x86_64 && mkdir -p dist/hinchada-windows-x86_64
	cmake --install build-windows --prefix dist/hinchada-windows-x86_64
	@echo "$(VERSION)" > dist/hinchada-windows-x86_64/VERSION
	@# El .tar.gz siempre (es el que toma broadcast-appliance: deps-hinchada); el .zip si hay zip.
	cd dist && rm -f hinchada-windows-x86_64.zip hinchada-windows-x86_64.tar.gz && tar czf hinchada-windows-x86_64.tar.gz hinchada-windows-x86_64 && \
	  { ! command -v zip >/dev/null || zip -qr hinchada-windows-x86_64.zip hinchada-windows-x86_64; }

limpiar:
	rm -rf "$(BUILD)" build-windows dist
