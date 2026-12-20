# Govee Floor Lamp Pro H6079 — ESPHome component

Fully **local** control of the Govee Floor Lamp Pro (**H6079**) from Home Assistant
over Bluetooth LE — **no cloud, no account, no root**. An ESP32 within BLE range of
the lamp does the encrypted handshake and exposes the lamp's full control surface as
native Home Assistant entities.

This repo is both an ESPHome **external component** and a drop-in **package**: point
any ESP32 device config at it, set your lamp's MAC, and you get the whole lamp as a
Home Assistant sub-device.

## Features

- **Light** — on/off, brightness, RGB colour, colour temperature, smooth transitions
- **Light effects** — `Realtime` (mic/DreamView colour stream), `Flow` (scrolling
  gradient), `Rainbow` (whole-bar hue cycle)
- **Scenes** — 110+ scenes baked from the lamp's effect library, selectable from HA
- **Music / mic modes** — Spring, Splash, Stippling, Fantasy, Luminous, Fusion,
  Hopping, Rhythm, Touching, Custom DIY, with sensitivity, soft/dynamic and dazzling
- **Per-segment & per-pixel colour** — 14 segments or 54 "sketch" pixels, via HA actions
- **White noise** — track selector, volume, sleep timer
- **Bluetooth speaker** — enable, pair, disconnect, connection status
- **Extras** — base light, do-not-disturb, diagnostic sensors (lamp mode, BT device, …)

Everything is grouped under a single Home Assistant **sub-device**, so one ESP32 can
run this alongside its other jobs and the lamp still appears as its own device.

## Requirements

- An **ESP32** (plain / S3 / C3) powered within Bluetooth LE range of the lamp
- ESPHome **2025.5+** (for the sub-device `device_id` feature)
- The **esp-idf** framework (it provides the mbedtls AES used by the handshake)
- Home Assistant with the ESPHome integration

## Quick start

1. **Find your lamp's BLE MAC.** Use a phone BLE scanner (nRF Connect, etc.) or an
   ESP32 running `esp32_ble_tracker` with the logger — the H6079 advertises as
   `ihoment_H6079_xxxx` / `GBK_H6079_xxxx`. The MAC looks like `AA:BB:CC:DD:EE:FF`.

2. **Create your device config.** Copy [`example.yaml`](example.yaml), set `govee_mac`,
   and create `secrets.yaml` from [`secrets.yaml.example`](secrets.yaml.example):

   ```yaml
   substitutions:
     govee_mac: "AA:BB:CC:DD:EE:FF"      # your lamp's MAC

   esphome:
     name: govee-h6079
   esp32:
     board: esp32-c3-devkitm-1
     framework:
       type: esp-idf                     # required

   logger:
   wifi:
     ssid: !secret wifi_ssid
     password: !secret wifi_password
   api:
     encryption:
       key: !secret api_key
   ota:
     - platform: esphome
       password: !secret ota_password

   packages:
     govee: github://aalaei/govee-h6079-esphome/packages/govee_h6079.yaml@main
   ```

3. **Flash it:** `esphome run example.yaml` (USB the first time, OTA after), then add
   the device in Home Assistant.

## Add it to an ESP32 that already does other things

The package adds only the lamp's BLE link, hub and entities, so you can include it in
an existing device. Keep your device's own `wifi` / `api` / `ota` / board config and
add just the substitutions and the `packages:` entry above. If your device already
uses `esp32_ble_tracker` or has its own `api:` block, they merge — the package only
adds `api.actions`, not an encryption key.

## Configuration substitutions

| Substitution        | Default                  | Meaning                                              |
|---------------------|--------------------------|------------------------------------------------------|
| `govee_mac`         | `AA:BB:CC:DD:EE:FF`      | **Required.** Your lamp's BLE MAC.                   |
| `govee_device_name` | `Govee Floor Lamp Pro`   | HA sub-device name all entities group under.         |
| `govee_hub_id`      | `govee_lamp`             | Id prefix; change only if you include two lamps.     |

## Home Assistant actions

Beyond the entities, these `esphome.*` actions expose the finer controls (names are
prefixed with your node name, e.g. `esphome.govee_h6079_set_segment`):

| Action                     | Parameters                | What it does                                   |
|----------------------------|---------------------------|------------------------------------------------|
| `set_segment`              | `segment`, `color`        | Set one of 14 segments to a `0xRRGGBB` colour. |
| `set_gradient`             | `colors[]`                | Spread a colour list across the 14 segments.   |
| `set_segment_brightness`   | `segment`, `brightness`   | Dim/brighten one segment (0–100 %).            |
| `set_pixels`               | `colors[]`                | 54-pixel "sketch" mode, one colour per pixel.  |
| `set_realtime_color`       | `r`, `g`, `b`             | Stream a live colour via the mic/DreamView engine (call rapidly for music/screen sync). |
| `stop_realtime`            | `r`, `g`, `b`             | Leave realtime streaming, return to solid colour. |
| `set_music_color`          | `color`                   | Colour for the active colour-capable music effect. |
| `set_music_rhythm_soft`    | `soft`                    | Rhythm effect Dynamic vs Soft.                 |
| `set_music_rhythm_colors`  | `colors[]`                | Rhythm palette to cycle through.               |
| `set_music_dazzling`       | `enabled`                 | Rhythm/Touching sparkle overlay.               |
| `realtime_demo`            | `fps`, `seconds`          | Rainbow streaming demo.                        |
| `dreamview_demo`           | `seconds`, `fps`, `bands` | Flowing gradient demo across the segments.     |

`color` values are `0xRRGGBB` integers (e.g. red = `0xFF0000` = `16711680`).

## Pinning a version

`@main` tracks the latest. To pin, replace it with a tag or commit, e.g.
`…/packages/govee_h6079.yaml@v1.0.0`. The `external_components` source inside the
package is pinned the same way (edit `ref:` if you fork).

## How it works (short version)

The lamp speaks 20-byte BLE frames encrypted with AES-128-ECB (whole blocks) + RC4
(remainder) under a session key negotiated at connect time. The component performs
that handshake, then encodes/decodes the frames for colour, segments, scenes, music,
white noise and the BT speaker. It keeps the BLE link alive (the lamp drops idle
links) and reflects the lamp's pushed state back into Home Assistant.

## Legal

This is an independent, non-commercial **interoperability** project for controlling a
lamp you own, entirely on your own network. It is **not affiliated with, authorized,
or endorsed by** the maker of the Govee / H6079 products, and "Govee" and "H6079" are
trademarks of their respective owner, used here only to describe compatibility.

- The code is the author's own clean implementation of the BLE protocol. No vendor
  application code, firmware, or SDK is included or redistributed.
- Scene definitions were derived from the lamp's publicly served effect library and
  are included so the feature works out of the box.
- Provided **as is**, with no warranty. Reverse engineering for interoperability is
  permitted in many jurisdictions, but laws differ — you are responsible for your own
  use. Use it only with hardware you own.

If you are the rights holder and have a concern about anything here, please open an
issue.

## Credits

Built by reverse-engineering the lamp's BLE protocol. Thanks to the wider Govee
local-control community whose prior work mapped out the AES/RC4 handshake.

## License

[MIT](LICENSE) for the original code in this repository. See the Legal section above
for third-party trademarks and content.
