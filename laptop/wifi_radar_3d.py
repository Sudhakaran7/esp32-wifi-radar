#!/usr/bin/env python3
"""
WiFi Vision 3D - laptop side.

Usage:
    pip3 install numpy
    python3 wifi_radar_3d.py <ESP32_IP>

Keep radar3d.html in the SAME folder as this file.
Opens http://localhost:8000 in your browser with the 3D view.
First 10 seconds = calibration: keep the room still.
"""
import json
import socket
import struct
import sys
import threading
import time
import webbrowser
from collections import deque
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

import numpy as np

if len(sys.argv) < 2:
    sys.exit("Usage: python3 wifi_radar_3d.py <ESP32_IP>")

ESP_IP = sys.argv[1]
PING_PORT, CSI_PORT = 5000, 5001
WEB_PORT = int(sys.argv[2]) if len(sys.argv) >= 3 else 8000
RATE_HZ = 100
WINDOW = 100       # frames per motion score (~1 s)
CALIB_S = 10
HOLD_S = 1.5
SENSITIVITY = 4.0  # lower = more sensitive
HTML_PATH = Path(__file__).with_name("radar3d.html")

frames = deque(maxlen=WINDOW * 2)
lock = threading.Lock()
rx_total = 0
running = True
pub = {"state": "waiting", "score": 0.0, "thr": 1.0, "fps": 0.0, "rssi": 0, "dev": [], "calib_left": CALIB_S}
pub_lock = threading.Lock()
recal = threading.Event()  # set from the browser (press C) to recalibrate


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
    r.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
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


def processor():
    calib, calib_start, thr, last_motion = [], None, None, 0.0
    rate_t, rate_n, fps = time.time(), 0, 0.0
    while running:
        time.sleep(0.05)
        if recal.is_set():
            recal.clear()
            calib, calib_start, thr = [], None, None
            print("Recalibrating... keep still for 10 s")
        with lock:
            snap = list(frames)
            total = rx_total
        now = time.time()
        if now - rate_t >= 1:
            fps = (total - rate_n) / (now - rate_t)
            rate_t, rate_n = now, total

        out = {"fps": round(fps, 1)}
        if len(snap) < WINDOW or (now - snap[-1][0]) > 2.5:
            out.update(state="waiting")
            with pub_lock:
                pub.update(out)
            continue

        n = len(snap[-1][2])
        snap = [f for f in snap if len(f[2]) == n][-WINDOW:]
        A = np.stack([f[2] for f in snap])
        keep = A.mean(axis=0) > 2  # drop empty guard subcarriers
        if keep.sum() < 10:
            continue
        B = A[:, keep]
        B = B / B.mean(axis=1, keepdims=True)  # cancel auto-gain jumps
        sd = B.std(axis=0)
        score = float(sd.mean() * 100)
        # per-subcarrier "disturbance" for the floor tiles (0..1)
        dev = np.clip(np.abs(B[-1] - B.mean(axis=0)) / (sd + 1e-3) / 3.0, 0, 1)

        out.update(score=round(score, 2), rssi=int(snap[-1][1]), dev=[round(float(v), 2) for v in dev])

        if thr is None:
            if calib_start is None:
                calib_start = now
            calib.append(score)
            left = CALIB_S - (now - calib_start)
            if left > 0:
                out.update(state="calibrating", calib_left=int(left) + 1)
            else:
                # robust stats: one bump during calibration can't blow up the threshold
                c = np.array(calib[len(calib) // 3:])
                med = float(np.median(c))
                mad = float(np.median(np.abs(c - med)) * 1.4826)
                thr = med + max(SENSITIVITY * mad, 0.35 * med)
                thr = float(min(thr, 1.8 * med))
                print(f"Calibrated: baseline {med:.2f} (spread {mad:.2f}), threshold {thr:.2f}")
        if thr is not None:
            if score > thr:
                last_motion = now
            out.update(thr=round(thr, 2), state="motion" if now - last_motion < HOLD_S else "still")

        with pub_lock:
            pub.update(out)


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        if self.path in ("/", "/index.html"):
            try:
                body = HTML_PATH.read_bytes()
            except FileNotFoundError:
                self.send_error(500, "radar3d.html not found next to wifi_radar_3d.py")
                return
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif self.path == "/recalibrate":
            recal.set()
            self.send_response(204)
            self.end_headers()
        elif self.path == "/stream":
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-cache")
            self.send_header("Connection", "keep-alive")
            self.end_headers()
            try:
                while running:
                    with pub_lock:
                        payload = json.dumps(pub)
                    self.wfile.write(f"data: {payload}\n\n".encode())
                    self.wfile.flush()
                    time.sleep(0.05)
            except (BrokenPipeError, ConnectionResetError):
                pass
        else:
            self.send_error(404)


if __name__ == "__main__":
    if not HTML_PATH.exists():
        sys.exit(f"Put radar3d.html in the same folder: {HTML_PATH.parent}")
    for fn in (sender, receiver, processor):
        threading.Thread(target=fn, daemon=True).start()
    server = ThreadingHTTPServer(("127.0.0.1", WEB_PORT), Handler)
    server.daemon_threads = True
    url = f"http://localhost:{WEB_PORT}"
    print(f"WiFi Vision running -> {url}  (Ctrl+C to stop)")
    threading.Timer(1.0, lambda: webbrowser.open(url)).start()
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        running = False
        server.shutdown()
