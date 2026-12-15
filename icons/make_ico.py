import io
import os
import struct
from PIL import Image, ImageDraw

here = os.path.dirname(os.path.abspath(__file__))
art = Image.open(os.path.join(here, "ccc.png")).convert("RGBA")

VGA = [(0, 0, 0), (128, 0, 0), (0, 128, 0), (128, 128, 0), (0, 0, 128), (128, 0, 128), (0, 128, 128), (192, 192, 192),
       (128, 128, 128), (255, 0, 0), (0, 255, 0), (255, 255, 0), (0, 0, 255), (255, 0, 255), (0, 255, 255), (255, 255, 255)]


def scaled(px):
    return art.resize((px, px), Image.LANCZOS)


def mask_rows(img):
    px = img.size[0]
    stride = (px + 31) // 32 * 4
    alpha = img.getchannel("A")
    rows = b""
    for y in reversed(range(px)):
        bits = bytearray(stride)
        for x in range(px):
            if alpha.getpixel((x, y)) < 128:
                bits[x // 8] |= 0x80 >> (x % 8)
        rows += bytes(bits)
    return rows


def header(px, bits, colors):
    return struct.pack("<IiiHHIIiiII", 40, px, px * 2, 1, bits, 0, 0, 0, 0, colors, 0)


def pixel_art(px):
    k = px // 16
    img = Image.new("RGBA", (px, px), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    d.rounded_rectangle((0, 0, px - 1, px - 1), 2 * k, fill=(0, 0, 0, 255), outline=(128, 128, 128, 255))
    for i, c in enumerate([(255, 0, 0), (255, 255, 0), (0, 255, 0)]):
        x = 2 * k + i * 2 * k
        d.rectangle((x, 2 * k, x + k - 1, 3 * k - 1), fill=c + (255,))
    d.line((k, 4 * k, px - 1 - k, 4 * k), fill=(128, 128, 128, 255), width=1)
    for y in range(4 * k):
        x = 3 * k + (y if y < 2 * k else 4 * k - 1 - y) // 1
        d.rectangle((x, 6 * k + y, x + k, 6 * k + y), fill=(255, 255, 255, 255))
    d.rectangle((8 * k, 9 * k, 12 * k, 10 * k - 1), fill=(0, 255, 255, 255))
    return img


def bmp16(px):
    img = pixel_art(px)
    palette = Image.new("P", (1, 1))
    palette.putpalette([c for rgb in VGA for c in rgb] + [0] * (256 - 16) * 3)
    index = img.convert("RGB").quantize(palette=palette, dither=Image.Dither.NONE)
    alpha = img.getchannel("A")
    stride = (px * 4 + 31) // 32 * 4
    rows = b""
    for y in reversed(range(px)):
        line = bytearray(stride)
        for x in range(px):
            i = index.getpixel((x, y)) if alpha.getpixel((x, y)) >= 128 else 0
            line[x // 2] |= i << (4 if x % 2 == 0 else 0)
        rows += bytes(line)
    colors = b"".join(struct.pack("<BBBB", b, g, r, 0) for r, g, b in VGA)
    return 16, 4, header(px, 4, 16) + colors + rows + mask_rows(img)


def bmp32(px):
    img = scaled(px)
    rows = b""
    for y in reversed(range(px)):
        for x in range(px):
            r, g, b, a = img.getpixel((x, y))
            rows += struct.pack("<BBBB", b, g, r, a)
    return 0, 32, header(px, 32, 0) + rows + mask_rows(img)


def png(px):
    out = io.BytesIO()
    scaled(px).save(out, "PNG")
    return 0, 32, out.getvalue()


entries = [(16, bmp16(16)), (32, bmp16(32)), (16, bmp32(16)), (32, bmp32(32)), (48, bmp32(48)), (256, png(256))]
data = struct.pack("<HHH", 0, 1, len(entries))
offset = 6 + 16 * len(entries)
for px, (colors, bits, blob) in entries:
    data += struct.pack("<BBBBHHII", px % 256, px % 256, colors, 0, 1, bits, len(blob), offset)
    offset += len(blob)
data += b"".join(blob for _, (_, _, blob) in entries)
with open(os.path.join(here, "ccc.ico"), "wb") as f:
    f.write(data)
