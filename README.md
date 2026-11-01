# hinchada

Una hinchada entera entrando a la sala: prueba de carga WebRTC con **video y audio de
verdad**, para un servidor **LiveKit** (el propio, self-hosted) y para el **gateway de
BroadcastAppliance**.

Cada participante es un cliente WebRTC completo (libwebrtc M123, la de Chrome): codifica
VP8/H.264/VP9/AV1 y Opus, publica con simulcast como el SDK oficial, obedece lo que pide el
servidor (dynacast, stream adaptativo, ping, salida, reconexión) y **decodifica** lo que
recibe. Mientras corre muestra, cada segundo, el ancho de banda (subida/bajada, total y por
stream), pérdida, RTT, jitter, cuadros enviados/recibidos/decodificados, capas de simulcast
activas, nivel y cortes del audio, la CPU libre de la máquina y la CPU/memoria de los
procesos que se le pidan (el servidor si corre en la misma máquina). Al final deja un informe
HTML con gráficos (sin nada de internet) y un JSON para comparar corridas.

Hasta miles de participantes: con varios procesos y varias máquinas coordinadas, y con el
modo «compartido» (una codificación por capa repartida a todos los que publican: el servidor
ve el mismo tráfico con la CPU de uno).

## Compilar

Todo lo que necesita está vendoreado en `extern/` (nada del sistema en runtime):

```sh
make deps        # libwebrtc M123 (Shiguredo), mbedtls, nlohmann-json, cacert.pem (verificados por hash)
make             # build/hinchada
make pruebas     # tests del núcleo
make paquete     # dist/hinchada-macos-arm64/ y su .tar.gz: copiar a otra máquina y correr
```

`HINCHADA_CACHE=/otra/carpeta make deps` toma los archivos ya bajados de otra carpeta (si
coinciden con el hash) antes de ir a internet.

- **macOS** (arm64): Apple clang y CMake ≥ 3.24, Ninja.
- **Linux** (x86_64): clang (libwebrtc de Linux trae la libc++ de Chromium adentro y solo
  enlaza con clang): `CC=clang CXX=clang++ make`.
- **Windows** (x86_64): clang-cl o MSVC con CRT estática (`/MT`), como libwebrtc.

El paquete es una carpeta con `hinchada`, `cacert.pem`, `perfiles/` y este README. En otra
máquina se descomprime y se corre: no instala nada ni necesita bibliotecas del sistema.

## Probar contra LiveKit

```sh
# El secreto de la API NUNCA en la línea de comandos ni en archivos en claro:
export LIVEKIT_API_SECRET=…            # o, guardado cifrado una sola vez:
./hinchada clave guardar --credencial lk-propio      # lo pide sin mostrarlo
#                                                      y después: --credencial lk-propio

./hinchada --url wss://lk.ejemplo.com --api-key APIxxxx --participantes 10 --durante 2m \
           --prometheus http://lk.ejemplo.com:6789/metrics
```

Con un `livekit-server --dev` en la misma máquina (clave `devkey`, secreto `secret`):

```sh
LIVEKIT_API_SECRET=secret ./hinchada --url ws://127.0.0.1:7880 --api-key devkey \
    --participantes 10 --vista 640x360 --durante 2m --vigilar livekit-server
```

### Qué hace cada participante (fiel al SDK oficial)

Contra el protocolo de `livekit/protocol` (commit 46332a036e25, el de livekit-server
v1.13.11) y el comportamiento del SDK de JavaScript 2.23 (protocolo de cliente 17):

- **Camino v1** (`/rtc/v1`, una sola PeerConnection, el defecto del SDK 2.x): la oferta
  inicial va con la unión (`JoinRequest.publisher_offer`) con los canales `_reliable` y
  `_lossy` y 3+3 secciones recvonly; lo recibido llega por la misma conexión
  (`mid_to_track_id`); si el servidor pide más secciones (`MediaSectionsRequirement`) se
  agregan y se renegocia. Si el servidor no conoce `/rtc/v1` (404), cae al **camino v0**
  (`/rtc`, dos PeerConnection: publicador y suscriptor), como el SDK. `--camino v0|v1` lo fija.
- **Publica** con `AddTrackRequest` + transceptor sendonly. Video con las capas de simulcast
  del SDK: para 720p, `q` 320×180 a 160 kbps y 20 fps, `h` 640×360 a 450 kbps y 20 fps, `f`
  1280×720 a 1,7 Mbps y 30 fps (VP8 por defecto). Audio Opus a 48 kbps con RED primero.
- **Dynacast**: `SubscribedQualityUpdate` apaga y prende las capas que nadie mira
  (`encodings[].active`). Se ve en «capas activas».
- **Stream adaptativo**: por cada video recibido pide el tamaño en que lo ve (`--vista`,
  `UpdateTrackSettings`); el servidor manda la capa que corresponde.
- **Suscripción**: a todos (`auto_subscribe`), a ninguno o a los primeros N que publican
  (`--suscribir N`, `UpdateSubscription`).
- Ping/pong con los tiempos que da el `JoinResponse`, `Leave`, `refresh_token`, reconexión
  completa si se corta (y se cuenta).

El protocolo está escrito a mano (formato de cable de protobuf, `src/Protobuf.*`): son veinte
mensajes, los campos que no se conocen se saltean solos (un servidor más nuevo no rompe nada)
y así no hace falta vendorear protobuf ni protoc.

## Probar contra el gateway de BroadcastAppliance

Cada participante entra como un invitado de la página `/guest/` (canal `/ws` v1):
`POST /api/join` con el PIN de la sala, `auth` con el token de un solo uso, `hello`,
`publish`, oferta/respuesta/ICE por el canal, ping cada 15 s y vuelta con `resume`/`key` si
se corta. Publica una sola codificación hasta 720p30 a 1,5 Mbps con Opus y recibe el retorno;
obedece los pedidos de calidad del operador (`calidad-360p`/`720p`) y de la grilla
(`calidad-grilla-*`) con la misma regla que la página (vale la menor).

```sh
export HINCHADA_PIN=…        # el PIN de la sala (o --credencial NOMBRE / --secreto-env VAR)
./hinchada --servidor gateway --url https://IP_DE_LA_CAJA:PUERTO --inseguro \
           --participantes 10 --durante 2m --vigilar ba-gateway
```

`--inseguro` hace falta si la caja usa su certificado propio. Ojo: el gateway limita los
intentos de entrada por IP (`/api/join`), así que para muchos invitados conviene repartir
entre varias máquinas.

## Perfiles

Todo lo de la línea de comandos se puede poner en un JSON (`--perfil archivo.json`), con las
mismas claves sin los guiones, y además **grupos** con roles y proporciones. Ver `perfiles/`:

- `dynacast.json`: un orador y tres que lo miran chico: el servidor apaga sus capas h y f.
- `sala-50.json`: 50 que publican 720p y se ven todos en mosaico.
- `rampa.json`: entra de a 10 cada 30 s hasta encontrar el límite (CPU, pérdida, decodificados, fallidos).
- `asamblea-2000.json`: 20 oradores, 80 micrófonos, 1900 que miran; para varias máquinas.

Atajos de la línea de comandos: `--participantes N --publicadores N|P% --solo-audio N|P%`
(el resto solo mira), `--video 720p|WxH@fps|archivo.y4m`, `--audio si|no|archivo.wav`,
`--simulcast`, `--codec`, `--suscribir`, `--vista`. `hinchada ayuda` muestra todo.

El video sale de un patrón en movimiento que cuesta codificar como una cámara (o de un
`.y4m` propio: `ffmpeg -i video.mp4 -pix_fmt yuv420p video.y4m`); el audio, de un tono con
ruido o de un `.wav`. Nada suena por los parlantes: el audio recibido se decodifica y se mide.

## Escala

- **Modo real** (`--modo real`, el defecto): cada participante codifica su video y su audio.
  Da la CPU de un cliente de verdad; sirve para decenas por máquina.
- **Modo compartido** (`--modo compartido`): una codificación por capa (por tamaño, fps y
  bitrate) y la misma salida para todos los que publican. Cada participante sigue teniendo su
  pila entera (paquetes, retransmisiones, control de congestión, dynacast: una capa que el
  servidor no pide no se entrega). Para cientos o miles.
- **Decodificar** (`--decodificar todo|nada|P%`): cuánto video recibido se decodifica de
  verdad; el resto se recibe y se descarta (cuenta igual en bytes, pérdida, jitter).
- **Varios procesos**: en macOS libwebrtc espera los sockets con `select()` (tope de 1024
  descriptores por proceso), así que hinchada reparte solo en procesos de hasta 150
  participantes (`--por-proceso`, `--procesos`). En Linux, 500 por proceso.
- **Varias máquinas**: en una, `hinchada coordinar --trabajadores 3 --url … --perfil …`; en
  cada una de las otras, `HINCHADA_CLAVE=… hinchada trabajar --coordinador IP:7890`. El
  coordinador firma los tokens (el secreto no sale de su máquina), reparte, junta las
  muestras y arma un solo informe.
- **El servidor**: si LiveKit expone Prometheus (`prometheus.port` en su configuración),
  `--prometheus http://servidor:6789/metrics`. Si no, en el servidor:
  `HINCHADA_CLAVE=… hinchada sonda --coordinador IP_DEL_PROBADOR:7890 --vigilar livekit-server`
  (con `--abierto` en el `correr` del probador, o con `coordinar`).

## Lo que queda

Carpeta de salida (`--salida`, por defecto `hinchada-<fecha>`): `muestras.jsonl` (una línea
por segundo, `--detalle` agrega cada stream), `informe.json` (resumen + series) e
`informe.html`.

## El secreto

- Nunca por línea de comandos (`--secreto` se rechaza) ni en un perfil.
- Variable de entorno (`LIVEKIT_API_SECRET` o la que diga `--secreto-env`), o
- almacén cifrado: `hinchada clave guardar --credencial NOMBRE` lo guarda con AES-256-GCM
  en `credenciales/` al lado del programa (o `--credenciales DIR`); la clave del almacén es
  un archivo al lado (0600) o sale de la frase de `HINCHADA_FRASE` (que no se guarda).
- No se imprime nunca; el informe dice de dónde salió, no cuál es.
