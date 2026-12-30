# Sled Trail Dash
ESP32-S3 snowmobile dash: GPS speed, buddy link over ESP-NOW, offline map, phone view.

Every push builds the firmware (Actions tab > latest run > Artifacts). Flash a `.bin` at address `0x0`.

- `max` / `buddy`: one for each rider's board
- `octal`: modules marked R8 (8 MB octal PSRAM), map works
- `quad`: modules marked R2 (2 MB PSRAM), or with no PSRAM
