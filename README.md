# ESP32 WiFi Radar 📡

**Sense movement in a room using only WiFi. No camera, no wearables, one ~₹300 ESP32 board.**

![3D view: MOTION DETECTED and PERSON STILL](docs/preview.png)

A tiny ESP32-C3 reads **WiFi Channel State Information (CSI)** from your home router. When someone moves, their body disturbs the WiFi signal. The board measures that disturbance about 80–100 times a second, and your laptop turns it into a live 3D "hologram" view.

Inspired by the viral [RuView](https://github.com/ruvnet/RuView) project, but built from scratch to be **small, readable and runnable on the cheapest board**.

---

## What it can and can't do

| ✅ Can | ❌ Can't (with one board) |
|---|---|
| Detect motion in a room | Track real body pose or skeleton |
| Tell "someone is moving" from "room is still" | Count how many people are there |
| Sense movement through a wall (signal permitting) | Identify who the person is |

> The walking skeleton in the 3D view is a **visualization driven by the motion signal**. It is not real pose tracking. The floor tiles flicker with the real WiFi subcarrier data.

---

## How it works

```
Laptop ──UDP pings (100/s)──► Router ──WiFi──► ESP32-C3
                                                  │ reads CSI on every packet
Laptop ◄──── 64 subcarrier amplitudes (UDP) ──────┘
  │
  ├─ normalize each frame (cancels router auto-gain jumps)
  ├─ motion score = how much each subcarrier wobbles over 1 s
  ├─ 10 s calibration of the still room → threshold
  └─ browser 3D view (Three.js) via Server-Sent Events
```

1. **Generate traffic:** the laptop sends tiny UDP packets to the ESP32 through the router.
2. **Capture CSI:** each packet the router sends gives the ESP32 a CSI reading, 64 subcarriers × (real, imaginary).
3. **Stream it:** the ESP32 converts each subcarrier to amplitude `√(re² + im²)` and sends the 64 values back to the laptop.
4. **Detect motion:** in a still room the amplitudes are steady. A moving body makes them wobble.
5. **Visualize:** a 2D chart (`wifi_radar.py`) or a 3D hologram in the browser (`wifi_radar_3d.py`).

---

## Hardware

- **ESP32-C3 SuperMini.** Any ESP32 / ESP32-C3 / ESP32-S3 should work.
- A 2.4 GHz WiFi router. ESP32 can't see 5 GHz networks.
- A laptop on the same network (Mac, Windows or Linux).

## Setup

### 1. Flash the board

1. Install the **Arduino IDE** and the board package **"esp32 by Espressif" (v3.x)**.
2. Open `firmware/wifi_radar_esp32/wifi_radar_esp32.ino`.
3. Set `SSID` and `PASS` at the top. The SSID must match **exactly**, including spaces and capitals.
4. Choose **Tools → Board → ESP32C3 Dev Module** (or your board).
5. C3 SuperMini only: set **Tools → USB CDC On Boot → Enabled**.
6. Upload, then open Serial Monitor at **115200** and note the IP:
   ```
   Connected! ESP32 IP: 192.168.1.4
   ```

### 2. Run the laptop side

```bash
cd laptop
pip3 install -r requirements.txt

# 3D hologram view (opens in your browser)
python3 wifi_radar_3d.py 192.168.1.4

# or the simple 2D chart
python3 wifi_radar.py 192.168.1.4
```

For the **first 10 seconds**, keep the room still or step out while it calibrates. After that, walk around.

**3D view keys:** drag to orbit, scroll to zoom, `R` toggles auto-rotate, `C` recalibrates.

---

## Troubleshooting

| Problem | Fix |
|---|---|
| Upload fails: `No serial data received` | Hold **BOOT**, tap **RST**, release BOOT, click Upload, then tap **RST** when it's done. |
| Serial Monitor blank on C3 | Enable **USB CDC On Boot**. RST briefly disconnects USB, so wait for it to reconnect. |
| `NO_AP_FOUND` | Wrong SSID (check spaces vs underscores) or a 5 GHz-only network. The boot log lists visible networks. |
| Slow to connect / boot loop on C3 SuperMini | Keep `WiFi.setTxPower(WIFI_POWER_8_5dBm)`. It's a known antenna quirk. Move closer to the router. |
| Never shows MOTION | Check `signal X / Y` at the bottom-right. If Y is huge, something moved during calibration, so press `C` to recalibrate. Or lower `SENSITIVITY`. |
| Noisy / false alarms | Weak signal (RSSI below about -80 dBm), fans or curtains. Move the board closer and walk **between** the board and the router. |
| "Waiting for ESP32…" | Is another radar script still running? Only one can use port 5001. Also allow Python through the firewall. |

---

## Ideas to build on

- Telegram or phone alert when motion is detected while you're away
- Auto lights or fan when someone enters
- No-camera activity check for elderly family members
- More boards and a trained model for counting people or fall detection

## Credits

- CSI API: [Espressif ESP-IDF](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/api-guides/wifi-driver/wifi-vendor-features.html)
- Inspiration: [RuView](https://github.com/ruvnet/RuView)
- Built by [Sudhakaran (SK)](https://www.linkedin.com/in/sudhakaran1444/), [@iam.sudhakaran](https://instagram.com/iam.sudhakaran), with help from Claude.

## License

Apache License 2.0. See [LICENSE](LICENSE).
