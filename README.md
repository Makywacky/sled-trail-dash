# Sled Trail Dash
ESP32-S3 snowmobile dash: GPS speed, buddy link over ESP-NOW, offline map, phone view.

Every push builds the firmware into the `firmware` branch. Flash a `.bin` at address `0x0`.

Every board gets the same firmware. Pair two from the phone page, or by holding View for 2 seconds on both.
Hold BOOT 2 seconds to turn off, 1 second to turn on. It turns itself off after 30 idle minutes.
Flashing the full file clears the saved name and pairing.

- `octal`: modules marked R8 (8 MB octal PSRAM), map works
- `quad`: modules marked R2 (2 MB PSRAM), or with no PSRAM

- `_cable.bin`: the first flash, over USB at `0x0`
- `_update.bin`: every update after that, from the phone page over Wi-Fi. Keeps the name and pairing.
