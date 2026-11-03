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
  1280×720 a 1,7 Mbps y 30 fps (H.264 por defecto: ver «El códec»). Audio Opus a 48 kbps con RED primero.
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

Cada participante entra como un invitado de la página `/guest/` (canal `/ws` v1,
docs/arquitectura/06-canal-web.md de broadcast-appliance): `POST /api/join` con el PIN de
la sala, `auth` con el token de un solo uso, `hello`, `publish`/`admitted`, oferta/respuesta/ICE
por el canal, ping cada 15 s y vuelta con `resume`/`key` si se corta. Publica Opus y la
**cámara en dos capas** (§7): alta hasta 720p a 1,5 Mbps (por ese transceptor recibe el
retorno) y baja 180p a 15 cps y 150 kbps, con `capas: {alta, baja}` en la oferta; obedece
cada `{type:"capas"}` (prende y pausa) y los topes del operador (`calidad-360p/720p/max`) y
de la grilla (`calidad-grilla-*`) sobre la alta. Diferencia con la página: la baja sale de
su propia fuente a 15 cps (en libwebrtc una pista compartida por dos transceptores entrega a
los dos el fps del más lento; en Chrome cada sender recorta por su lado).

```sh
export HINCHADA_PIN=…        # el PIN de la sala (o --credencial NOMBRE / --secreto-env VAR)
./hinchada --servidor gateway --url https://IP_DE_LA_CAJA:PUERTO --inseguro \
           --participantes 10 --durante 2m --vigilar ba-gateway
```

`--inseguro` hace falta si la caja usa su certificado propio. Ojo: el gateway limita los
intentos de entrada por IP (`/api/join`), así que para muchos invitados conviene repartir
entre varias máquinas.

**Por el TURN de la caja** (como un invitado que viene por pinggy): `--turn udp|tcp|mezcla:PCT`
pide `GET /api/ice`, se queda con las URL de ese transporte y arma la conexión con política
`relay` (solo candidatos del TURN). En la mezcla, PCT % van por TCP, repartidos parejo por
número de invitado. Sirve contra el TURN local (`--url http://127.0.0.1:8787`: /api/ice da el
de la IP de la LAN), contra el de otra máquina por la LAN y contra los extremos públicos de
pinggy (`--url` con la dirección pública: /api/ice contesta `turn:x.a.pinggy.link:PUERTO`). El
TURN tiene que estar prendido en la caja (pinggy + «TURN por el túnel»; para UDP, «turnUdp»).
`--turn-host HOST` cambia el host de esas URL. Cada muestra dice por dónde va cada invitado
(`camino`: `relay/udp`, `relay/tcp`, `host`…) y, del retorno, lo que recibe: cuadros, tamaño,
congelamientos, jitter, pérdida, NACK y PLI que pidió, el jitter buffer, el primer cuadro y la
edad de lo que se reproduce (estimatedPlayoutTimestamp: vale con la caja en la misma máquina o
con los relojes sincronizados). `--entrada-cada 0` los hace entrar a todos a la vez.

## Integrantes de la asamblea (la sesión remota del gateway)

`--servidor integrantes` hace entrar a los **integrantes de una asamblea** por la sesión
remota de BroadcastAppliance (docs/funciones/SESION-REMOTA.md y PRUEBA-ASAMBLEA.md de
broadcast-appliance) como desde su celular, por el mismo camino que la página `/sesion/`:

1. WebSocket a `/ws?sesion`; el primer mensaje con el link personal y el PIN
   (`{type:"auth", i, t, pin, registrar:true}`) o con usuario y contraseña (`{u, clave}`).
   La sala le da un **token de aparato** y las veces siguientes entra con él (como el celular
   que ya dijo el PIN una vez).
2. `hola`, ping cada 15 s y la **foto de su cámara** (un JPEG con su número grande: una por
   segundo mientras espera, cada 3 s habilitado), para que el operador lo vea en el Recinto.
3. Espera que lo **habiliten**. Habilitado, recibe el programa (la «vista», un WebRTC que solo
   recibe) y, si le toca, **pide la palabra**.
4. Con la palabra (`{type:"medios", activo:true}`) abre el WebRTC hacia la sala con el
   micrófono y la cámara en **dos capas** (alta 720p y baja 180p a 15 cps, con su número en el
   video) y obedece `{type:"capas"}`. Al siguiente de la fila la sala se lo abre antes
   (`previo`).
5. Con una **votación abierta**, si le toca, vota a los pocos segundos y espera la confirmación.
6. Si la sala lo saca (`cortado`), no vuelve; si se le cae la red, vuelve solo.

Las credenciales salen de un archivo que arma la app (Asamblea → Conexiones remotas →
Prueba de asamblea: integrantes de PRUEBA que la app borra al terminar):

```json
{"version": 1, "integrantes": [
  {"id": "prueba-01", "nombre": "Prueba 01", "banca": "P01",
   "link": "https://10.0.0.2:8789/sesion/#i=prueba-01&t=…", "pin": "123456",
   "usuario": "prueba01", "clave": "…"}]}
```

```sh
./hinchada --servidor integrantes --url https://IP_DE_LA_CAJA:8789 --inseguro \
           --integrantes integrantes.json --modo grabado --durante 5m \
           --piden-palabra 30% --votan 90% --voto afirmativo:60,negativo:30,abstencion:10 \
           --reconectan 10% --pin-errado 10% --afuera 20% --con-usuario 20%
```

El **guion** (cuántos de cada cosa, en %): `--afuera` (dicen estar afuera; el gateway solo se
lo cree a un integrante de prueba), `--piden-palabra`, `--votan` y `--voto` (`azar` o las
proporciones por opción: `afirmativo`, `negativo`, `abstencion`, `no_participa`; también
`si`, `no`, `abs`), `--reconectan` (se les corta la red una vez y vuelven con su aparato:
¿la sala los devuelve habilitados?), `--pin-errado` y `--pin-errado-intentos` (con 5, el tope
del gateway, quedan **bloqueados**), `--con-usuario`, `--programa si|no`, `--fotos si|no`. A
quién le toca cada cosa sale del número de cada uno: el % es exacto (30 % de 10 son 3) y es
igual en todas las corridas. Entran todos los del archivo (o los primeros `--participantes`),
de a uno cada `--entrada-cada`. Con la palabra, el micrófono habla todo el tiempo.

Lo que le pasó a cada uno va en cada muestra (`integrante` en `muestras.jsonl`), en la
consola («integrantes: 8 adentro, 2 esperan, 6 habilitados (espera p50 4,1 s), …») y en
`informe.json`: `integrantes` (la ficha de cada uno: entró, cuánto esperó que lo habiliten,
si pidió la palabra y en cuánto se la dieron, en cuánto se conectaron su cámara y su
micrófono, cada voto con su confirmación, sus cortes y si volvió habilitado, si quedó
bloqueado, los rechazos de la sala) y `asamblea` (el resumen y las latencias en p50/p95/máx).
Ver `perfiles/integrantes.json`.

## Perfiles

Todo lo de la línea de comandos se puede poner en un JSON (`--perfil archivo.json`), con las
mismas claves sin los guiones, y además **grupos** con roles y proporciones. Ver `perfiles/`:

- `dynacast.json`: un orador y tres que lo miran chico: el servidor apaga sus capas h y f.
- `sala-50.json`: 50 que publican 720p y se ven todos en mosaico.
- `rampa.json`: entra de a 10 cada 30 s hasta encontrar el límite (CPU, pérdida, decodificados, fallidos).
- `asamblea-2000.json`: 20 oradores, 80 micrófonos, 1900 que miran; para varias máquinas.
- `integrantes.json`: los integrantes de una asamblea por la sesión remota (con `--integrantes`).

Atajos de la línea de comandos: `--participantes N --publicadores N|P% --solo-audio N|P%`
(el resto solo mira), `--video 720p|WxH@fps|archivo.y4m`, `--audio si|no|archivo.wav`,
`--simulcast`, `--codec`, `--suscribir`, `--vista`. `hinchada ayuda` muestra todo.

### El códec

Por defecto el video va en **H.264 «constrained baseline»** (`profile-level-id=42e01f`,
`packetization-mode=1`), el que prefiere el gateway (lo codifica y decodifica por hardware:
VideoToolbox en la Mac, Media Foundation en Windows): en la oferta va ese primero (los otros
perfiles de H.264 y VP8 quedan detrás, por si el servidor no lo acepta). `--codec vp8` (o
`vp9`, `av1`) para comparar. El H.264 de hinchada sale de VideoToolbox: en la Mac hay en los
tres modos; en Linux y Windows la libwebrtc que usamos no trae H.264 (sin OpenH264), así que
ahí el video sale en VP8 y se avisa al arrancar («no hay codificador h264 en esta máquina»).
Qué quedó negociado de verdad lo dice el informe, en cada sentido (abajo, «Lo que queda»).

El video sale de un patrón en movimiento que cuesta codificar como una cámara (o de un
`.y4m` propio: `ffmpeg -i video.mp4 -pix_fmt yuv420p video.y4m`); el audio, de un tono con
ruido o de un `.wav`. Nada suena por los parlantes: el audio recibido se decodifica y se mide.

### La definición de cada capa, en el centro de la imagen

Cada capa del simulcast lleva dibujada **en el centro su definición en números grandes**
(«720p», «360p», «180p») y abajo, más chico, el tamaño y los fps de esa capa
(«1280x720 30fps»; en el modo grabado también la tasa grabada: «1280x720 30fps 1700k»). Así,
mirando la grilla de la sala, se ve a simple vista qué capa llega a cada celda y si al
agrandar al que habla sube a la alta. El número del invitado (modo grabado) sigue arriba a la
izquierda; la caja del rótulo (del 28 al 72 % del ancho y del 30 al 70 % del alto, negra,
sin color) no lo pisa. Prendido por omisión en los tres modos; `--rotulo-capa no` lo apaga
(también en un perfil: `"rotulo-capa": false`).

- **Real**: cada codificador de capa recibe el cuadro ya achicado a su tamaño y se le estampa
  su rótulo (sobre una copia: el cuadro de la Emisora es el mismo para todos). Para que haya
  un codificador por capa, con el rótulo hinchada no deja que libvpx haga las tres capas de
  VP8 en uno solo (con H.264 por VideoToolbox ya era uno por capa).
- **Compartido**: lo estampa cada codificación de la Central (una por capa distinta, no por
  invitado).
- **Grabado**: va adentro del `.hgr` (versión 3 del archivo): cada pista se graba con su
  rótulo. Un `grabado.hgr` de antes (versión 2, sin rótulo) se graba de nuevo solo, una vez,
  al arrancar (antes de repartir en procesos); también si se pide `--rotulo-capa no` y el
  archivo tiene el rótulo (o al revés). La ruta y el nombre del archivo no cambian.

El rótulo se dibuja una sola vez por tamaño de capa (letras de 5×7 agrandadas, en una caja
ya armada) y por cuadro solo se copia esa caja: unas filas de memcpy (en 720p, ~160 KB), nada
al lado de codificar.

## Escala

- **Modo real** (`--modo real`, el defecto): cada participante codifica su video y su audio.
  Da la CPU de un cliente de verdad; sirve para decenas por máquina.
- **Modo compartido** (`--modo compartido`): una codificación por capa (por tamaño, fps y
  bitrate) y la misma salida para todos los que publican. Cada participante sigue teniendo su
  pila entera (paquetes, retransmisiones, control de congestión, dynacast: una capa que el
  servidor no pide no se entrega; en el gateway, una capa en pausa por `{type:"capas"}` deja de
  salir). Para cientos o miles.
- **Modo grabado** (`--modo grabado`): nadie codifica nada. `hinchada grabar` codifica UNA VEZ
  el patrón de prueba en todas las capas que piden los servidores y lo guarda en
  `grabado.hgr` (al lado del programa, o `--grabado ARCHIVO`; si no está o es de otra versión,
  la primera corrida lo graba sola, unos minutos): para LiveKit las tres del simulcast
  (q 320×180@20, h 640×360@20, f 1280×720@30), para el gateway la alta 720p30 (y sus topes de
  360p y 180p) y la baja 180p15, cada una en tres a cinco tasas (de 1,7 Mbps a 500 kbps la de
  720p), en VP8 y H.264 (VideoToolbox, «constrained baseline» 42e01f; en Linux y Windows solo
  VP8), con un cuadro clave por loop (`--clave-cada 4s`) en un loop de 4 s (`--largo-grabado`)
  que empieza en uno. Una cámara de verdad no manda cuadros clave periódicos (solo cuando se
  los piden): cada uno tarda en salir (pesa varias veces un cuadro común) y los de atrás
  llegan juntos; con uno cada 2 s, la grilla de personas del gateway perdía ~1,5 % de los
  cuadros de cada cara al ponerse al día (2026-11-02). El patrón es periódico (la cámara va y vuelve, la caja rebota y el
  color da la vuelta justo en el largo del loop): la vuelta no se nota. La tasa principal de
  cada capa se graba además con el **número de cada invitado** sobreimpreso, grande, arriba
  a la izquierda (`--numeros 40` variantes, en `--codecs-numeros vp8,h264`); el invitado N manda
  la variante N (si hay más invitados que variantes, se repiten); las tasas bajas, las que
  se usan cuando la red no da, son comunes, sin número. Audio: Opus a 48 kbps en paquetes
  de 20 ms, de una voz sintética (sílabas, frases, respiros) y paquetes de silencio.
  El grabado no va en el paquete (pesa ~200 MB con los números en los dos codecs): se graba
  en la primera corrida en modo grabado (o con `hinchada grabar`), unos minutos. Uno grabado
  antes de 2026-11-02 (el número solo en VP8) se graba de nuevo solo, una vez, al ver que le
  falta el número en H.264; uno de antes de 2026-11-03 (versión 2, sin la definición de cada
  capa en el centro), también.

  Al publicar, el «codificador» de cada participante es de paso: libwebrtc le sigue pasando
  cuadros a su hora (cuadros vacíos, sin píxeles: nada se genera ni se escala) y por cada
  capa que tiene prendida entrega el cuadro siguiente del archivo, con el tiempo RTP del
  cuadro que entró, la marca de clave y el índice de simulcast; los bytes son los mismos en
  memoria para todos. Obedece igual que el modo real: dynacast y `{type:"capas"}` apagan la
  capa (libwebrtc deja de pasarle cuadros o le da bitrate cero); un pedido de cuadro clave
  (PLI/FIR) o una capa que se prende salta al próximo cuadro clave del archivo de esa capa
  (es el único caso en que se saltea contenido, hasta 2 s); si el control de congestión le
  da menos de lo grabado, cambia a una tasa grabada más baja (y vuelve a subir) en el
  próximo cuadro clave del loop, sin saltar. En la consola: «grabado: saltos a cuadro clave
  N, cambios de tasa M; ritmo (desvío del período) p50/p95/máx» (cuánto se aparta el
  intervalo entre cuadros entregados de 33 ms a 30 cps o 67 ms a 15); en el informe
  `saltosClave`, `cambiosTasa`, `ritmoP95MsMax`, `ritmoMaxMs`. Solo VP8 y H.264 (lo que se
  ofrece en el SDP es lo grabado). En este modo se decodifica el 5 % de lo recibido por
  defecto (para ver que el retorno llega bien; el resto se recibe y se cuenta sin decodificar).
- **Audio como voces** (todos los modos): el audio sintético es una voz con frases y respiros
  (`--voz no`: el tono continuo de antes) y cada participante habla a su ritmo (unos 3–7 s de
  cada 12–20 s, distinto en cada uno) y calla el resto (silencio digital; en los modos
  compartido y grabado va el paquete Opus de silencio). `--hablan K`: de a K por vez, en
  turnos de 6 s que rotan (todos los procesos y máquinas usan el mismo reloj);
  `--hablan todos`: todos siempre. Así la sala no ve a todos hablando a la vez.
- **Decodificar** (`--decodificar todo|nada|P%`): cuánto video recibido se decodifica de
  verdad (todo, salvo en modo grabado: 5 %); el resto se recibe y se descarta (cuenta igual en bytes, pérdida, jitter).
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

## Lo que se midió (una MacBook Pro con Apple Silicon, 8 núcleos, 32 GB)

Con livekit-server 1.13.11 `--dev` en la MISMA máquina (servidor y probador compiten) y otros
procesos pesados andando (carga de la máquina 4–10 antes de cada corrida); 720p con simulcast,
todos ven a todos:

| Corrida | Conectados | Subida / bajada | CPU libre | hinchada | livekit |
|---|---|---|---|---|---|
| 2, vista 720p, 2 min | 2/2 | 4,6 / 3,4 Mbps | 61 % | 0,9 núcleos | 0,06 |
| 10, vista 640×360, 2 min (dynacast apaga f) | 10/10 | 7,2 / 48,7 Mbps, 1740 fps decodificados | 47 % | 2,2 | 0,23 |
| 10, vista 720p (cada uno decodifica 9×720p30) | 10/10 | 22 / 34 Mbps | 5 % | 5,1 | 0,24 |
| rampa real, mosaico 320×180, de a 5 cada 20 s | límite a los 20 (CPU libre < 10 %) | 6 / 104 Mbps, 7600 fps decodificados | 8 % | 4,0 | 0,7 |
| 50 compartido, decodificar 10 %, mosaico | 34/50 (la máquina no da: probador saturado) | 33 / 165 Mbps | 0 % | 3,3 | 3,3 |
| 300 compartido en 2 procesos (10 oradores, 290 miran) | 300 adentro a los 20 s; después 43 % de pérdida | 8 / 140 Mbps | 0 % | 1,7 | 2,1 |

En limpio: en esta Mac, con el servidor al lado, **unos 20 participantes reales** «todos ven a
todos» (lo que cuesta es decodificar lo recibido: 20×19 videos) y **unos 30–40 en modo
compartido**; con muchos que solo miran, varios cientos entran pero el servidor local se ahoga.
Para medir de verdad un servidor hay que poner el probador en otras máquinas (`coordinar`/`trabajar`).
Cuando el probador no da abasto lo dice («sin muestra a tiempo», «trabajadores atrasados»):
esos números son del probador, no del servidor.

## Lo que queda

Carpeta de salida (`--salida`, por defecto `hinchada-<fecha>`): `muestras.jsonl` (una línea
por segundo, `--detalle` agrega cada stream), `informe.json` (resumen + series) e
`informe.html`.

El códec de video **negociado** (de las estadísticas de libwebrtc: el `codec` de cada
outbound-rtp e inbound-rtp, con su `mimeType` y `sdpFmtpLine`), en etiquetas cortas como
`H264 42e01f pm1` o `VP8`:

- `informe.json` → `codecs`: `pedido` (lo de `--codec`), `subida` y `bajada` (cuántos
  participantes suben / reciben del servidor —el retorno— en cada códec) y
  `porParticipante` (`{"carga-0001": {"subida": "H264 42e01f pm1", "bajada": "H264 42e01f pm1"}}`).
  En `resumen`, `codecsSubida` y `codecsBajada`: lo mismo en el último segundo medido.
- `muestras.jsonl`: `codecSubida` y `codecBajada` de cada participante, `codecsSubida` y
  `codecsBajada` en los totales, y `codec` en cada stream (con `--detalle`).
- Consola: «códec ↑ H264 42e01f pm1 ×40  ↓ H264 42e01f pm1 ×40».

## El secreto

- Nunca por línea de comandos (`--secreto` se rechaza) ni en un perfil.
- Variable de entorno (`LIVEKIT_API_SECRET` o la que diga `--secreto-env`), o
- almacén cifrado: `hinchada clave guardar --credencial NOMBRE` lo guarda con AES-256-GCM
  en `credenciales/` al lado del programa (o `--credenciales DIR`); la clave del almacén es
  un archivo al lado (0600) o sale de la frase de `HINCHADA_FRASE` (que no se guarda).
- No se imprime nunca; el informe dice de dónde salió, no cuál es.
