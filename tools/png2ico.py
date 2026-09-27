#!/usr/bin/env python3
"""png2ico.py - embrulha um PNG como imagem única dentro de um .ico.

Uso: python tools/png2ico.py entrada.png saida.ico
O payload PNG vai cru (comprimido), formato suportado no Windows Vista+.
Para dimensões >= 256, os bytes de largura/altura do diretório vão a 0
(convenção ICO; o Windows lê o tamanho real do cabeçalho PNG).
"""
import struct
import sys


def main() -> int:
    if len(sys.argv) != 3:
        print("Uso: python tools/png2ico.py entrada.png saida.ico")
        return 2
    src, dst = sys.argv[1], sys.argv[2]
    with open(src, "rb") as f:
        png = f.read()
    if png[:8] != bytes.fromhex("89504e470d0a1a0a"):
        print("png2ico: entrada não é PNG (magic inválido)")
        return 1
    if len(png) < 33 or png[12:16] != b"IHDR":
        print("png2ico: PNG sem chunk IHDR onde esperado")
        return 1
    w, h = struct.unpack(">II", png[16:24])
    entry = struct.pack(
        "<BBBBHHII",
        0 if w >= 256 else w,
        0 if h >= 256 else h,
        0,
        0,
        1,
        32,
        len(png),
        6 + 16,
    )
    with open(dst, "wb") as f:
        f.write(struct.pack("<HHH", 0, 1, 1))
        f.write(entry)
        f.write(png)
    print("png2ico: %s (%dx%d, %d bytes) -> %s" % (src, w, h, len(png), dst))
    return 0


if __name__ == "__main__":
    sys.exit(main())
