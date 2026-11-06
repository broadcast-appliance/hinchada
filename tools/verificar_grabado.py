#!/usr/bin/env python3
"""verificar_grabado.py — decodifica un grabado.hgr como lo manda el modo grabado y
mira que las vueltas del loop no deriven, que la costura no salte y dónde cae el destello.

Herramienta de desarrollo (usa el ffmpeg del sistema; la hinchada no lo usa nunca):

    python3 -I tools/verificar_grabado.py grabado.hgr [--vueltas 4] [--codec H264|VP8]
            [--alto 720] [--fps 30] [--kbps 1700] [--numero N] [--salida carpeta]

Para cada pista elegida (por omisión, la tasa principal de cada capa, sin número) arma dos
secuencias como las arma el reproductor (src/Grabado.cpp):
  A) la ENTRADA de la fase 0 y después el loop N vueltas (costura + P);
  B) una entrada de otra fase (un PLI a mitad del loop), el resto del loop, el clave de
     entrada en la costura (la referencia de largo plazo no está) y N vueltas más;
y las decodifica con: el decodificador de ffmpeg (h264 / vp8), VideoToolbox (H.264, si
está: -hwaccel videotoolbox) y libvpx (VP8). Mira:
  - que salgan todos los cuadros y sin quejas del decodificador;
  - que las vueltas 2..N sean IDÉNTICAS (bit a bit) entre sí: sin deriva;
  - cuánto difiere la primera vuelta de las demás (PSNR; en H.264 tiene que ser idéntica);
  - en B, que después del clave de la costura todo sea idéntico a A;
  - la marca de sincronía (si el grabado la tiene): brillo de abajo a la derecha por cuadro.
H.264: pone el frame_num con el contador desde el último IDR, como el reproductor.
"""
import argparse
import json
import math
import os
import struct
import subprocess
import sys
import tempfile


def leer_hgr(ruta):
    with open(ruta, 'rb') as f:
        cab = f.read(16)
        if cab[:8] != b'HINCHGRB':
            sys.exit(f'{ruta}: no es un grabado de la hinchada')
        version, largo = struct.unpack('<II', cab[8:16])
        if version < 4:
            sys.exit(f'{ruta}: versión {version} (esta herramienta es para la 4: loop sin claves)')
        indice = json.loads(f.read(largo))
        datos = f.read()
    return indice, datos


def bytes_de(datos, c):
    return datos[c[0]:c[0] + c[1]]


def poner_frame_num(b, fn):
    b = bytearray(b)
    i = 0
    while i + 6 <= len(b):
        if b[i] == 0 and b[i + 1] == 0 and b[i + 2] == 0 and b[i + 3] == 1:
            assert b[i + 4] & 0x1f == 1 and b[i + 5] & 0xE0 == 0xE0, 'P con otra forma'
            b[i + 5] = (b[i + 5] & 0xE1) | ((fn & 15) << 1)
            i += 5
        i += 1
    return bytes(b)


def secuencia(p, datos, vueltas, fase_pli=None):
    """Lo que manda el reproductor: lista de (bytes, es_clave, fase)."""
    n = len(p['cuadros'])
    cada = p['entrada_cada']
    out = []
    fn = 0
    lt = False
    if fase_pli is None:
        fase = 0
    else:
        fase = fase_pli
    e = fase // cada
    out.append((bytes_de(datos, p['entradas'][e]), True, fase))
    lt = fase == 0
    fn = 0
    pos = (fase + 1) % n
    total = (n - fase - 1) + vueltas * n
    for _ in range(total):
        if pos == 0 and not lt:
            out.append((bytes_de(datos, p['entradas'][0]), True, 0))
            lt = True
            fn = 0
        else:
            fn = (fn + 1) % 16
            b = bytes_de(datos, p['cuadros'][pos])
            if p['codec'] == 'H264':
                b = poner_frame_num(b, fn)
            out.append((b, False, pos))
        pos = (pos + 1) % n
    return out


def escribir(seq, codec, ancho, alto, fps, ruta):
    with open(ruta, 'wb') as f:
        if codec == 'H264':
            for b, _, _ in seq:
                f.write(b)
        else:
            f.write(b'DKIF' + struct.pack('<HHIHHIIII', 0, 32, 0x30385056, ancho, alto, fps, 1, len(seq), 0))
            for i, (b, _, _) in enumerate(seq):
                f.write(struct.pack('<IQ', len(b), i))
                f.write(b)


def decodificar(ruta, codec, ancho, alto, como):
    args = ['ffmpeg', '-hide_banner', '-v', 'warning']
    if como == 'videotoolbox':
        args += ['-hwaccel', 'videotoolbox']
    if codec == 'H264':
        args += ['-f', 'h264']
    else:
        args += ['-f', 'ivf']
        if como == 'libvpx':
            args += ['-c:v', 'libvpx']
    args += ['-i', ruta, '-fps_mode', 'passthrough', '-f', 'rawvideo', '-pix_fmt', 'gray', '-']
    r = subprocess.run(args, capture_output=True)
    tam = ancho * alto
    cuadros = [r.stdout[i:i + tam] for i in range(0, len(r.stdout) - tam + 1, tam)]
    quejas = [l for l in r.stderr.decode(errors='replace').splitlines() if l.strip()]
    return cuadros, quejas


def psnr(a, b):
    if a == b:
        return math.inf
    s = 0
    for x, y in zip(a[::7], b[::7]):  # una muestra de los píxeles alcanza
        s += (x - y) * (x - y)
    mse = s / len(a[::7])
    return 10 * math.log10(255 * 255 / mse) if mse > 0 else math.inf


def brillo_marca(c, ancho, alto):
    w, h = (ancho // 8) & ~1, (alto // 8) & ~1
    x0, y0 = (ancho - w) & ~1, (alto - h) & ~1
    suma = 0
    cuenta = 0
    for y in range(y0 + 2, y0 + h - 2, 2):
        fila = c[y * ancho + x0 + 2: y * ancho + x0 + w - 2: 2]
        suma += sum(fila)
        cuenta += len(fila)
    return suma / max(1, cuenta)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('hgr')
    ap.add_argument('--vueltas', type=int, default=4)
    ap.add_argument('--codec')
    ap.add_argument('--alto', type=int)
    ap.add_argument('--fps', type=int)
    ap.add_argument('--kbps', type=int)
    ap.add_argument('--numero', type=int, default=-1, help='la variante con ese número (−1: las comunes)')
    ap.add_argument('--salida')
    a = ap.parse_args()
    indice, datos = leer_hgr(a.hgr)
    sinc = indice.get('sincronia', False)
    pistas = [p for p in indice['pistas'] if p['numero'] == a.numero]
    if a.codec:
        pistas = [p for p in pistas if p['codec'] == a.codec.upper()]
    if a.alto:
        pistas = [p for p in pistas if p['alto'] == a.alto]
    if a.fps:
        pistas = [p for p in pistas if p['fps'] == a.fps]
    if a.kbps:
        pistas = [p for p in pistas if p['kbps'] == a.kbps]
    else:  # la tasa principal de cada capa
        vistas = set()
        elegidas = []
        for p in sorted(pistas, key=lambda p: -p['kbps']):
            k = (p['codec'], p['alto'], p['fps'])
            if k not in vistas:
                vistas.add(k)
                elegidas.append(p)
        pistas = elegidas
    carpeta = a.salida or tempfile.mkdtemp(prefix='verificar-hgr-')
    os.makedirs(carpeta, exist_ok=True)
    mal = 0
    print(f'largo {indice["largo_s"]} s, entradas cada {indice["entrada_cada_s"]} s, clave_max {indice.get("clave_max")}, '
          f'sincronía {"sí" if sinc else "no"}')
    for p in pistas:
        n = len(p['cuadros'])
        ancho, alto, codec = p['ancho'], p['alto'], p['codec']
        tam_loop = [c[1] for c in p['cuadros']]
        prom = sum(tam_loop) / n
        claves = [c[1] for c in p['entradas']]
        print(f'\n{codec} {ancho}x{alto} {p["fps"]} cps {p["kbps"]} kbps: {n} cuadros, costura {tam_loop[0]} B, '
              f'promedio {prom:.0f} B, máximo del loop {max(tam_loop[1:])} B ({max(tam_loop[1:]) / prom:.1f}x), '
              f'{len(claves)} entradas de {min(claves)}..{max(claves)} B ({claves[0] / prom:.1f}x la de la fase 0, '
              f'{max(claves) / prom:.1f}x la mayor)')
        decos = ['ffmpeg'] + (['videotoolbox'] if codec == 'H264' else ['libvpx'])
        fase_pli = p['entrada_cada'] * max(1, len(p['entradas']) // 2)
        for nombre, fpli in (('A entrada 0', None), (f'B PLI en la fase {fase_pli}', fase_pli)):
            seq = secuencia(p, datos, a.vueltas, fpli)
            ruta = os.path.join(carpeta, f'{codec}-{alto}p{p["fps"]}-{"A" if fpli is None else "B"}.{"h264" if codec == "H264" else "ivf"}')
            escribir(seq, codec, ancho, alto, p['fps'], ruta)
            for como in decos:
                cuadros, quejas = decodificar(ruta, codec, ancho, alto, como)
                linea = f'  {nombre:22} {como:12}: {len(cuadros)}/{len(seq)} cuadros'
                if len(cuadros) != len(seq):
                    mal += 1
                    linea += '  FALTAN CUADROS'
                if quejas:
                    mal += 1
                    linea += f'  {len(quejas)} quejas: {quejas[0][:100]}'
                # Las vueltas completas: empiezan en los cuadros con fase 0 de la secuencia.
                inicios = [i for i, (_, _, f) in enumerate(seq) if f == 0 and i + n <= len(cuadros)]
                vueltas = [cuadros[i:i + n] for i in inicios]
                if len(vueltas) >= 3:
                    iguales = all(v == vueltas[1] for v in vueltas[2:])
                    linea += f'; vueltas 2..{len(vueltas)} {"idénticas" if iguales else "DISTINTAS (deriva)"}'
                    if not iguales:
                        mal += 1
                    peor = min(psnr(x, y) for x, y in zip(vueltas[0], vueltas[1]))
                    linea += f'; 1.ª vs 2.ª: {"idéntica" if peor == math.inf else f"PSNR mín {peor:.1f} dB"}'
                    if sinc and como == decos[0]:
                        br = [brillo_marca(c, ancho, alto) for c in vueltas[1]]
                        prendidos = [i for i, x in enumerate(br) if x > 128]
                        linea += f'; destello en los cuadros {prendidos} (brillo {br[0]:.0f}, resto ≤ {max(br[1:]):.0f})'
                print(linea)
    print(f'\n{"todo bien" if mal == 0 else f"{mal} problemas"} (secuencias en {carpeta})')
    return 1 if mal else 0


if __name__ == '__main__':
    sys.exit(main())
