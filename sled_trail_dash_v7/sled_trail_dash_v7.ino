// Sled Trail Dash v7  -  ESP32-S3 + ATGM336H GPS + 4" ST7796S TFT + ESP-NOW buddy link
// Every board runs the SAME firmware. To pair two: tap Pair on the phone page of both,
// or hold View for 2 seconds on both. The pairing and your name are remembered.
// Versions 3 and up can talk to each other, but not to version 1 or 2.
//
// Power: hold BOOT 2 seconds = off, hold BOOT 1 second = on. Off is the ESP32's deep sleep.
// The board's 3.3 V pin stays live in deep sleep, so power the GPS from GPS_POWER_PIN instead.
//
// Arduino IDE: "esp32 by Espressif" boards package 3.x, libraries TinyGPSPlus and LovyanGFX.
//   Tools > Partition Scheme: one with 3 MB for the app, e.g. "Huge APP"
//   Tools > PSRAM: turn it on (the map needs it; everything else works without)
//
// Phone view: join the Wi-Fi network "TrailDash-XXXX" (XXXX = the board's ID), then open http://192.168.4.1
// Map: run make_map.py on a computer and copy its "map" folder to a FAT32 TF card.
// The buddy link is a convenience, not a rescue device: hills and trees block it.

#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <esp_mac.h>
#include <Preferences.h>
#include <esp_sleep.h>
#include <driver/rtc_io.h>
#include <driver/gpio.h>
#include <time.h>
#include <WebServer.h>
#include <SPI.h>
#include <SD.h>
#include <TinyGPSPlus.h>
#define LGFX_USE_V1
#include <LovyanGFX.hpp>
#include "page.h"

// ---------- SETTINGS ----------
const bool TFT_INVERT = false;           // set true if the colours look like a photo negative
const bool TFT_RED_BLUE_SWAP = false;    // set true if red and blue are swapped
const uint8_t RADIO_CHANNEL = 1;         // must match on both boards
const int8_t TX_POWER = 80;              // quarter-dBm steps: 80 = 20 dBm = 100 mW, the chip's maximum
const bool PHONE_VIEW = true;            // false saves some battery once you're done debugging
const char PHONE_PASSWORD[] = "sledtrail"; // at least 8 characters; change it

const int GPS_RX_PIN = 38;               // module TX goes here
const int GPS_TX_PIN = 39;               // module RX goes here
const int GPS_POWER_PIN = 21;            // GPS VCC goes here: on with the dash, off with the dash
const int RGB_LED_PIN = 48;              // the board's addressable LED, kept off (some boards use 38, the GPS pin)
const int POWER_HOLD_PIN = 17;           // drives the optional power switch: high = stay on, low = cut all power
const int TFT_SCK = 12, TFT_MOSI = 11, TFT_CS = 10, TFT_DC = 9, TFT_RST = 8, TFT_BL = 7;
const int SD_SCK_PIN = 13, SD_MOSI_PIN = 14, SD_MISO_PIN = 15, SD_CS_PIN = 16;   // TF card slot
const int BTN_VIEW = 6;                  // button to GND: tap = dash > map close > map wide, hold 2 s = pair
const int BTN_BOOT = 0;                  // the BOOT button already on the board: power on/off
const int BTN_STOP = 4;                  // button to GND: tap = "I stopped" on/off
const int BTN_HELP = 5;                  // button to GND: hold 1 s = HELP on/off

const uint32_t OFF_HOLD_MS = 2000, ON_HOLD_MS = 1000;
const time_t KEEP_RIDE_S = 6 * 3600;     // back on within 6 hours = same ride (trip, top speed, start point)
const uint32_t AUTO_OFF_MS = 30 * 60000UL;   // turns itself off after this long with no riding, buttons or phone page
const uint32_t AUTO_OFF_WARN_MS = 60000;     // warns this long before
const uint32_t PAIR_MS = 120000;         // how long pairing stays open

const float STOP_KMH = 3, MOVING_KMH = 8;
const uint32_t AUTO_STOP_MS = 60000;     // still this long = stopped
const int ZOOM_CLOSE = 15, ZOOM_WIDE = 13;   // must match the zooms made by make_map.py
const uint32_t BUDDY_LOST_MS = 10000;    // no packet this long = signal lost

// ---------- TYPES ----------
enum RideState : uint8_t { RIDING, STOPPED, HELP };

const uint32_t MAGIC = 0x33445453;       // marks our packets ("STD3")

struct __attribute__((packed)) Packet {
  uint32_t magic;
  uint8_t state, hasFix;
  char name[12];
  int32_t latE7, lonE7;
  uint16_t kmh10;
};

// Sent while pairing. "heard" says whose pairing packet the sender has picked up, so
// each side only finishes once it knows the other one heard it too.
struct __attribute__((packed)) PairPacket {
  uint32_t magic;
  uint8_t heard[6];
  char name[12];
};

enum Screen : uint8_t { DASH, MAP_CLOSE, MAP_WIDE };

struct Buddy { Packet p; uint32_t age; bool any, lost, hasPos; double lat, lon; };

struct Banner { char text[48]; uint16_t bg, fg; const char *webBg, *webFg; };

struct Tile { int z, x, y; bool found; };   // which map tile a cache slot holds

struct Button { int pin; bool down; bool fired; uint32_t since; };

struct Ride { bool valid, homeSet; double homeLat, homeLon, tripM; float topKmh; time_t offAt; };

enum Press : uint8_t { NONE, TAP, HOLD };

class LGFX : public lgfx::LGFX_Device {
  lgfx::Panel_ST7796 panel;
  lgfx::Bus_SPI bus;
  lgfx::Light_PWM light;
public:
  LGFX() {
    { auto c = bus.config();
      c.spi_host = SPI2_HOST; c.spi_mode = 0; c.freq_write = 40000000;
      c.pin_sclk = TFT_SCK; c.pin_mosi = TFT_MOSI; c.pin_miso = -1; c.pin_dc = TFT_DC;
      bus.config(c); panel.setBus(&bus); }
    { auto c = panel.config();
      c.pin_cs = TFT_CS; c.pin_rst = TFT_RST; c.pin_busy = -1;
      c.panel_width = 320; c.panel_height = 480; c.readable = false; c.bus_shared = false;
      c.invert = TFT_INVERT; c.rgb_order = TFT_RED_BLUE_SWAP;
      panel.config(c); }
    { auto c = light.config();
      c.pin_bl = TFT_BL; c.freq = 5000; c.pwm_channel = 7;
      light.config(c); panel.setLight(&light); }
    setPanel(&panel);
  }
};

// ---------- STATE ----------
LGFX tft;
LGFX_Sprite bigArrow(&tft), smallArrow(&tft), mapView(&tft);
LGFX_Sprite tileImg[9];          // 3x3 tile cache in PSRAM
Tile tileInfo[9];
WebServer server(80);
SPIClass sdSpi(HSPI);
TinyGPSPlus gps;
const uint8_t BROADCAST[6] = {255, 255, 255, 255, 255, 255};

portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
Packet rxPacket;                 // written by the radio task, guarded by mux
uint32_t rxAt = 0;
bool rxAny = false;

Button stopBtn = {BTN_STOP, false, false, 0}, helpBtn = {BTN_HELP, false, false, 0}, viewBtn = {BTN_VIEW, false, false, 0};
Screen screen = DASH;
bool sdOk = false, mapMem = false;
uint32_t rxCount = 0;
Preferences prefs;
Ride flashRide;                       // ride from before a full power cut
bool flashRidePending = false;
RTC_DATA_ATTR Ride savedRide;             // survives while "off", lost if the battery is unplugged
char myName[12] = "";
char boardId[5] = "";
uint8_t myMac[6] = {}, buddyMac[6] = {};
bool paired = false;                  // buddyMac and paired are guarded by mux
bool pairing = false, pairHeard = false;
uint8_t pairMac[6] = {};              // who we are pairing with
PairPacket rxPair; uint8_t rxPairMac[6]; bool rxPairNew = false;   // from the radio task, guarded by mux
uint32_t pairUntil = 0, pairSend = 0, pairTail = 0, pairedAt = 0;
Button bootBtn = {BTN_BOOT, false, false, 0};
bool manualStop = false, autoStop = false, helpOn = false, radioOk = false;
bool homeSet = false, tripAnchor = false, headingKnown = false;
double homeLat, homeLon, lastLat, lastLon;
float heading = 0, topKmh = 0;
double tripM = 0;
uint32_t lastUsed = 0;                // last sign that someone is using the dash
uint32_t stillSince = 0, nextSend = 0, nextDraw = 0;

// ---------- LOGIC ----------
bool haveFix() { return gps.location.isValid() && gps.location.age() < 3000; }
float speedKmh() { return haveFix() && gps.speed.isValid() && gps.speed.age() < 3000 ? gps.speed.kmph() : 0; }
RideState myState() { return helpOn ? HELP : (manualStop || autoStop) ? STOPPED : RIDING; }

// Fires once per press, after the button has been held for holdMs.
bool pressed(Button &b, uint32_t holdMs) {
  bool now = digitalRead(b.pin) == LOW;
  if (!now) { b.down = b.fired = false; return false; }
  if (!b.down) { b.down = true; b.since = millis(); }
  if (b.fired || millis() - b.since < holdMs) return false;
  return b.fired = true;
}

// Tells a quick tap from a hold. Taps count when you let go.
Press tapOrHold(Button &b, uint32_t holdMs) {
  bool now = digitalRead(b.pin) == LOW;
  if (now && !b.down) { b.down = true; b.fired = false; b.since = millis(); }
  else if (now && !b.fired && millis() - b.since >= holdMs) { b.fired = true; return HOLD; }
  else if (!now && b.down) {
    b.down = false;
    if (!b.fired && millis() - b.since >= 40) return TAP;
  }
  return NONE;
}

// Keeps names short and safe to show on the screen and the phone page.
void cleanName(char *n) {
  for (char *c = n; *c; c++)
    if (*c < 32 || *c > 126 || *c == '"' || *c == '\\') *c = '?';
}

// UTC seconds from the GPS, or 0 if it doesn't know the date yet.
int64_t gpsTime() {
  if (!gps.date.isValid() || !gps.time.isValid() || gps.date.year() < 2026) return 0;
  int y = gps.date.year(), m = gps.date.month();
  if (m <= 2) { y--; m += 12; }
  int64_t days = 365LL * y + y / 4 - y / 100 + y / 400 + (153 * (m - 3) + 2) / 5 + gps.date.day() - 719469;
  return days * 86400 + gps.time.hour() * 3600 + gps.time.minute() * 60 + gps.time.second();
}

// After a full power cut the ESP32 has no clock, so wait for GPS time to see if it's still the same ride.
void restoreFlashRide() {
  int64_t now = gpsTime();
  if (!flashRidePending || !now) return;
  flashRidePending = false;
  prefs.remove("ride");
  if (now < flashRide.offAt || now - flashRide.offAt >= KEEP_RIDE_S) return;
  if (flashRide.homeSet) { homeSet = true; homeLat = flashRide.homeLat; homeLon = flashRide.homeLon; }
  tripM += flashRide.tripM;
  if (flashRide.topKmh > topKmh) topKmh = flashRide.topKmh;
}

void onNewFix() {
  if (!haveFix() || !gps.hdop.isValid() || gps.hdop.hdop() > 5) return;
  restoreFlashRide();
  double lat = gps.location.lat(), lon = gps.location.lng();
  float v = speedKmh();
  if (!homeSet && gps.hdop.hdop() < 3) { homeLat = lat; homeLon = lon; homeSet = true; }
  if (v > topKmh) topKmh = v;
  if (v > 5 && gps.course.isValid()) { heading = gps.course.deg(); headingKnown = true; }
  if (!tripAnchor) { lastLat = lat; lastLon = lon; tripAnchor = true; }
  double step = TinyGPSPlus::distanceBetween(lastLat, lastLon, lat, lon);
  if (v > STOP_KMH && step >= 8) { tripM += step; lastLat = lat; lastLon = lon; }
}

void updateStopped() {
  float v = speedKmh();
  if (!haveFix() || v >= STOP_KMH) stillSince = millis();
  if (v > MOVING_KMH) { manualStop = false; autoStop = false; }   // HELP never clears by itself
  else if (millis() - stillSince >= AUTO_STOP_MS) autoStop = true;
}

Buddy getBuddy() {
  Buddy b;
  portENTER_CRITICAL(&mux);
  b.p = rxPacket; b.any = rxAny; b.age = millis() - rxAt;
  portEXIT_CRITICAL(&mux);
  b.lost = b.any && b.age > BUDDY_LOST_MS;
  b.hasPos = b.any && b.p.hasFix;
  b.lat = b.p.latE7 / 1e7; b.lon = b.p.lonE7 / 1e7;
  return b;
}

// Buddy's trouble wins, then your own state.
Banner getBanner(const Buddy &b) {
  Banner n = {"", TFT_RED, TFT_WHITE, "#d00", "#fff"};
  size_t z = sizeof(n.text);
  if (b.any && b.p.state == HELP) snprintf(n.text, z, "%s NEEDS HELP%s", b.p.name, b.lost ? " (signal lost)" : "");
  else if (helpOn) snprintf(n.text, z, "SENDING HELP");
  else if (!radioOk) snprintf(n.text, z, "Radio failed");
  else if (millis() - lastUsed >= AUTO_OFF_MS - AUTO_OFF_WARN_MS) {
    snprintf(n.text, z, "Turning off soon: tap a button");
    n.bg = TFT_ORANGE; n.fg = TFT_BLACK; n.webBg = "#fa0"; n.webFg = "#000";
  } else if (pairing && !pairTail) {
    snprintf(n.text, z, "Pairing: do the same on the other");
    n.bg = TFT_BLUE; n.webBg = "#06c";
  } else if (pairedAt && millis() - pairedAt < 5000) {
    snprintf(n.text, z, "Paired!");
    n.bg = TFT_DARKGREEN; n.webBg = "#060";
  } else if (!paired) {
    snprintf(n.text, z, "Not paired: use the phone page");
    n.bg = TFT_DARKGREY; n.webBg = "#555";
  }
  else if (!b.any) {
    snprintf(n.text, z, "Waiting for buddy");
    n.bg = TFT_DARKGREY; n.webBg = "#555";
  } else if (b.lost) {
    if (b.age < 60000) snprintf(n.text, z, "%s: signal lost", b.p.name);
    else snprintf(n.text, z, "%s: lost %lu min ago", b.p.name, (unsigned long)(b.age / 60000));
    n.bg = TFT_ORANGE; n.fg = TFT_BLACK; n.webBg = "#fa0"; n.webFg = "#000";
  } else if (b.p.state == STOPPED) {
    snprintf(n.text, z, "%s stopped", b.p.name);
    n.bg = TFT_YELLOW; n.fg = TFT_BLACK; n.webBg = "#ff0"; n.webFg = "#000";
  } else {
    snprintf(n.text, z, "%s riding, %d km/h", b.p.name, b.p.kmh10 / 10);
    n.bg = TFT_DARKGREEN; n.webBg = "#060";
  }
  return n;
}

// ---------- RADIO ----------
void onReceive(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
  if (len == (int)sizeof(PairPacket)) {
    PairPacket q;
    memcpy(&q, data, sizeof(q));
    if (q.magic != MAGIC) return;
    portENTER_CRITICAL(&mux);
    if (!rxPairNew) { rxPair = q; memcpy(rxPairMac, info->src_addr, 6); rxPairNew = true; }
    portEXIT_CRITICAL(&mux);
    return;
  }
  Packet p;
  if (len != (int)sizeof(p)) return;
  memcpy(&p, data, sizeof(p));
  if (p.magic != MAGIC || p.state > HELP) return;
  p.name[sizeof(p.name) - 1] = 0;
  cleanName(p.name);
  portENTER_CRITICAL(&mux);
  if (paired && !memcmp(info->src_addr, buddyMac, 6)) {   // only our own buddy
    rxPacket = p; rxAt = millis(); rxAny = true; rxCount++;
  }
  portEXIT_CRITICAL(&mux);
}

void sendPacket() {
  if (!radioOk) return;
  Packet p = {};
  p.magic = MAGIC; p.state = myState(); p.hasFix = haveFix();
  strncpy(p.name, myName, sizeof(p.name) - 1);
  if (p.hasFix) {
    p.latE7 = (int32_t)lround(gps.location.lat() * 1e7);
    p.lonE7 = (int32_t)lround(gps.location.lng() * 1e7);
  }
  p.kmh10 = (uint16_t)(speedKmh() * 10);
  esp_now_send(BROADCAST, (const uint8_t *)&p, sizeof(p));
}

// ---------- PAIRING ----------
void startPairing() {
  portENTER_CRITICAL(&mux);
  rxPairNew = false;
  portEXIT_CRITICAL(&mux);
  pairing = true; pairHeard = false; pairTail = 0;
  pairUntil = millis() + PAIR_MS; pairSend = millis();
}

void sendPair() {
  PairPacket q = {};
  q.magic = MAGIC;
  if (pairHeard) memcpy(q.heard, pairMac, 6);
  strncpy(q.name, myName, sizeof(q.name) - 1);
  esp_now_send(BROADCAST, (const uint8_t *)&q, sizeof(q));
}

void finishPairing() {
  portENTER_CRITICAL(&mux);
  memcpy(buddyMac, pairMac, 6);
  paired = true; rxAny = false; rxCount = 0;
  portEXIT_CRITICAL(&mux);
  prefs.putBytes("buddy", pairMac, 6);
  pairedAt = millis();
  pairTail = millis() + 5000;             // keep answering a little so the other side finishes too
}

void updatePairing() {
  if (!pairing) return;
  uint32_t now = millis();
  PairPacket q; uint8_t from[6]; bool got;
  portENTER_CRITICAL(&mux);
  got = rxPairNew; rxPairNew = false;
  q = rxPair; memcpy(from, rxPairMac, 6);
  portEXIT_CRITICAL(&mux);
  static const uint8_t nobody[6] = {};
  if (got) {
    bool aimedAtMe = !memcmp(q.heard, myMac, 6), aimedAtNobody = !memcmp(q.heard, nobody, 6);
    if (!pairHeard && (aimedAtMe || aimedAtNobody)) { pairHeard = true; memcpy(pairMac, from, 6); }
    if (pairHeard && !pairTail && !memcmp(from, pairMac, 6)) {
      if (aimedAtMe) finishPairing();
      else if (!aimedAtNobody) pairHeard = false;       // they picked someone else, keep looking
    }
  }
  if ((int32_t)(now - pairSend) >= 0) { sendPair(); pairSend = now + 200 + random(150); }
  if ((int32_t)(now - (pairTail ? pairTail : pairUntil)) >= 0) pairing = false;
}

bool startRadio() {
  if (PHONE_VIEW) {
    char ssid[32];
    snprintf(ssid, sizeof(ssid), "TrailDash-%s", boardId);
    WiFi.mode(WIFI_AP_STA);
    if (!WiFi.softAP(ssid, PHONE_PASSWORD, RADIO_CHANNEL)) Serial.println("Phone Wi-Fi failed to start");
  } else WiFi.mode(WIFI_STA);
  esp_wifi_set_ps(WIFI_PS_NONE);
  esp_wifi_set_protocol(WIFI_IF_STA, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N | WIFI_PROTOCOL_LR);
  esp_wifi_set_channel(RADIO_CHANNEL, WIFI_SECOND_CHAN_NONE);
  if (esp_wifi_set_max_tx_power(TX_POWER) != ESP_OK) Serial.println("Could not set radio power");
  if (esp_now_init() != ESP_OK) return false;
  esp_now_register_recv_cb(onReceive);
  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, BROADCAST, 6);
  peer.channel = RADIO_CHANNEL;
  peer.ifidx = WIFI_IF_STA;
  if (esp_now_add_peer(&peer) != ESP_OK) return false;
  esp_now_rate_config_t rate = {};
  rate.phymode = WIFI_PHY_MODE_LR;                 // long range mode
  rate.rate = WIFI_PHY_RATE_LORA_250K;
  if (esp_now_set_peer_rate_config(BROADCAST, &rate) != ESP_OK)
    Serial.println("Long range mode refused, using normal range");
  return true;
}

// ---------- SCREEN ----------
void formatDistance(char *out, size_t n, double m) {
  if (m < 1000) snprintf(out, n, "%d m", (int)m);
  else snprintf(out, n, "%.1f km", m / 1000);
}

// Arrow pointing "deg" clockwise from straight ahead.
void drawArrow(LGFX_Sprite &s, int x, int y, float deg, uint16_t color, bool known) {
  float c = s.width() / 2.0f, r = c - 4, a = deg * DEG_TO_RAD;
  s.fillScreen(TFT_BLACK);
  s.drawCircle(c, c, r, TFT_DARKGREY);
  if (known) {
    float dx = sinf(a), dy = -cosf(a), px = -dy, py = dx, w = r * 0.5f;
    float tx = c + dx * r * 0.85f, ty = c + dy * r * 0.85f;
    float bx = c - dx * r * 0.6f, by = c - dy * r * 0.6f;
    float nx = c - dx * r * 0.25f, ny = c - dy * r * 0.25f;
    s.fillTriangle(tx, ty, bx + px * w, by + py * w, nx, ny, color);
    s.fillTriangle(tx, ty, bx - px * w, by - py * w, nx, ny, color);
  }
  s.pushSprite(x, y);
}

void drawBanner(const Banner &n) {
  static Banner old = {"", 1, 1, "", ""};
  if (!strcmp(old.text, n.text) && old.bg == n.bg) return;
  old = n;
  tft.fillRect(0, 0, 480, 40, n.bg);
  tft.setTextColor(n.fg, n.bg);
  tft.setTextDatum(textdatum_t::middle_center);
  tft.setTextPadding(0);
  tft.drawString(n.text, 240, 20, &fonts::Font4);
}

void drawDash(const Buddy &b) {
  bool fix = haveFix();
  double lat = gps.location.lat(), lon = gps.location.lng();
  char t[48];

  // Left side: speed and trip
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.setTextDatum(textdatum_t::middle_center);
  tft.setTextPadding(230);
  tft.setTextSize(2);
  if (fix) snprintf(t, sizeof(t), "%d", (int)lroundf(speedKmh())); else strcpy(t, "--");
  tft.drawString(t, 120, 105, &fonts::Font7);
  tft.setTextSize(1);
  tft.drawString("km/h", 120, 172, &fonts::Font4);
  tft.setTextDatum(textdatum_t::middle_left);
  tft.setTextPadding(215);
  snprintf(t, sizeof(t), "Top %d km/h", (int)lroundf(topKmh));
  tft.drawString(t, 12, 205, &fonts::Font4);
  snprintf(t, sizeof(t), "Trip %.1f km", tripM / 1000);
  tft.drawString(t, 12, 235, &fonts::Font4);
  if (fix && gps.altitude.isValid()) snprintf(t, sizeof(t), "Alt %d m", (int)gps.altitude.meters());
  else strcpy(t, "Alt --");
  tft.drawString(t, 12, 265, &fonts::Font4);

  // Right side: arrow and distance to buddy (last known spot if signal is lost)
  bool buddyPos = b.hasPos && fix;
  uint16_t col = b.p.state == HELP ? TFT_RED : b.lost ? TFT_ORANGE : TFT_GREEN;
  float brg = buddyPos ? TinyGPSPlus::courseTo(lat, lon, b.lat, b.lon) - heading : 0;
  drawArrow(bigArrow, 285, 46, brg, col, buddyPos && headingKnown);
  if (buddyPos) formatDistance(t, sizeof(t), TinyGPSPlus::distanceBetween(lat, lon, b.lat, b.lon));
  else strcpy(t, b.any && !b.p.hasFix ? "Buddy: no GPS" : "--");
  tft.setTextDatum(textdatum_t::middle_center);
  tft.setTextPadding(220);
  tft.drawString(t, 360, 212, &fonts::Font4);

  // Way back to where you started
  bool homePos = homeSet && fix;
  brg = homePos ? TinyGPSPlus::courseTo(lat, lon, homeLat, homeLon) - heading : 0;
  drawArrow(smallArrow, 255, 230, brg, TFT_CYAN, homePos && headingKnown);
  if (homePos) formatDistance(t, sizeof(t), TinyGPSPlus::distanceBetween(lat, lon, homeLat, homeLon));
  else strcpy(t, "--");
  tft.setTextDatum(textdatum_t::middle_left);
  tft.setTextPadding(150);
  tft.drawString("Start", 322, 242, &fonts::Font2);
  tft.drawString(t, 322, 265, &fonts::Font4);

  // Bottom line. Heading comes from movement, so arrows are only live while moving.
  if (gps.charsProcessed() < 10 && millis() > 5000) strcpy(t, "No GPS data: check wiring");
  else snprintf(t, sizeof(t), "%s  Sats %d  %s", fix ? "GPS OK" : "Searching", (int)gps.satellites.value(),
                speedKmh() > 5 ? "" : "Arrows live when moving");
  tft.setTextPadding(460);
  tft.drawString(t, 12, 306, &fonts::Font2);
}

// ---------- MAP ----------
// Standard web map maths: position to pixels in a world 256 * 2^zoom pixels wide.
double mapX(double lon, int z) { return (lon + 180) / 360 * 256.0 * (1 << z); }
double mapY(double lat, int z) {
  double r = lat * DEG_TO_RAD;
  return (1 - log(tan(r) + 1 / cos(r)) / M_PI) / 2 * 256.0 * (1 << z);
}
int slotFor(int x, int y) { return (y % 3) * 3 + x % 3; }

void startMap() {
  sdSpi.begin(SD_SCK_PIN, SD_MISO_PIN, SD_MOSI_PIN, SD_CS_PIN);
  sdOk = SD.begin(SD_CS_PIN, sdSpi, 20000000);
  mapMem = psramFound();
  if (!mapMem) return;
  mapView.setColorDepth(16); mapView.setPsram(true);
  mapMem = mapView.createSprite(480, 280) != nullptr;
  for (int i = 0; i < 9; i++) {
    tileInfo[i] = {-1, 0, 0, false};
    tileImg[i].setColorDepth(16); tileImg[i].setPsram(true);
    mapMem = mapMem && tileImg[i].createSprite(256, 256) != nullptr;
  }
}

bool loadTile(int slot, int z, int x, int y) {
  char path[48];
  snprintf(path, sizeof(path), "/map/%d/%d/%d.jpg", z, x, y);
  tileInfo[slot] = {z, x, y, false};
  File f = SD.open(path);
  if (!f) return false;
  size_t n = f.size();
  uint8_t *buf = n > 0 && n < 300000 ? (uint8_t *)ps_malloc(n) : nullptr;
  if (buf) {
    if (f.read(buf, n) == n) tileInfo[slot].found = tileImg[slot].drawJpg(buf, n, 0, 0);
    free(buf);
  }
  f.close();
  return tileInfo[slot].found;
}

// Loads at most one tile per call, so buttons, GPS and radio never wait long.
void loadNextTile() {
  if (screen == DASH || !sdOk || !mapMem || !haveFix()) return;
  int z = screen == MAP_CLOSE ? ZOOM_CLOSE : ZOOM_WIDE;
  int cx = (int)(mapX(gps.location.lng(), z) / 256), cy = (int)(mapY(gps.location.lat(), z) / 256);
  const int order[9] = {4, 3, 5, 1, 7, 0, 2, 6, 8};       // middle first
  for (int o : order) {
    int x = cx + o % 3 - 1, y = cy + o / 3 - 1, s = slotFor(x, y);
    if (tileInfo[s].z == z && tileInfo[s].x == x && tileInfo[s].y == y) continue;
    loadTile(s, z, x, y);
    return;
  }
}

// A dot at a position, held at the edge of the map if it is off screen.
void mapDot(double dx, double dy, uint16_t color, const char *label) {
  double k = 1;
  if (fabs(dx) > 228) k = 228 / fabs(dx);
  if (fabs(dy) * k > 128) k = 128 / fabs(dy);
  int x = 240 + (int)lround(dx * k), y = 140 + (int)lround(dy * k);
  mapView.fillCircle(x, y, 9, TFT_BLACK);
  mapView.fillCircle(x, y, 7, color);
  mapView.setTextColor(TFT_BLACK, TFT_WHITE);
  mapView.setTextDatum(x < 240 ? textdatum_t::middle_left : textdatum_t::middle_right);
  mapView.drawString(label, x < 240 ? x + 13 : x - 13, y, &fonts::Font2);
}

void drawMapMessage(const char *text) {
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.setTextDatum(textdatum_t::middle_center);
  tft.setTextPadding(480);
  tft.drawString(text, 240, 180, &fonts::Font4);
}

void drawMap(const Buddy &b) {
  if (!mapMem) return drawMapMessage("Map needs PSRAM turned on");
  if (!sdOk) return drawMapMessage("No TF card found");
  if (!gps.location.isValid()) return drawMapMessage("Map: waiting for GPS");
  int z = screen == MAP_CLOSE ? ZOOM_CLOSE : ZOOM_WIDE;
  double lat = gps.location.lat(), lon = gps.location.lng();
  double px = mapX(lon, z), py = mapY(lat, z);
  int left = (int)px - 240, top = (int)py - 140;
  bool here = false;
  mapView.fillScreen(TFT_DARKGREY);
  for (int y = top / 256; y <= (top + 279) / 256; y++)
    for (int x = left / 256; x <= (left + 479) / 256; x++) {
      int s = slotFor(x, y);
      Tile &t = tileInfo[s];
      if (t.z != z || t.x != x || t.y != y || !t.found) continue;
      tileImg[s].pushSprite(&mapView, x * 256 - left, y * 256 - top);
      if (x == (int)px / 256 && y == (int)py / 256) here = true;
    }
  char t[48], d[16];
  if (homeSet) mapDot(mapX(homeLon, z) - px, mapY(homeLat, z) - py, TFT_CYAN, "Start");
  if (b.hasPos) {
    formatDistance(d, sizeof(d), TinyGPSPlus::distanceBetween(lat, lon, b.lat, b.lon));
    snprintf(t, sizeof(t), "%s %s", b.p.name, d);
    mapDot(mapX(b.lon, z) - px, mapY(b.lat, z) - py,
           b.p.state == HELP ? TFT_RED : b.lost ? TFT_ORANGE : TFT_GREEN, t);
  }
  // You: a blue arrow in the middle. North is up.
  if (headingKnown) {
    float a = heading * DEG_TO_RAD, s = sinf(a), c = cosf(a);
    mapView.fillTriangle(240 + 16 * s, 140 - 16 * c, 240 - 10 * s - 10 * c, 140 + 10 * c - 10 * s,
                         240 - 10 * s + 10 * c, 140 + 10 * c + 10 * s, TFT_BLUE);
  } else mapView.fillCircle(240, 140, 8, TFT_BLUE);
  mapView.setTextColor(TFT_BLACK, TFT_WHITE);
  mapView.setTextDatum(textdatum_t::middle_left);
  if (haveFix()) snprintf(t, sizeof(t), " %d km/h ", (int)lroundf(speedKmh()));
  else strcpy(t, " GPS lost ");
  mapView.drawString(t, 4, 18, &fonts::Font4);
  mapView.drawString(here ? " (c) OpenStreetMap " : " No map tile here ", 4, 270, &fonts::Font2);
  mapView.pushSprite(0, 40);
}

void drawScreen() {
  static Screen shown = DASH;
  Buddy b = getBuddy();
  if (shown != screen) { tft.fillRect(0, 40, 480, 280, TFT_BLACK); shown = screen; }
  drawBanner(getBanner(b));
  if (screen == DASH) drawDash(b); else drawMap(b);
}

// ---------- PHONE VIEW ----------
void sendData() {
  lastUsed = millis();                    // an open phone page keeps the dash on
  Buddy b = getBuddy();
  Banner n = getBanner(b);
  bool fix = haveFix();
  double lat = gps.location.lat(), lon = gps.location.lng();
  long bm = -1, sm = -1; int bd = 0, sd = 0;
  if (fix && b.hasPos) {
    bm = (long)TinyGPSPlus::distanceBetween(lat, lon, b.lat, b.lon);
    bd = (int)(TinyGPSPlus::courseTo(lat, lon, b.lat, b.lon) - heading);
  }
  if (fix && homeSet) {
    sm = (long)TinyGPSPlus::distanceBetween(lat, lon, homeLat, homeLon);
    sd = (int)(TinyGPSPlus::courseTo(lat, lon, homeLat, homeLon) - heading);
  }
  int8_t power = 0;
  esp_wifi_get_max_tx_power(&power);
  static char j[1100];
  snprintf(j, sizeof(j),
    "{\"name\":\"%s\",\"id\":\"%s\",\"banner\":\"%s\",\"bg\":\"%s\",\"fg\":\"%s\",\"fix\":%d,\"kmh\":%d,\"top\":%d,\"trip\":%.1f,\"alt\":%d,"
    "\"hdgOk\":%d,\"buddyM\":%ld,\"buddyDeg\":%d,\"startM\":%ld,\"startDeg\":%d,\"debug\":{"
    "\"Satellites\":%d,\"HDOP\":%.1f,\"GPS characters\":%lu,\"My position\":\"%.6f, %.6f\",\"Heading\":%d,"
    "\"Buddy position\":\"%.6f, %.6f\",\"Buddy packets\":%lu,\"Last packet (ms ago)\":%ld,"
    "\"Radio limit (dBm)\":%.1f,\"TF card\":\"%s\",\"Map memory\":\"%s\",\"Free memory\":%lu,\"Uptime (s)\":%lu}}",
    myName, boardId, n.text, n.webBg, n.webFg, fix, (int)lroundf(speedKmh()), (int)lroundf(topKmh), tripM / 1000, (int)gps.altitude.meters(),
    headingKnown, bm, bd, sm, sd,
    (int)gps.satellites.value(), (double)gps.hdop.hdop(), (unsigned long)gps.charsProcessed(), lat, lon, (int)heading,
    b.any ? b.lat : 0.0, b.any ? b.lon : 0.0, (unsigned long)rxCount, b.any ? (long)b.age : -1L,
    power / 4.0, sdOk ? "OK" : "not found", mapMem ? "OK" : "PSRAM off", (unsigned long)ESP.getFreeHeap(), (unsigned long)(millis() / 1000));
  server.send(200, "application/json", j);
}

void saveName() {
  String s = server.arg("plain");
  s.trim();
  if (s.length() == 0) { server.send(400, "text/plain", "Type a name first"); return; }
  snprintf(myName, sizeof(myName), "%s", s.c_str());
  cleanName(myName);
  prefs.putString("name", myName);
  server.send(200, "text/plain", "Saved");
}

// ---------- POWER ----------
void rgbOff() { rgbLedWrite(RGB_LED_PIN, 0, 0, 0); }

// Nothing below runs again until BOOT is pressed, which restarts the sketch from setup().
void sleepNow() {
  while (digitalRead(BTN_BOOT) == LOW) delay(10);   // or the same press would wake it again
  delay(50);
  for (int pin : {GPS_POWER_PIN, TFT_BL, POWER_HOLD_PIN}) {   // with the power switch fitted, everything dies at the last one
    pinMode(pin, OUTPUT);
    digitalWrite(pin, LOW);
    gpio_hold_en((gpio_num_t)pin);                  // stay off during sleep
  }
  rtc_gpio_pullup_en((gpio_num_t)BTN_BOOT);
  rtc_gpio_pulldown_dis((gpio_num_t)BTN_BOOT);
  esp_sleep_enable_ext0_wakeup((gpio_num_t)BTN_BOOT, 0);
  esp_deep_sleep_start();
}

void turnOff(const char *message) {
  savedRide = {true, homeSet, homeLat, homeLon, tripM, topKmh, time(nullptr)};
  int64_t utc = gpsTime();
  if (utc) {                                        // a copy in flash, in case the power is really cut
    Ride copy = savedRide;
    copy.offAt = utc;
    prefs.putBytes("ride", &copy, sizeof(copy));
  }
  tft.fillScreen(TFT_BLACK);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.setTextDatum(textdatum_t::middle_center);
  tft.setTextPadding(0);
  tft.drawString(message, 240, 160, &fonts::Font4);
  while (digitalRead(BTN_BOOT) == LOW) delay(10);
  tft.setBrightness(0);
  tft.sleep();
  rgbOff();
  Serial1.end();
  pinMode(GPS_RX_PIN, INPUT);                       // don't feed the GPS through its data pins
  pinMode(GPS_TX_PIN, INPUT);
  if (sdOk) SD.end();
  esp_now_deinit();
  WiFi.mode(WIFI_OFF);
  sleepNow();
}

void startPower() {
  bool wake = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT0;
  if (!wake) {                                      // power was just applied: hold the switch on right away
    pinMode(POWER_HOLD_PIN, OUTPUT);
    digitalWrite(POWER_HOLD_PIN, HIGH);
  }
  pinMode(BTN_BOOT, INPUT_PULLUP);
  if (wake) {
    rtc_gpio_deinit((gpio_num_t)BTN_BOOT);
    pinMode(BTN_BOOT, INPUT_PULLUP);
    while (millis() < ON_HOLD_MS) {                 // a quick bump of the button doesn't turn it on
      if (digitalRead(BTN_BOOT) != LOW) { sleepNow(); return; }
      delay(10);
    }
    bootBtn.down = bootBtn.fired = true;            // this press is used up, it must not turn it off again
    time_t off = time(nullptr) - savedRide.offAt;
    if (savedRide.valid && off >= 0 && off < KEEP_RIDE_S) {
      homeSet = savedRide.homeSet; homeLat = savedRide.homeLat; homeLon = savedRide.homeLon;
      tripM = savedRide.tripM; topKmh = savedRide.topKmh;
    }
  }
  savedRide.valid = false;
  gpio_hold_dis((gpio_num_t)POWER_HOLD_PIN);
  pinMode(POWER_HOLD_PIN, OUTPUT);
  digitalWrite(POWER_HOLD_PIN, HIGH);
  gpio_hold_dis((gpio_num_t)GPS_POWER_PIN);
  gpio_hold_dis((gpio_num_t)TFT_BL);
  pinMode(GPS_POWER_PIN, OUTPUT);
  gpio_set_drive_capability((gpio_num_t)GPS_POWER_PIN, GPIO_DRIVE_CAP_3);   // strongest setting
  digitalWrite(GPS_POWER_PIN, HIGH);
  rgbOff();
}

// ---------- MAIN ----------
void setup() {
  Serial.begin(115200);
  startPower();
  esp_read_mac(myMac, ESP_MAC_WIFI_STA);
  snprintf(boardId, sizeof(boardId), "%02X%02X", myMac[4], myMac[5]);
  prefs.begin("traildash", false);
  snprintf(myName, sizeof(myName), "%s", prefs.getString("name", String("Rider ") + boardId).c_str());
  cleanName(myName);
  if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT0) prefs.remove("ride");   // sleep kept its own copy
  else flashRidePending = prefs.getBytes("ride", &flashRide, sizeof(flashRide)) == sizeof(flashRide);
  paired = prefs.getBytes("buddy", buddyMac, 6) == 6;
  pinMode(BTN_STOP, INPUT_PULLUP);
  pinMode(BTN_HELP, INPUT_PULLUP);
  pinMode(BTN_VIEW, INPUT_PULLUP);
  Serial1.setRxBufferSize(2048);           // GPS data waits here while the screen draws
  Serial1.begin(9600, SERIAL_8N1, GPS_RX_PIN, GPS_TX_PIN);
  tft.init();
  tft.setRotation(1);
  tft.setBrightness(255);
  tft.fillScreen(TFT_BLACK);
  bigArrow.setColorDepth(16);  bigArrow.createSprite(150, 150);
  smallArrow.setColorDepth(16); smallArrow.createSprite(56, 56);
  startMap();
  radioOk = startRadio();
  if (PHONE_VIEW) {
    server.on("/", []() { server.send(200, "text/html", PAGE); });
    server.on("/data", sendData);
    server.on("/name", HTTP_POST, saveName);
    server.on("/pair", HTTP_POST, []() { startPairing(); server.send(200, "text/plain", "Pairing"); });
    server.begin();
  }
}

void loop() {
  while (Serial1.available())
    if (gps.encode(Serial1.read()) && gps.location.isUpdated()) onNewFix();

  RideState before = myState();
  updateStopped();
  if (pressed(stopBtn, 40)) {
    if (manualStop || autoStop) { manualStop = autoStop = false; stillSince = millis(); }
    else manualStop = true;
  }
  if (pressed(helpBtn, 1000)) helpOn = !helpOn;
  Press view = tapOrHold(viewBtn, 2000);
  if (view == TAP) { screen = (Screen)((screen + 1) % 3); nextDraw = millis(); }
  if (view == HOLD) startPairing();
  if (tapOrHold(bootBtn, OFF_HOLD_MS) == HOLD) { turnOff("Off. Let go of the button."); return; }

  bool button = false;
  for (int pin : {BTN_BOOT, BTN_VIEW, BTN_STOP, BTN_HELP}) button = button || digitalRead(pin) == LOW;
  if (button || helpOn || pairing || speedKmh() >= 5) lastUsed = millis();   // never turns off during a HELP call
  if (millis() - lastUsed >= AUTO_OFF_MS) { turnOff("Off. Hold BOOT to turn on."); return; }
  updatePairing();
  if (PHONE_VIEW) server.handleClient();
  loadNextTile();

  uint32_t now = millis();
  if (myState() != before || (int32_t)(now - nextSend) >= 0) {
    sendPacket();
    nextSend = now + 900 + random(200);   // jitter so the two boards don't collide
  }
  if ((int32_t)(now - nextDraw) >= 0) { drawScreen(); nextDraw = now + 250; }
}
