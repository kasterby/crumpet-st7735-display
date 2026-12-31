/*
 * UART-to-SPI display bridge for Echo Dot 3 (C78MP8 / crumpet) + 1.8" 128x160 ST7735.
 *
 * Frame formats (115200 8N1, CRC-16/CCITT-FALSE over payload):
 *   @T5D|<time>|<date>|<state>|<muted>|<vol>|<ip>|<rssi>|<ram>|<cpu>|<slot>|<wake>|<CRC16>\n
 *   @T5C|<tab:0..2>|<rot:0..3>|<invert:0|1>|<on:0|1>|<CRC16>\n
 *   @T5M|<ttl_sec>|<bg_hex>|<fg_hex>|<line1>|<line2>|<line3>|<CRC16>\n
 *
 * Pins: SCK=GPIO14, SDA=GPIO13, CS=GPIO15, DC=GPIO5, RST=GPIO4, RX=GPIO3.
 */

#include <Arduino.h>
#include <EEPROM.h>
#include <ESP8266WiFi.h>
#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7735.h>

#define TFT_CS           15
#define TFT_DC           5
#define TFT_RST          4
#define UART_BAUD        115200
#define LINK_TIMEOUT_MS  6000UL
#define TFT_SPI_HZ       16000000UL

static const uint16_t C_BG       = 0x0841;
static const uint16_t C_CARD     = 0x18E3; // dark slate
static const uint16_t C_BORDER   = 0x3186; // muted gray
static const uint16_t C_TEXT     = 0xFFFF; // white
static const uint16_t C_MUTED_TX = 0xAD55; // light gray
static const uint16_t C_CYAN     = 0x07FF; // READY
static const uint16_t C_BLUE     = 0x24BF; // LISTEN
static const uint16_t C_AMBER    = 0xFD20; // THINK / WAIT
static const uint16_t C_GREEN    = 0x27E8; // SPEAK / OK
static const uint16_t C_RED      = 0xF800; // MUTED / OFFLINE

Adafruit_ST7735 tft(TFT_CS, TFT_DC, TFT_RST);

struct DispConfig {
  uint32_t magic;
  uint8_t  tab;     // 0=BLACKTAB, 1=GREENTAB, 2=REDTAB
  uint8_t  rot;     // 0..3 (default 1 = 160x128 landscape)
  uint8_t  invert;  // 0 or 1
  uint8_t  dispOn;  // 0 or 1
  uint16_t crc;
};

static const uint32_t CFG_MAGIC = 0x54354332UL; // "T5C2"
static DispConfig cfg = { CFG_MAGIC, 0, 1, 0, 1, 0 };

struct Telemetry {
  char timeStr[12];
  char dateStr[16];
  char state[12];
  int  muted;
  int  vol;
  char ip[20];
  int  rssi;
  int  ramPct;
  int  cpuPct;
  char slot[6];
  char wake[18];
};

static Telemetry cur = {};
static Telemetry prev = {};
static bool hasFrame = false;
static bool linkLostShown = false;
static unsigned long lastFrameMs = 0;

// Custom message overlay state (@T5M|)
static bool msgActive = false;
static unsigned long msgEndMs = 0;

static char rxBuf[240];
static size_t rxLen = 0;

static uint16_t crc16CCITT(const uint8_t *data, size_t len) {
  uint16_t crc = 0xFFFF;
  for (size_t i = 0; i < len; i++) {
    crc ^= (uint16_t)data[i] << 8;
    for (int b = 0; b < 8; b++) {
      if (crc & 0x8000) {
        crc = (crc << 1) ^ 0x1021;
      } else {
        crc <<= 1;
      }
    }
  }
  return crc;
}

static void loadConfig() {
  EEPROM.begin(64);
  DispConfig stored;
  EEPROM.get(0, stored);
  uint16_t want = crc16CCITT((const uint8_t *)&stored, sizeof(DispConfig) - sizeof(uint16_t));
  if (stored.magic == CFG_MAGIC && stored.crc == want &&
      stored.tab <= 2 && stored.rot <= 3 && stored.invert <= 1 && stored.dispOn <= 1) {
    cfg = stored;
  }
}

static void saveConfig() {
  cfg.magic = CFG_MAGIC;
  cfg.crc = crc16CCITT((const uint8_t *)&cfg, sizeof(DispConfig) - sizeof(uint16_t));
  EEPROM.put(0, cfg);
  EEPROM.commit();
}

static uint8_t tabEnum(uint8_t tab) {
  if (tab == 1) return INITR_GREENTAB;
  if (tab == 2) return INITR_REDTAB;
  return INITR_BLACKTAB;
}

static void initPanel() {
  tft.initR(tabEnum(cfg.tab));
  tft.setSPISpeed(TFT_SPI_HZ);
  tft.setRotation(cfg.rot);
  tft.invertDisplay(cfg.invert != 0);
  tft.enableDisplay(cfg.dispOn != 0);
}

static uint16_t stateColor(const char *st) {
  if (strcmp(st, "READY") == 0)   return C_CYAN;
  if (strcmp(st, "LISTEN") == 0)  return C_BLUE;
  if (strcmp(st, "THINK") == 0)   return C_AMBER;
  if (strcmp(st, "SPEAK") == 0)   return C_GREEN;
  if (strcmp(st, "MUTED") == 0)   return C_RED;
  if (strcmp(st, "OFFLINE") == 0) return C_RED;
  return C_AMBER;
}

static int rssiToBars(int rssi) {
  if (rssi == 0 || rssi < -90) return 0;
  if (rssi >= -55) return 4;
  if (rssi >= -67) return 3;
  if (rssi >= -77) return 2;
  return 1;
}

static void drawSplash(const char *subtitle, uint16_t accent) {
  int w = tft.width();
  int h = tft.height();
  tft.fillScreen(C_BG);
  tft.drawRoundRect(4, 4, w - 8, h - 8, 6, C_BORDER);
  tft.setTextWrap(false);

  tft.setTextSize(2);
  tft.setTextColor(accent);
  tft.setCursor((w - 72) / 2, 24);
  tft.print("TECHO5");

  tft.setTextSize(1);
  tft.setTextColor(C_TEXT);
  const char *sub0 = "Echo Dot 3 (Crumpet)";
  int x0 = (w - (int)strlen(sub0) * 6) / 2;
  if (x0 < 8) x0 = 8;
  tft.setCursor(x0, 50);
  tft.print(sub0);

  tft.drawFastHLine(14, 66, w - 28, C_BORDER);

  tft.setTextColor(C_MUTED_TX);
  tft.setCursor(14, 78);
  tft.print(subtitle);

  tft.setCursor(14, 96);
  tft.print("UART0 ");
  tft.print(UART_BAUD);
  tft.print(" 8N1");
}

static void drawStaticChrome() {
  tft.fillScreen(C_BG);
  tft.fillRect(0, 0, 160, 22, C_CARD);
  tft.drawFastHLine(0, 22, 160, C_BORDER);
  tft.drawFastHLine(6, 70, 148, C_BORDER);

  tft.setTextSize(1);
  tft.setTextColor(C_MUTED_TX, C_BG);
  tft.setCursor(6, 76);
  tft.print("VOL");

  tft.fillRect(0, 104, 160, 24, C_CARD);
  tft.drawFastHLine(0, 104, 160, C_BORDER);
}

static void drawRSSI(int rssi) {
  const int x0 = 134;
  const int yBase = 17;
  int bars = rssiToBars(rssi);
  tft.fillRect(x0 - 2, 3, 26, 17, C_CARD);
  for (int i = 0; i < 4; i++) {
    int h = 3 + i * 3;
    uint16_t col = (i < bars) ? C_GREEN : C_BORDER;
    tft.fillRect(x0 + i * 5, yBase - h, 3, h, col);
  }
}

static void drawProgressBar(int x, int y, int w, int h, int pct, uint16_t fillCol) {
  if (pct < 0) pct = 0;
  if (pct > 100) pct = 100;
  int fillW = ((w - 2) * pct) / 100;
  tft.drawRect(x, y, w, h, C_BORDER);
  if (fillW > 0) {
    tft.fillRect(x + 1, y + 1, fillW, h - 2, fillCol);
  }
  if (fillW < w - 2) {
    tft.fillRect(x + 1 + fillW, y + 1, (w - 2) - fillW, h - 2, C_BG);
  }
}

static void renderTelemetry(bool forceAll) {
  tft.setTextWrap(false);

  // 1. State badge + slot + RSSI (top bar)
  if (forceAll || strcmp(cur.state, prev.state) != 0) {
    uint16_t col = stateColor(cur.state);
    tft.fillRoundRect(4, 3, 68, 16, 3, col);
    tft.setTextSize(1);
    tft.setTextColor(ST77XX_BLACK, col);
    int len = strlen(cur.state);
    int tx = 4 + (68 - len * 6) / 2;
    if (tx < 6) tx = 6;
    tft.setCursor(tx, 7);
    tft.print(cur.state);
  }

  if (forceAll || strcmp(cur.slot, prev.slot) != 0) {
    tft.fillRect(78, 3, 46, 16, C_CARD);
    tft.setTextSize(1);
    tft.setTextColor(C_MUTED_TX, C_CARD);
    tft.setCursor(80, 7);
    tft.print("SLOT ");
    tft.setTextColor(C_TEXT, C_CARD);
    tft.print(cur.slot);
  }

  if (forceAll || cur.rssi != prev.rssi) {
    drawRSSI(cur.rssi);
  }

  // 2. Clock (big centered, fixed 8-char width cleared on length change)
  if (forceAll || strcmp(cur.timeStr, prev.timeStr) != 0) {
    if (forceAll || strlen(cur.timeStr) != strlen(prev.timeStr)) {
      tft.fillRect(4, 28, 152, 24, C_BG);
    }
    tft.setTextSize(3);
    tft.setTextColor(C_TEXT, C_BG);
    int len = strlen(cur.timeStr);
    int cx = (160 - len * 18) / 2;
    if (cx < 4) cx = 4;
    tft.setCursor(cx, 29);
    tft.print(cur.timeStr);
  }

  // 3. Date + wake word line (wake truncated to 11 chars so it never overlaps date)
  if (forceAll || strcmp(cur.dateStr, prev.dateStr) != 0 ||
      strcmp(cur.wake, prev.wake) != 0 || cur.muted != prev.muted) {
    tft.fillRect(6, 56, 148, 10, C_BG);
    tft.setTextSize(1);
    tft.setTextColor(C_MUTED_TX, C_BG);
    tft.setCursor(8, 57);
    tft.print(cur.dateStr);

    char wshort[12];
    strncpy(wshort, cur.wake, 11);
    wshort[11] = '\0';
    char wbuf[16];
    snprintf(wbuf, sizeof(wbuf), "[%s]", wshort);
    int wx = 154 - (int)strlen(wbuf) * 6;
    if (wx < 76) wx = 76;
    tft.setTextColor(cur.muted ? C_RED : C_CYAN, C_BG);
    tft.setCursor(wx, 57);
    tft.print(wbuf);
  }

  // 4. Volume bar + numeric %
  if (forceAll || cur.vol != prev.vol || cur.muted != prev.muted) {
    drawProgressBar(30, 76, 94, 8, cur.vol, cur.muted ? C_RED : C_CYAN);
    tft.fillRect(128, 76, 28, 8, C_BG);
    tft.setTextSize(1);
    tft.setTextColor(C_TEXT, C_BG);
    tft.setCursor(128, 76);
    char vbuf[8];
    snprintf(vbuf, sizeof(vbuf), "%3d%%", cur.vol);
    tft.print(vbuf);
  }

  // 5. RAM & CPU mini bars (y=90)
  if (forceAll || cur.ramPct != prev.ramPct || cur.cpuPct != prev.cpuPct) {
    tft.fillRect(6, 90, 148, 10, C_BG);
    tft.setTextSize(1);
    tft.setTextColor(C_MUTED_TX, C_BG);
    tft.setCursor(6, 91);
    tft.print("RAM");
    drawProgressBar(28, 91, 46, 7, cur.ramPct, C_GREEN);

    tft.setCursor(82, 91);
    tft.print("CPU");
    drawProgressBar(104, 91, 50, 7, cur.cpuPct, C_AMBER);
  }

  // 6. Bottom bar: IP + RSSI dBm
  if (forceAll || strcmp(cur.ip, prev.ip) != 0 || cur.rssi != prev.rssi) {
    tft.fillRect(0, 106, 160, 22, C_CARD);
    tft.setTextSize(1);
    tft.setTextColor(C_TEXT, C_CARD);
    tft.setCursor(6, 113);
    tft.print(cur.ip);

    char rbuf[16];
    if (cur.rssi < 0) {
      snprintf(rbuf, sizeof(rbuf), "%ddBm", cur.rssi);
    } else {
      snprintf(rbuf, sizeof(rbuf), "--");
    }
    int rx = 155 - (int)strlen(rbuf) * 6;
    tft.setTextColor(C_MUTED_TX, C_CARD);
    tft.setCursor(rx, 113);
    tft.print(rbuf);
  }

  prev = cur;
}

static void drawMessageCard(uint16_t bg, uint16_t fg, const char *l1, const char *l2, const char *l3) {
  int w = tft.width();
  int h = tft.height();
  tft.fillScreen(bg);
  tft.drawRoundRect(4, 4, w - 8, h - 8, 6, fg);
  tft.setTextWrap(false);

  tft.setTextSize(2);
  tft.setTextColor(fg, bg);
  tft.setCursor(10, 18);
  tft.print(l1);

  tft.drawFastHLine(10, 44, w - 20, fg);

  tft.setTextSize(1);
  tft.setTextColor(fg, bg);
  tft.setCursor(10, 58);
  tft.print(l2);
  tft.setCursor(10, 78);
  tft.print(l3);
}

// Verifies "@T5?<|payload>|<CRC16>" and returns pointer to NUL-terminated payload, or nullptr.
static char *verifyFramedLine(char *line, char &kindOut) {
  if (line[0] != '@' || line[1] != 'T' || line[2] != '5' || line[4] != '|') {
    return nullptr;
  }
  kindOut = line[3];
  char *payload = line + 5;
  char *lastBar = strrchr(payload, '|');
  if (!lastBar) return nullptr;

  size_t payloadLen = (size_t)(lastBar - payload);
  const char *crcHex = lastBar + 1;
  if (strlen(crcHex) != 4) return nullptr;

  char *endPtr = nullptr;
  unsigned long wantCrc = strtoul(crcHex, &endPtr, 16);
  if (!endPtr || *endPtr != '\0') return nullptr;

  uint16_t gotCrc = crc16CCITT((const uint8_t *)payload, payloadLen);
  if (gotCrc != (uint16_t)wantCrc) return nullptr;

  *lastBar = '\0';
  return payload;
}

static int splitFields(char *payload, char **out, int maxFields) {
  int count = 0;
  char *p = payload;
  while (count < maxFields) {
    out[count++] = p;
    char *bar = strchr(p, '|');
    if (!bar) break;
    *bar = '\0';
    p = bar + 1;
  }
  return count;
}

static void handleLine(char *line) {
  char kind = 0;
  char *payload = verifyFramedLine(line, kind);
  if (!payload) return;

  if (kind == 'D') {
    char *fields[11];
    if (splitFields(payload, fields, 11) != 11) return;

    Telemetry parsed;
    memset(&parsed, 0, sizeof(parsed));
    strncpy(parsed.timeStr, fields[0], sizeof(parsed.timeStr) - 1);
    strncpy(parsed.dateStr, fields[1], sizeof(parsed.dateStr) - 1);
    strncpy(parsed.state,   fields[2], sizeof(parsed.state) - 1);
    parsed.muted  = atoi(fields[3]);
    parsed.vol    = atoi(fields[4]);
    strncpy(parsed.ip,      fields[5], sizeof(parsed.ip) - 1);
    parsed.rssi   = atoi(fields[6]);
    parsed.ramPct = atoi(fields[7]);
    parsed.cpuPct = atoi(fields[8]);
    strncpy(parsed.slot,    fields[9], sizeof(parsed.slot) - 1);
    strncpy(parsed.wake,    fields[10], sizeof(parsed.wake) - 1);

    bool firstOrRecovered = (!hasFrame || linkLostShown);
    cur = parsed;
    hasFrame = true;
    linkLostShown = false;
    lastFrameMs = millis();

    if (!msgActive) {
      if (firstOrRecovered) drawStaticChrome();
      renderTelemetry(firstOrRecovered);
    }
  } else if (kind == 'C') {
    // @T5C|<tab:0..2>|<rot:0..3>|<invert:0|1>|<dispOn:0|1>|<CRC16>
    char *fields[4];
    if (splitFields(payload, fields, 4) != 4) return;
    int tab = atoi(fields[0]);
    int rot = atoi(fields[1]);
    int inv = atoi(fields[2]);
    int on  = atoi(fields[3]);
    if (tab < 0 || tab > 2 || rot < 0 || rot > 3) return;
    cfg.tab    = (uint8_t)tab;
    cfg.rot    = (uint8_t)rot;
    cfg.invert = inv ? 1 : 0;
    cfg.dispOn = on ? 1 : 0;
    saveConfig();
    initPanel();
    if (hasFrame && !linkLostShown && !msgActive) {
      drawStaticChrome();
      renderTelemetry(true);
    } else if (!hasFrame) {
      drawSplash("Waiting for Crumpet...", C_CYAN);
    }
  } else if (kind == 'M') {
    // @T5M|<ttl_sec>|<bg_hex>|<fg_hex>|<line1>|<line2>|<line3>|<CRC16>
    char *fields[6];
    if (splitFields(payload, fields, 6) != 6) return;
    unsigned long ttl = strtoul(fields[0], nullptr, 10);
    lastFrameMs = millis();
    if (ttl == 0) {
      msgActive = false;
      if (hasFrame) {
        drawStaticChrome();
        renderTelemetry(true);
      }
      return;
    }
    uint16_t bg = (uint16_t)strtoul(fields[1], nullptr, 16);
    uint16_t fg = (uint16_t)strtoul(fields[2], nullptr, 16);
    drawMessageCard(bg, fg, fields[3], fields[4], fields[5]);
    msgActive = true;
    msgEndMs = millis() + ttl * 1000UL;
  }
}

void setup() {
  // Keep Wi-Fi radio completely off to minimize current draw (~60-80 mA total with TFT).
  WiFi.persistent(false);
  WiFi.mode(WIFI_OFF);
  WiFi.forceSleepBegin();
  delay(1);

  loadConfig();
  Serial.begin(UART_BAUD);
  Serial.setRxBufferSize(512);

  initPanel();
  drawSplash("Waiting for Crumpet...", C_CYAN);
}

void loop() {
  int drained = 0;
  while (Serial.available() > 0) {
    char c = (char)Serial.read();
    if (c == '\r' || c == '\0') continue;
    if (c == '\n') {
      rxBuf[rxLen] = '\0';
      if (rxLen >= 10) {
        handleLine(rxBuf);
      }
      rxLen = 0;
    } else if (rxLen < sizeof(rxBuf) - 1) {
      rxBuf[rxLen++] = c;
    } else {
      rxLen = 0;
    }
    if (++drained >= 64) {
      drained = 0;
      yield();
    }
  }

  unsigned long now = millis();
  if (msgActive && (long)(now - msgEndMs) >= 0) {
    msgActive = false;
    if (hasFrame && !linkLostShown) {
      drawStaticChrome();
      renderTelemetry(true);
    } else {
      drawSplash("Waiting for Crumpet...", C_CYAN);
    }
  }

  if (hasFrame && !linkLostShown && !msgActive && (now - lastFrameMs > LINK_TIMEOUT_MS)) {
    linkLostShown = true;
    drawSplash("UART link lost...", C_RED);
  }
}
