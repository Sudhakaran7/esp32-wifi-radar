#!/usr/bin/env python3
"""
WiFi Motion Radar - laptop side.

Usage:
    pip install numpy matplotlib
    python wifi_radar.py <ESP32_IP>

Laptop must be on the same WiFi/router as the ESP32.
First 10 seconds = calibration: keep the room EMPTY (or sit perfectly still).
"""
import socket
import struct
import sys
import threading
import time
from collections import deque

import numpy as np
import matplotlib.pyplot as plt
from matplotlib.animation import FuncAnimation

if len(sys.argv) < 2:
    sys.exit("Usage: python wifi_radar.py <ESP32_IP>")

ESP_IP = sys.argv[1]
PING_PORT, CSI_PORT = 5000, 5001
RATE_HZ = 100      # pings per second sent to ESP32
WINDOW = 100       # frames used for one motion score (~1 s)
HISTORY = 500      # frames shown in the heatmap (~5 s)
CALIB_S = 10       # calibration seconds
HOLD_S = 1.5       # keep "MOTION" on for this long after last spike
SENSITIVITY = 4.0  # lower = more sensitive, higher = fewer false alarms

frames = deque(maxlen=HISTORY)  # (time, rssi, amplitudes)
lock = threading.Lock()
rx_total = 0
running = True


def sender():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    gap = 1.0 / RATE_HZ
    nxt = time.perf_counter()
    while running:
        try:
            s.sendto(b"p", (ESP_IP, PING_PORT))
        except OSError:
            pass
        nxt += gap
        d = nxt - time.perf_counter()
        if d > 0:
            time.sleep(d)
        else:
            nxt = time.perf_counter()


def receiver():
    global rx_total
    r = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    r.bind(("0.0.0.0", CSI_PORT))
    r.settimeout(0.5)
    while running:
        try:
            data, _ = r.recvfrom(512)
        except socket.timeout:
            continue
        if len(data) < 2:
            continue
        rssi, n = struct.unpack_from("bB", data, 0)
        if n == 0 or len(data) < 2 + n:
            continue
        amp = np.frombuffer(data, dtype=np.uint8, count=n, offset=2).astype(np.float32)
        with lock:
            frames.append((time.time(), rssi, amp))
            rx_total += 1


def motion_score(A):
    """How much the WiFi 'fingerprint' is wobbling. Still room = low, movement = high."""
    keep = A.mean(axis=0) > 2               # drop empty guard/null subcarriers
    if keep.sum() < 10:
        return 0.0
    A = A[:, keep]
    A = A / A.mean(axis=1, keepdims=True)   # cancel router auto-gain jumps
    return float(A.std(axis=0).mean() * 100)


threading.Thread(target=sender, daemon=True).start()
threading.Thread(target=receiver, daemon=True).start()

plt.style.use("dark_background")
fig, (ax1, ax2) = plt.subplots(2, 1, figsize=(9, 7), gridspec_kw={"height_ratios": [2, 1]})
fig.canvas.manager.set_window_title("WiFi Motion Radar")
title = fig.suptitle("Starting...", fontsize=22, fontweight="bold")
scores = deque(maxlen=300)
line, = ax2.plot([], [], lw=2, color="#00e5ff")
thr_line = ax2.axhline(0, ls="--", color="red", alpha=0.7)
ax2.set_xlim(0, scores.maxlen)
ax2.set_ylabel("motion score")

state = {"calib_start": None, "calib": [], "thr": None, "last_motion": 0.0,
         "rate_t": time.time(), "rate_n": 0, "fps": 0.0}


def update(_):
    with lock:
        snap = list(frames)
        total = rx_total

    now = time.time()
    if now - state["rate_t"] >= 1:
        state["fps"] = (total - state["rate_n"]) / (now - state["rate_t"])
        state["rate_t"], state["rate_n"] = now, total

    if len(snap) < WINDOW:
        title.set_text(f"Waiting for CSI... ({len(snap)} frames)")
        title.set_color("white")
        return

    n = len(snap[-1][2])
    snap = [f for f in snap if len(f[2]) == n]
    A = np.stack([f[2] for f in snap])
    s = motion_score(A[-WINDOW:])
    scores.append(s)

    # Heatmap: each row = one subcarrier, colour = signal strength over time
    ax1.clear()
    ax1.imshow(A.T, aspect="auto", origin="lower", cmap="magma", interpolation="nearest")
    ax1.set_ylabel("WiFi subcarrier")
    ax1.set_xticks([])
    ax1.set_title(f"CSI live  |  {state['fps']:.0f} frames/s  |  RSSI {snap[-1][1]} dBm",
                  fontsize=10)

    line.set_data(range(len(scores)), list(scores))
    top = max(max(scores) * 1.2, (state["thr"] or 0) * 1.5, 1)
    ax2.set_ylim(0, top)

    if state["thr"] is None:
        if state["calib_start"] is None:
            state["calib_start"] = now
        el = now - state["calib_start"]
        state["calib"].append(s)
        if el < CALIB_S:
            title.set_text(f"Calibrating - keep room still ({CALIB_S - el:.0f}s)")
            title.set_color("#aaaaaa")
            return
        c = np.array(state["calib"][len(state["calib"]) // 3:])
        med = float(np.median(c))
        mad = float(np.median(np.abs(c - med)) * 1.4826)
        thr = med + max(SENSITIVITY * mad, 0.35 * med)
        state["thr"] = float(min(thr, 1.8 * med))  # one bump can't blow up the threshold
        thr_line.set_ydata([state["thr"], state["thr"]])
        print(f"Calibrated: baseline {med:.2f} (spread {mad:.2f}), threshold {state['thr']:.2f}")

    if s > state["thr"]:
        state["last_motion"] = now
    if now - state["last_motion"] < HOLD_S:
        title.set_text("MOTION DETECTED")
        title.set_color("#ff3b3b")
    else:
        title.set_text("Room still")
        title.set_color("#3bff7a")


anim = FuncAnimation(fig, update, interval=100, cache_frame_data=False)
try:
    plt.show()
finally:
    running = False
