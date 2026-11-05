#!/usr/bin/env python3
"""把 MNIST 收成 14x14，训练一层隐藏层的网络，导出板子上的权重。

板子上的前向计算和这里的矩阵乘法是同一件事：
每个输出 = 输入逐个相乘再相加，加上该神经元自己的偏置。
隐藏层后面加 ReLU（负数变成 0）。输出层不做 ReLU，板子上再转成百分比。

用法：
    python3 tools/digit/train_digit.py
生成：
    demos/digit/src/nn_weights.c
"""

import gzip
import struct
import urllib.request
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[2]
OUT_C = ROOT / "demos" / "digit" / "src" / "nn_weights.c"
DATA = Path("/tmp/mnist-digit")
BASES = (
    "https://storage.googleapis.com/cvdf-datasets/mnist/",
    "https://ossci-datasets.s3.amazonaws.com/mnist/",
)
FILES = (
    "train-images-idx3-ubyte.gz",
    "train-labels-idx1-ubyte.gz",
    "t10k-images-idx3-ubyte.gz",
    "t10k-labels-idx1-ubyte.gz",
)

NN_IN = 14 * 14
NN_HID = 32
NN_OUT = 10
SEED = 1
EPOCHS = 12
BATCH = 128
LR = 1e-3


def download():
    DATA.mkdir(parents=True, exist_ok=True)
    for name in FILES:
        dest = DATA / name
        if dest.exists() and dest.stat().st_size > 0:
            continue
        last = None
        for base in BASES:
            try:
                print(f"get {base}{name}")
                urllib.request.urlretrieve(base + name, dest)
                last = None
                break
            except Exception as exc:
                last = exc
                print(f"  fail: {exc}")
        if last is not None:
            raise SystemExit(f"MNIST 下载失败: {name}: {last}")


def load_images(path):
    with gzip.open(path, "rb") as f:
        magic, n, rows, cols = struct.unpack(">IIII", f.read(16))
        if magic != 2051 or rows != 28 or cols != 28:
            raise SystemExit(f"bad image file {path}")
        raw = np.frombuffer(f.read(), dtype=np.uint8)
    return raw.reshape(n, rows, cols)


def load_labels(path):
    with gzip.open(path, "rb") as f:
        magic, n = struct.unpack(">II", f.read(8))
        if magic != 2049:
            raise SystemExit(f"bad label file {path}")
        raw = np.frombuffer(f.read(), dtype=np.uint8).copy()
    return raw


def to_input(imgs):
    """2x2 取平均，收成 14x14，像素改成 0..1。和板子上送进网络的格式一致。"""
    x = imgs.astype(np.float32)
    x = x.reshape(-1, 14, 2, 14, 2).mean(axis=(2, 4))
    return (x / 255.0).reshape(-1, NN_IN)


def relu(z):
    return np.maximum(z, 0.0)


def softmax(z):
    z = z - z.max(axis=1, keepdims=True)
    e = np.exp(z)
    return e / e.sum(axis=1, keepdims=True)


def forward(x, w1, b1, w2, b2):
    z1 = x @ w1.T + b1
    h = relu(z1)
    z2 = h @ w2.T + b2
    return z1, h, z2


def accuracy(x, y, w1, b1, w2, b2):
    _, _, z2 = forward(x, w1, b1, w2, b2)
    pred = z2.argmax(axis=1)
    return float((pred == y).mean())


def train():
    rng = np.random.default_rng(SEED)
    x_train = to_input(load_images(DATA / "train-images-idx3-ubyte.gz"))
    y_train = load_labels(DATA / "train-labels-idx1-ubyte.gz")
    x_test = to_input(load_images(DATA / "t10k-images-idx3-ubyte.gz"))
    y_test = load_labels(DATA / "t10k-labels-idx1-ubyte.gz")

    w1 = rng.normal(0, np.sqrt(2.0 / NN_IN), (NN_HID, NN_IN)).astype(np.float32)
    b1 = np.zeros(NN_HID, np.float32)
    w2 = rng.normal(0, np.sqrt(2.0 / NN_HID), (NN_OUT, NN_HID)).astype(np.float32)
    b2 = np.zeros(NN_OUT, np.float32)
    slots = [w1, b1, w2, b2]
    m = [np.zeros_like(p) for p in slots]
    v = [np.zeros_like(p) for p in slots]
    step = 0
    idx = np.arange(x_train.shape[0])

    for epoch in range(EPOCHS):
        rng.shuffle(idx)
        for start in range(0, idx.shape[0], BATCH):
            sel = idx[start:start + BATCH]
            xb = x_train[sel]
            yb = y_train[sel]
            noise = rng.normal(0, 0.08, xb.shape).astype(np.float32)
            xb = np.clip(xb + noise, 0.0, 1.0)
            n = xb.shape[0]
            z1, h, z2 = forward(xb, w1, b1, w2, b2)
            p = softmax(z2)
            yhot = np.zeros_like(p)
            yhot[np.arange(n), yb] = 1.0
            dz2 = (p - yhot) / n
            dw2 = dz2.T @ h
            db2 = dz2.sum(axis=0)
            dh = dz2 @ w2
            dz1 = dh * (z1 > 0)
            dw1 = dz1.T @ xb
            db1 = dz1.sum(axis=0)
            grads = (dw1, db1, dw2, db2)
            step += 1
            b1c = 1.0 - 0.9 ** step
            b2c = 1.0 - 0.999 ** step
            for i, g in enumerate(grads):
                g = g.astype(np.float32) + 1e-4 * slots[i]
                m[i] = 0.9 * m[i] + 0.1 * g
                v[i] = 0.999 * v[i] + 0.001 * (g * g)
                slots[i] -= LR * (m[i] / b1c) / (np.sqrt(v[i] / b2c) + 1e-8)

        acc = accuracy(x_test, y_test, w1, b1, w2, b2)
        print(f"epoch {epoch + 1:2d}  test acc {acc:.4f}")

    return w1, b1, w2, b2, accuracy(x_test, y_test, w1, b1, w2, b2)


def emit(name, arr, lines):
    flat = arr.astype(np.float32).reshape(-1)
    lines.append(f"const float {name}[{flat.size}] = {{")
    row = []
    for i, val in enumerate(flat):
        row.append(f"{val:.7e}f")
        if len(row) == 8 or i + 1 == flat.size:
            lines.append("    " + ", ".join(row) + ",")
            row = []
    lines.append("};")
    lines.append("")


def write_c(w1, b1, w2, b2, acc):
    lines = [
        "/* 由 tools/digit/train_digit.py 生成，不要手改。",
        " * 输入是 14x14 灰度（0 是纸，1 是笔画）。",
        f" * MNIST 测试集准确率 {acc:.4f}。",
        " * 排列：第 j 个神经元的权重紧挨着放，长度等于该层输入个数。",
        " */",
        '#include "nn.h"',
        "",
    ]
    emit("nn_w1", w1, lines)
    emit("nn_b1", b1, lines)
    emit("nn_w2", w2, lines)
    emit("nn_b2", b2, lines)
    OUT_C.parent.mkdir(parents=True, exist_ok=True)
    OUT_C.write_text("\n".join(lines) + "\n")
    print(f"wrote {OUT_C}  acc {acc:.4f}")


def main():
    download()
    w1, b1, w2, b2, acc = train()
    if acc < 0.90:
        raise SystemExit(f"准确率太低: {acc:.4f}")
    write_c(w1, b1, w2, b2, acc)


if __name__ == "__main__":
    main()
