<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/images/logo/banniere-sombre.webp">
    <img src="docs/images/logo/banniere-clair.webp" alt="OpenProfalux: open firmware to control radio roller shutters and gates from Home Assistant" width="600">
  </picture>
</p>

<p align="center"><a href="README.md">Français</a> · <b>English</b></p>

**Control your roller shutters and your gate from Home Assistant with a ~€15 ESP32, locally, without the manufacturer's gateway.**

Open-source ESP32 + CC1101 firmware for radio roller shutters and gates: **Profalux 868 MHz**
(MAI-EMPX / MAI-EMNOE motors) and the brands sharing its protocol (Eveno, FranciaFlex), **CAME
gates** (433.92 MHz), **Somfy RTS** (433.42 MHz) and **Velux io-homecontrol** shutters (868.95 MHz). Everything runs locally: no proprietary
gateway, no wire to pull, and for Profalux no manufacturer key to know. Remote control through
the cloud is **optional** and adds to local control without taking anything away from it
([docs/CLOUD.md](docs/CLOUD.md), in French).

The project started with Profalux, and that is where it is most proven. **CAME gates** are driven
by replay. **Somfy RTS** is validated in service at a user's home, on an external venetian blind
(J4 WT motor, Soliris RTS receiver); other RTS motors are still to be confirmed. **Velux io-homecontrol** shutters are driven at two users' homes, one solar and one wired. With
**Somfy io**, a first motor is controlled, to be confirmed on others: details below.

> The documentation in `docs/` is written in French. Questions and issues in English (or German)
> are welcome.

📖 **Step-by-step build, photos and the full reverse-engineering story**: [www.isno.fr/en/projects/openprofalux](https://www.isno.fr/en/projects/openprofalux)

🔌 **Nothing to wire**: I have a board made that integrates everything out of the box (ESP32-S3, 433 and 868 MHz radios each on its own SMA connector, USB-C, ESD protection) and runs this same firmware: [ISNO Super on isno.fr](https://www.isno.fr/boutique/isno-super).

## Install without compiling anything

1. Open **[www.isno.fr/en/install](https://www.isno.fr/en/install)** in Chrome or Edge, on a
   computer, and pick your board there.
2. Plug the board in over USB and click "Install": the page writes the latest release. Nothing to
   download or install on the computer.
3. The box opens a Wi-Fi network named `OpenProfalux_XXXX`: join it and give it your home Wi-Fi.
   The page then shows the address where to find it, such as `http://openprofalux-xxxx.local`:
   write it down, it is the one you will use from then on.
4. At that address, open the **Appareils** (devices) tab to add a shutter. If the radio module is
   wired wrongly, a red banner says so at the top of every page.

## The idea: clone a remote, don't break the crypto

Profalux remotes use KeeLoq (rolling code), so a frame should in principle be impossible to
replay. I spent days hunting for the manufacturer key... before trying the simplest thing, the
one I should have tried first:

> **The motor accepts a replayed frame.** The anti-replay counter is **not** checked by the
> receiver: a captured frame transmitted again moves the shutter, even after the real remote has
> been used in between. So **no key is needed** to control by replay.

OpenProfalux therefore **clones** a remote, without any crypto: you capture the ▲ / ■ / ▼ frames
of a real remote, name them, and replay them on demand from Home Assistant. That's it. The
manufacturer key, explored at length (see `firmware-capture-test/` and `docs/`), turned out to be
unnecessary for control by replay.

## Two ways to control

- **Replay**: capture a command from the real remote, then transmit it again. No key, and it
  works as soon as an original remote is within range of the box.
- **Enrollment**: after hearing the shutter's original remote once, the box creates its own
  identity, which the motor learns, and then generates its own rolling-code frames. It no longer
  needs to replay captured frames, and depending on the motor generation this is the most
  reliable method.

Which one to use depends on the motor: see compatibility below.

## Compatibility

Hardware confirmed by user reports (conditions and details in
[docs/COMPATIBILITE.md](docs/COMPATIBILITE.md), in French and English):

| Brand | Models | Confirmed method |
|---|---|---|
| Profalux | PFX range, NeoSol S300, MOT-PX3R10 solar motor | replay and/or enrollment depending on generation |
| Eveno | Zuni-R | replay or enrollment (868.33 MHz, auto-tune if needed) |
| FranciaFlex | M4G | enrollment (the motor limits the number of remotes) |
| Velux (io) | 3UR B01 and 3ZR B01 remotes | enrollment (868.95 MHz, from 0.2.24) |
| CAME (gates) | AF43S receiver + TOP-432 remote | replay (fixed OOK code, 433.92 MHz) |

The Profalux carrier varies by generation (**868.350 to 868.425 MHz**). For an older shutter or
another brand, a radio profile or a custom frequency can be set in the UI (symptoms and steps in
[docs/COMPATIBILITE.md](docs/COMPATIBILITE.md)).

### Velux io-homecontrol, Somfy RTS and Somfy io

The same box can transmit other protocols, next to the Profalux core:

- **Somfy RTS** (433.42 MHz, [#73](https://github.com/Isno-Open/OpenProfalux/issues/73)): you
  create a virtual shutter (24-bit address + rolling code), pair it with the motor using its PROG
  button, then control it. The transmission reproduces the short press of the original remote
  (short burst): that is what triggers the full travel, including on venetian blind receivers,
  where a long press tilts the slats instead of running the full travel. Validated on one Soliris
  Mod/Var receiver; other receivers still need confirming.
- **io-homecontrol** ([#87](https://github.com/Isno-Open/OpenProfalux/issues/87)), from version **0.2.24**:
  - **Velux**: confirmed by two users, vodhash on a solar shutter (3UR B01 remote,
    [#118](https://github.com/Isno-Open/OpenProfalux/pull/118)) and joe288 on three wired shutters (3ZR B01
    remote). The box is paired using the original remote, which keeps working. The shutter sends nothing
    back: its position is estimated. The box listens either to io, or to Profalux and Somfy RTS, never
    both: from 0.2.25, it follows the original remote only if it has nothing but io shutters. With a Profalux
    shutter added, commands work, but that remote is not followed;
  - **Somfy io**, from version **0.2.25**: **a first motor controlled**, at lecanard38's home. Only one
    report so far, to be confirmed on other motors. If the shutter moves briefly during pairing but does
    not obey, its motor may be full: see
    [docs/COMPATIBILITE.md](docs/COMPATIBILITE.md#moteur-somfy-io-plein).

## What the firmware does (`firmware/`)

- **Home Assistant** (MQTT discovery): one *cover* per shutter (open / close / stop / position), plus a **firmware update** entity, an **RF listening** switch, a **last frame** sensor and the **battery level** of each remote. MQTT in clear or TLS.
- **Built-in web UI**: control, learning, calibration, RF monitor, settings.
- **Learning**: capture ▲/▼/■ from a real remote, or enroll a shutter.
- **Position** estimated from travel time (up/down calibration, re-sync at the end stops).
- **Follows the real remote**: ▲/▼ starts the motor, ■ freezes it (press + stop model).
- **Several remotes** per shutter.
- **Backup / restore** of the configuration (names, reference frames, calibration, io keys, MQTT address). Neither the MQTT password nor the frequency correction, which belongs to each radio module.
- **OTA**: web upload, MQTT pull, **check for the latest version on GitHub**, and **automatic rollback** if an image fails to boot (2 partitions).
- Optional **frame capture** to MQTT (deduplicated by serial).
- **Shutters and gates**: the type is set per device (a shutter goes up/down, a gate opens/closes).
- **Raw replay** (OOK) for fixed codes: **CAME** gates, simple 433 remotes, without decoding the protocol.
- **Per-device radio profiles**: frequency, repetition and brand preset set shutter by shutter (several brands on the same radio without interfering), with "Tune to my remote" (RSSI sweep).
- **Group control**: command a group of shutters together.

> **Range during learning.** Capturing a remote and enrolling a shutter go over the radio: keep
> the original remote (and the shutter) within range of the box during these steps. Once the
> shutter is stored, control works at a distance.

→ Details, build and flashing: **[`firmware/README.md`](firmware/README.md)** (in French).

On Mac, a tested procedure installs ESP-IDF v6.1 natively (no fiddly Docker USB):
**[`docs/FLASH-MACOS.md`](docs/FLASH-MACOS.md)** (in French).

## The web interface

Served by the ESP32, no app needed: shutter control, adding devices, calibration, RF monitor and
network settings (Wi-Fi, MQTT, Cloud). It is available in
English and French: it follows your browser, and can be changed in **System > Device > Display**. In the same
place, the shutter slider is horizontal (the default) or vertical, drawn as a shutter that comes down; both choices
are kept in the browser.

<table>
  <tr>
    <td width="50%"><img src="images/ui/pc/volets.webp" alt="Shutters tab"><br><sub><b>Shutters</b>: one card per shutter, estimated position.</sub></td>
    <td width="50%"><img src="images/ui/pc/appareils-ajouter.webp" alt="Add a device"><br><sub><b>Add a device</b>: type, brand, then method.</sub></td>
  </tr>
  <tr>
    <td><img src="images/ui/pc/appareils-capturer.webp" alt="Clone a remote"><br><sub><b>Replay</b>: capture ▲/■/▼ from a real remote.</sub></td>
    <td><img src="images/ui/pc/appareils-virtuelle.webp" alt="Create a virtual remote"><br><sub><b>Enrollment</b>: virtual identity learned by the motor.</sub></td>
  </tr>
  <tr>
    <td><img src="images/ui/pc/reseau-wifi.webp" alt="Network, Wi-Fi section"><br><sub><b>Wi-Fi</b>: connecting the box to the network.</sub></td>
    <td><img src="images/ui/pc/reseau-mqtt.webp" alt="Network, MQTT section"><br><sub><b>MQTT</b>: broker and discovery to Home Assistant.</sub></td>
  </tr>
  <tr>
    <td><img src="images/ui/pc/reseau-cloud.webp" alt="Network, Cloud section"><br><sub><b>Cloud</b>: remote control through the ISNO cloud.</sub></td>
    <td><img src="images/ui/pc/systeme-rf.webp" alt="RF monitor"><br><sub><b>RF monitor</b>: every received frame (bits, RSSI, KeeLoq).</sub></td>
  </tr>
</table>

> Screenshots of all seven tabs, desktop and mobile, are in [`images/ui/`](images/ui/).

## Hardware

| Part | Ref | Cost |
|------|-----|------|
| ESP32 (M5Stack ATOM Lite or DevKit) | ESP32-WROOM / PICO | ~€5 to €12 |
| CC1101 868 MHz module | small green 868 module (2 mm pitch pads, not 2.54) | ~€3 |
| 868 MHz antenna | 8.6 cm quarter-wave wire, or SMA helical | ~€2 |

**CC1101 = 3.3 V max, never 5 V.** Frequency depends on the shutter generation (see Compatibility).

### Sensor on the mikroBUS (Super)

A MikroElektronika Click board plugged into the mikroBUS is recognised on its own: the box downloads its driver, checks its signature, and its readings show up in Home Assistant, as a separate device attached to the box. State and choice are in **System > Click board**. First supported Click: the Ambient 6 (illuminance, MIKROE-3444), **not yet tested on real hardware**. Adding a Click does not change this firmware: it takes a single file in [OpenIsnoClick](https://github.com/Isno-Open/OpenIsnoClick).

### Screen on the mikroBUS (Super)

![The OLED C Click screen on the Super: live radio, then the moving shutter](https://www.isno.fr/projets/images/super-oled-volet.gif)

On the [Super board](https://www.isno.fr/en/projects/isno-super), a MikroElektronika **OLED C Click** screen (MIKROE-1585, [in the shop](https://www.isno.fr/en/shop/carte-click-oled-c-ecran-couleur-9696)) plugs into the mikroBUS port, through the [riser](https://www.isno.fr/en/shop/riser-mikrobus) or the corner. It shows the radio live (one curve per band and the last frame received), then the shutter moving, whether the box or its remote sent the command; an arrow tells where the command came from.

Pick it under **System > Click board** (a screen cannot be recognised on its own). Its driver is not in this firmware: it is downloaded from [OpenIsnoClick](https://github.com/Isno-Open/OpenIsnoClick), so the first time needs Internet; it then stays in memory. Other Click boards are presented on [the Super page](https://www.isno.fr/en/projects/isno-super#click-boards-through-the-riser-or-the-corner).

## Boards and build

The pinout does not live in the code: each board is declared in `boards/<board>.json`, and
`tools/gen_board.py` generates `board_pins.h` from it at CMake configure time (nothing generated
is committed). The firmware **reads** these pins, it knows none of them. Adding a board means
adding a `boards/<name>.json`.

| `-DBOARD=` | Board | IDF target |
|---|---|---|
| `isno-super` | ISNO Super (ESP32-S3-MINI-1-N8, built-in CC1101 868) | `esp32s3` |
| `external` | ESP32-WROOM DevKit + external CC1101 | `esp32` |
| `d1-mini` | D1 mini ESP32 + external CC1101 (GDO0 on IO26, SPI 1 MHz) | `esp32` |
| `m5-atom-lite` | M5Stack ATOM Lite + CC1101 on Dupont wires | `esp32` |
| `esp32-poe` | Olimex ESP32-POE + external CC1101 (LAN8720 Ethernet in addition to Wi-Fi) | `esp32` |
| `arduino-nano-esp32` | Arduino Nano ESP32 + external CC1101 (SPI on D10-D13, GDO0 on D2) | `esp32s3` |
| `xiao-esp32c3` | Seeed XIAO ESP32C3 + external CC1101 868 (soldered M115 module) | `esp32c3` |
| `lilygo-t-embed-cc1101` | LILYGO T-Embed (built-in CC1101 868, TFT screen + SD on the same SPI bus, [#112](https://github.com/Isno-Open/OpenProfalux/issues/112)) | `esp32s3` |
| `xiao-esp32s3` | Seeed XIAO ESP32S3 or ESP32-S3-WROOM-1 DevKit + external CC1101 868 ([wiring](docs/WIRING.md), [#1](https://github.com/Isno-Open/OpenProfalux/issues/1)) | `esp32s3` |

```bash
tools/build_ui.sh   # the web interface (ui/, Vue): npm if installed, otherwise Docker
cd firmware
idf.py -B build -DSDKCONFIG=build/sdkconfig -DIDF_TARGET=esp32s3 -DBOARD=isno-super build
```

`isno-super.json` is a **copy** of the source of truth `isno-launcher/boards/isno-super.json`:
an unavoidable copy is checked, it is not maintained by hand.

## Repository layout

| Folder | Role |
|--------|------|
| `firmware/` | **Product firmware**: HA cover, UI, clone/replay, enrollment, OTA, backup |
| `firmware/test/` | Host (PC) test benches: KeeLoq, RX confirmation, Somfy, persistence, OTA |
| `firmware-capture-test/` | **Bench / reverse-engineering** firmware: RF capture, KeeLoq tests, measurements |
| `boards/` | Board declarations (`<board>.json`), read by the firmware |
| `docs/` | Architecture, RF measurements, compatibility, research summaries |
| `research/` | Raw research notes and data |
| `sim/` | KeeLoq verification harness (cipher + codec) on the PC side |
| `tools/` | Scripts (pin generation, CI checks) |

## Status

- ✅ Product firmware **builds** (ESP-IDF v6.1, 1.14 MB for `isno-super`, 24% free as of 2026-10-18, OTA partitions).
- ✅ **Replay validated on the bench** (the motor follows a replayed frame, even after the real remote).
- ✅ **Enrollment confirmed by users** (NeoSol S300, MOT-PX3R10 solar motor, FranciaFlex M4G).
- ✅ **CAME gates (433 MHz)** by replay: validated on a real gate (report from Pascal/lecanard38, [#102](https://github.com/Isno-Open/OpenProfalux/issues/102)).
- ✅ **Somfy RTS (433 MHz)**: PROG pairing, control, short burst (full travel). Validated in service at a user's home, on an external venetian blind (J4 WT motor, Soliris RTS receiver); other RTS motors are still to be confirmed ([#73](https://github.com/Isno-Open/OpenProfalux/issues/73)).
- ✅ **io-homecontrol Velux**: pairing and control confirmed by two users, on solar and wired shutters ([#118](https://github.com/Isno-Open/OpenProfalux/pull/118), [#87](https://github.com/Isno-Open/OpenProfalux/issues/87)). From version 0.2.24.
- 🔬 **io-homecontrol Somfy**: a first motor controlled at one user's home, to be confirmed on others. From version 0.2.25 ([#87](https://github.com/Isno-Open/OpenProfalux/issues/87)).
- 🔬 **Bubendorff (868.95 MHz)**: pairing and control written, **never tried on a shutter**. Testers welcome: see [docs/BUBENDORFF.md](docs/BUBENDORFF.md) (in French).
- ⏳ To be validated on real installations: travel-time calibration, antenna range, multiple shutters.

## Possible extensions

The same approach (capture + replay) could apply to other 868 MHz shutters with an unchecked
rolling code (Delta Dore X2D, France Fermetures LIBRIO…), not verified.

## Thanks

Thanks to [@Akkeoss](https://github.com/Akkeoss), who built a large part of the web interface and the schedules, and to
everyone who contributes code, tests on their own shutters and shares feedback.

## Using OpenProfalux?

A link to <https://github.com/Isno-Open/OpenProfalux> in your project, article or tutorial is always appreciated, and helps
others find it. If you reuse some of the code, the [MIT license](LICENSE) asks you to keep the copyright notice.
