# Sled Trail Dash
ESP32-S3 snowmobile dash: GPS speed, buddy link over ESP-NOW, offline map, phone view.

Every push builds the firmware into the `firmware` branch. Flash a `.bin` at address `0x0`.

Every board gets the same firmware. Pair two by holding BOOT for 2 seconds on both.
Flashing the full file clears the saved name and pairing.

- `octal`: modules marked R8 (8 MB octal PSRAM), map works
- `quad`: modules marked R2 (2 MB PSRAM), or with no PSRAM
