#!/usr/bin/env python3
"""
kobo_show.py — 把任意图片丢给 Kobo N905B 电子墨水仪表盘显示

依赖:
    pip install pillow numpy
python3 kobo_show.py ~/Desktop/ZB_02871.jpeg --host 192.168.0.223

python3 kobo_show.py --watch ~/Desktop/Drop --host 192.168.0.223



用法:
    # 单次显示一张图
    python3 kobo_show.py photo.jpg --host 192.168.1.50

    # 监听文件夹，往里面丢图片就自动显示（Ctrl+C 退出）
    python3 kobo_show.py --watch ~/KoboDrop --host 192.168.1.50

    # 如果显示出来画面方向不对，先用 --rotate 试出正确角度，记下来以后固定用
    python3 kobo_show.py photo.jpg --host 192.168.1.50 --rotate 90

前提:
    设备上已经跑起来 kobo-dashboard-listen.sh，监听 5555 端口。
"""

import argparse
import socket
import sys
import time
from pathlib import Path

import numpy as np
from PIL import Image, ImageOps

DEVICE_WIDTH = 600
DEVICE_HEIGHT = 800
DEVICE_PORT = 5555
PAYLOAD_SIZE = DEVICE_WIDTH * DEVICE_HEIGHT * 2  # RGB565 = 2 bytes/px

SUPPORTED_EXTS = {".jpg", ".jpeg", ".png", ".bmp", ".gif", ".webp", ".tiff"}


def load_and_fit(path: Path, rotate: int, flip: bool, mode: str, dither: bool) -> Image.Image:
    """加载图片，转灰度，按 mode 适配到设备分辨率，返回 800x600 的 'L' 图"""
    img = Image.open(path)
    img = ImageOps.exif_transpose(img)  # 处理手机照片的 EXIF 旋转
    img = img.convert("L")

    if rotate:
        img = img.rotate(-rotate, expand=True)
    if flip:
        img = ImageOps.mirror(img)

    if mode == "cover":
        # 裁剪填满整个屏幕，可能裁掉边缘
        img = ImageOps.fit(img, (DEVICE_WIDTH, DEVICE_HEIGHT), Image.LANCZOS)
    else:
        # contain：完整显示，四周留白（信封边）
        img.thumbnail((DEVICE_WIDTH, DEVICE_HEIGHT), Image.LANCZOS)
        canvas = Image.new("L", (DEVICE_WIDTH, DEVICE_HEIGHT), color=255)
        x = (DEVICE_WIDTH - img.width) // 2
        y = (DEVICE_HEIGHT - img.height) // 2
        canvas.paste(img, (x, y))
        img = canvas

    if dither:
        # 面板只有16级灰阶，抖动过渡区域观感更好（照片类图像建议开）
        img = img.convert("P", palette=Image.ADAPTIVE, colors=16, dither=Image.FLOYDSTEINBERG)
        img = img.convert("L")

    return img


def to_rgb565_bytes(img: Image.Image) -> bytes:
    """灰度图 -> 小端 RGB565 raw bytes"""
    arr = np.asarray(img, dtype=np.uint16)  # (H, W), 0-255
    r = (arr >> 3) & 0x1F
    g = (arr >> 2) & 0x3F
    b = (arr >> 3) & 0x1F
    packed = (r << 11) | (g << 5) | b
    return packed.astype("<u2").tobytes()


def push_to_device(raw_bytes: bytes, host: str, port: int = DEVICE_PORT, timeout: float = 10.0):
    if len(raw_bytes) != PAYLOAD_SIZE:
        raise ValueError(f"payload size mismatch: got {len(raw_bytes)}, expected {PAYLOAD_SIZE}")
    with socket.create_connection((host, port), timeout=timeout) as s:
        s.sendall(raw_bytes)


def show_image(path: Path, host: str, rotate: int, flip: bool, mode: str, dither: bool):
    img = load_and_fit(path, rotate, flip, mode, dither)
    raw = to_rgb565_bytes(img)
    push_to_device(raw, host)
    print(f"[ok] displayed {path.name}")


def watch_folder(folder: Path, host: str, rotate: int, flip: bool, mode: str, dither: bool, interval: float = 1.0):
    folder.mkdir(parents=True, exist_ok=True)
    seen = {p: p.stat().st_mtime for p in folder.iterdir() if p.suffix.lower() in SUPPORTED_EXTS}
    print(f"[watch] monitoring {folder}, drop an image in to display it. Ctrl+C to stop.")
    try:
        while True:
            for p in sorted(folder.iterdir()):
                if p.suffix.lower() not in SUPPORTED_EXTS:
                    continue
                mtime = p.stat().st_mtime
                if p not in seen or seen[p] != mtime:
                    seen[p] = mtime
                    # 给文件写入一点缓冲时间，避免拷贝到一半就读
                    time.sleep(0.3)
                    try:
                        show_image(p, host, rotate, flip, mode, dither)
                    except Exception as e:
                        print(f"[error] {p.name}: {e}", file=sys.stderr)
            time.sleep(interval)
    except KeyboardInterrupt:
        print("\n[watch] stopped")


def main():
    ap = argparse.ArgumentParser(description="把图片显示到 Kobo 电子墨水仪表盘")
    ap.add_argument("image", nargs="?", type=Path, help="要显示的图片路径（单次模式）")
    ap.add_argument("--watch", type=Path, help="监听这个文件夹，自动显示新丢入的图片")
    ap.add_argument("--host", required=True, help="Kobo 设备的 IP 地址")
    ap.add_argument("--rotate", type=int, default=0, choices=[0, 90, 180, 270], help="顺时针旋转角度")
    ap.add_argument("--flip", action="store_true", help="水平镜像")
    ap.add_argument("--fit", choices=["contain", "cover"], default="contain", help="适配模式：contain=完整显示留白，cover=裁剪填满")
    ap.add_argument("--dither", action="store_true", help="16级灰阶抖动，照片类图像建议加上")
    args = ap.parse_args()

    if args.watch:
        watch_folder(args.watch, args.host, args.rotate, args.flip, args.fit, args.dither)
    elif args.image:
        show_image(args.image, args.host, args.rotate, args.flip, args.fit, args.dither)
    else:
        ap.error("需要指定图片路径，或者用 --watch 指定监听文件夹")


if __name__ == "__main__":
    main()
