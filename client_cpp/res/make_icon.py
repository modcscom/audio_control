"""生成客户端图标（扬声器 + 声波），输出多尺寸 .ico"""
import os
import struct

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "app.ico")
SS = 4  # 超采样倍数


def lerp(a, b, t):
    return a + (b - a) * t


def inside_round_rect(x, y, w, h, r):
    if x < 0 or y < 0 or x > w or y > h:
        return 0.0
    # 距边界距离
    cx = min(x, w - x)
    cy = min(y, h - y)
    if cx >= r or cy >= r:
        return 1.0
    dx = r - cx
    dy = r - cy
    return 1.0 if dx * dx + dy * dy <= r * r else 0.0


def point_in_poly(x, y, pts):
    inside = False
    n = len(pts)
    j = n - 1
    for i in range(n):
        xi, yi = pts[i]
        xj, yj = pts[j]
        if (yi > y) != (yj > y):
            xint = (xj - xi) * (y - yi) / (yj - yi + 1e-12) + xi
            if x < xint:
                inside = not inside
        j = i
    return inside


def render(size):
    W = size
    buf = [[(0, 0, 0, 0) for _ in range(W)] for _ in range(W)]
    r = 0.24 * W

    for py in range(W):
        for px in range(W):
            acc = [0.0, 0.0, 0.0, 0.0]
            for sy in range(SS):
                for sx in range(SS):
                    x = px + (sx + 0.5) / SS
                    y = py + (sy + 0.5) / SS
                    a = inside_round_rect(x, y, W, W, r)
                    if a <= 0:
                        continue
                    t = y / W
                    col = (lerp(0x3B, 0x1D, t), lerp(0x82, 0x4E, t), lerp(0xF6, 0xD8, t))
                    # 扬声器主体
                    if 0.20 * W <= x <= 0.32 * W and 0.40 * W <= y <= 0.60 * W:
                        col = (255, 255, 255)
                    # 喇叭锥形
                    if point_in_poly(x, y, [(0.31 * W, 0.335 * W), (0.50 * W, 0.245 * W),
                                            (0.50 * W, 0.755 * W), (0.31 * W, 0.665 * W)]):
                        col = (255, 255, 255)
                    # 两道声波
                    dx = x - 0.50 * W
                    dy = y - 0.50 * W
                    dist = (dx * dx + dy * dy) ** 0.5
                    ang = abs(__import__("math").degrees(__import__("math").atan2(dy, dx)))
                    for rad, half in ((0.19 * W, 0.055 * W), (0.29 * W, 0.048 * W)):
                        if abs(dist - rad) <= half and ang <= 42:
                            col = (255, 255, 255)
                    acc[0] += col[0] * a
                    acc[1] += col[1] * a
                    acc[2] += col[2] * a
                    acc[3] += a
            n = SS * SS
            if acc[3] > 0:
                # 预乘平均
                r_ = int(round(acc[0] / acc[3]))
                g_ = int(round(acc[1] / acc[3]))
                b_ = int(round(acc[2] / acc[3]))
                a_ = int(round(255 * acc[3] / n))
                buf[py][px] = (r_, g_, b_, a_)
    return buf


def to_dib(buf, size):
    # BITMAPINFOHEADER + BGRA 自下而上 + AND mask
    header = struct.pack("<IiiHHIIiiII", 40, size, size * 2, 1, 32, 0,
                         size * size * 4, 0, 0, 0, 0)
    rows = []
    for y in range(size - 1, -1, -1):
        row = bytearray()
        for x in range(size):
            r, g, b, a = buf[y][x]
            row += bytes((b, g, r, a))
        rows.append(bytes(row))
    # AND mask：全 0（使用 alpha 通道），每行补齐 4 字节
    mask_row = b"\x00" * (((size + 31) // 32) * 4)
    mask = mask_row * size
    return header + b"".join(rows) + mask


def main():
    sizes = [16, 32, 48, 64, 128]
    images = []
    for s in sizes:
        buf = render(s)
        images.append((s, to_dib(buf, s)))

    data = bytearray()
    data += struct.pack("<HHH", 0, 1, len(images))
    offset = 6 + 16 * len(images)
    for s, img in images:
        data += struct.pack("<BBBBHHII", 0 if s >= 256 else s, 0 if s >= 256 else s,
                            0, 0, 1, 32, len(img), offset)
        offset += len(img)
    for _, img in images:
        data += img

    with open(OUT, "wb") as f:
        f.write(data)
    print("wrote", OUT, len(data), "bytes")


if __name__ == "__main__":
    main()
