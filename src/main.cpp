// ======================================================================
//  Energie-Display – ESP32-3248S035C
//  Huawei EMMA (Modbus TCP) oder evcc (/api/state)
//  Seiten: Fluss | Verlauf | Heute | Auto | Info
// ======================================================================
#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <ArduinoOTA.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <time.h>
#include <DNSServer.h>
#include <Update.h>
#include "config.h"
#include "lgfx_cyd35c.h"
#include "modbus_tcp.h"

// ---------------------------------------------------------------- Farben
static constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
static constexpr uint16_t C_BG     = rgb(10, 14, 22);
static constexpr uint16_t C_BOX    = rgb(24, 32, 46);
static constexpr uint16_t C_BORDER = rgb(52, 64, 84);
static constexpr uint16_t C_TEXT   = rgb(235, 240, 245);
static constexpr uint16_t C_DIM    = rgb(130, 140, 155);
static constexpr uint16_t C_PV     = rgb(255, 200, 0);
static constexpr uint16_t C_IMP    = rgb(255, 80, 80);
static constexpr uint16_t C_EXP    = rgb(60, 220, 120);
static constexpr uint16_t C_BATT   = rgb(60, 170, 255);
static constexpr uint16_t C_CAR    = rgb(190, 120, 255);
static constexpr uint16_t C_HOUSE  = rgb(235, 240, 245);
static constexpr uint16_t C_LINE   = rgb(50, 60, 76);
static constexpr uint16_t C_ACCENT = rgb(0, 150, 255);
static constexpr uint16_t C_WARN   = rgb(255, 160, 0);

// ---------------------------------------------------------------- Objekte
static LGFX tft;
static LGFX_Sprite spr(&tft);
static WebServer web(80);
static Preferences prefs;
static ModbusTcp mb;

// ---------------------------------------------------------------- Daten
struct Live {
  bool valid = false;
  uint32_t ts = 0;                 // millis() der letzten gültigen Daten
  float pv = 0, house = 0, grid = 0, batt = 0, soc = NAN;
  float car = NAN, carSoc = NAN, carSession = NAN;
  bool carConnected = false, carCharging = false;
  String carMode, carName;
  double pvTotal = NAN, impTotal = NAN, expTotal = NAN;   // kWh (EMMA-Zähler)
  float rawFeedIn = NAN;
  String carVehicle;               // evcc-Name des angesteckten Fahrzeugs
} D;

// Alle in evcc konfigurierten Fahrzeuge (auch nicht angesteckte)
struct Car { String name, title; float soc = NAN, range = NAN; };
static const int MAX_CARS = 2;
static Car cars[MAX_CARS];
static int nCars = 0;

struct Today {
  uint32_t day = 0;
  double pv0 = NAN, imp0 = NAN, exp0 = NAN;               // Zählerstand um Mitternacht
  double pvWh = 0, impWh = 0, expWh = 0, houseWh = 0, chgWh = 0, disWh = 0, carWh = 0;
} T;

static char lastError[64] = "";

// Einstellungen (per Handy-Setup gespeichert, Vorgaben aus config.h)
struct Config { String ssid, pass, emmaIp, evccHost; int source = DATA_SOURCE; } cfg;
static uint32_t lastPoll = 0, lastCounter = 0, lastIntegrate = 0, lastSave = 0;

// Verlauf: 240 Minuten (4 h), Werte in 10 W
static const int HIST = 240;
static int16_t hPv[HIST], hHouse[HIST], hGrid[HIST];
static int hHead = 0, hCount = 0;
static double accPv = 0, accHouse = 0, accGrid = 0; static int accN = 0;
static uint32_t lastMinute = 0;

// ---------------------------------------------------------------- UI-State
enum Page { P_FLOW, P_HIST, P_TODAY, P_CAR, P_INFO, P_COUNT };
static const char* PAGE_NAMES[P_COUNT] = {"Fluss", "Verlauf", "Heute", "Auto", "Info"};
static int page = P_FLOW;
static uint32_t wakeUntil = 0;
static uint8_t curBright = 255;
static bool touchDown = false;

static const int W = 480, H = 320, TOP = 30, TAB_Y = 282;

// ================================================================ Helpers
static float s32(const uint16_t* r) {
  uint32_t v = ((uint32_t)r[0] << 16) | r[1];
  if (v == 0x7FFFFFFF || v == 0xFFFFFFFF) return NAN;
  return (float)(int32_t)v;
}
static double u64(const uint16_t* r) {
  uint64_t v = ((uint64_t)r[0] << 48) | ((uint64_t)r[1] << 32) | ((uint64_t)r[2] << 16) | r[3];
  if (v == 0xFFFFFFFFFFFFFFFFULL || v == 0x7FFFFFFFFFFFFFFFULL) return NAN;
  return (double)v;
}
static float nz(float v) { return isnan(v) ? 0 : v; }

static String fmtW(float w) {
  if (isnan(w)) return "--";
  char b[16]; float a = fabsf(w);
  if (a < 1000) snprintf(b, sizeof(b), "%d W", (int)roundf(a));
  else if (a < 10000) snprintf(b, sizeof(b), "%.2f kW", a / 1000);
  else snprintf(b, sizeof(b), "%.1f kW", a / 1000);
  return b;
}
static String fmtKWh(double k) {
  if (isnan(k)) return "--";
  char b[16]; snprintf(b, sizeof(b), k < 100 ? "%.1f kWh" : "%.0f kWh", k);
  return b;
}
static String fmtPct(float p) {
  if (isnan(p)) return "--";
  char b[8]; snprintf(b, sizeof(b), "%d %%", (int)roundf(p)); return b;
}
static bool timeValid() { return time(nullptr) > 1700000000; }
static uint32_t dayKey() {
  struct tm t; time_t now = time(nullptr); localtime_r(&now, &t);
  return (t.tm_year + 1900) * 10000 + (t.tm_mon + 1) * 100 + t.tm_mday;
}

// Tageswerte (Zähler wenn vorhanden, sonst integriert)
static double pvToday()  { return (!isnan(T.pv0)  && !isnan(D.pvTotal))  ? D.pvTotal  - T.pv0  : T.pvWh / 1000; }
static double impToday() { return (!isnan(T.imp0) && !isnan(D.impTotal)) ? D.impTotal - T.imp0 : T.impWh / 1000; }
static double expToday() { return (!isnan(T.exp0) && !isnan(D.expTotal)) ? D.expTotal - T.exp0 : T.expWh / 1000; }
static double consToday() {
  double c = T.houseWh / 1000 + (cfg.source == SRC_EVCC ? T.carWh / 1000 : 0);
  if (cfg.source == SRC_EMMA) {   // Energiebilanz aus Zählern ist genauer
    double b = pvToday() + impToday() - expToday() - (T.chgWh - T.disWh) / 1000;
    if (b > 0) c = b;
  }
  return c;
}
static float autarkyNow() {
  float cons = nz(D.house) + (cfg.source == SRC_EVCC ? nz(D.car) : 0);
  if (cons < 50) return NAN;
  float imp = D.grid > 0 ? D.grid : 0;
  return constrain(100.0f * (1 - imp / cons), 0, 100);
}

// ================================================================ Persistenz
static void saveToday() {
  prefs.begin("today", false);
  prefs.putULong("day", T.day);
  prefs.putDouble("pv0", T.pv0); prefs.putDouble("imp0", T.imp0); prefs.putDouble("exp0", T.exp0);
  prefs.putDouble("pvWh", T.pvWh); prefs.putDouble("impWh", T.impWh); prefs.putDouble("expWh", T.expWh);
  prefs.putDouble("houseWh", T.houseWh); prefs.putDouble("chgWh", T.chgWh);
  prefs.putDouble("disWh", T.disWh); prefs.putDouble("carWh", T.carWh);
  prefs.end();
}
static void loadToday() {
  prefs.begin("today", true);
  T.day = prefs.getULong("day", 0);
  T.pv0 = prefs.getDouble("pv0", NAN); T.imp0 = prefs.getDouble("imp0", NAN); T.exp0 = prefs.getDouble("exp0", NAN);
  T.pvWh = prefs.getDouble("pvWh", 0); T.impWh = prefs.getDouble("impWh", 0); T.expWh = prefs.getDouble("expWh", 0);
  T.houseWh = prefs.getDouble("houseWh", 0); T.chgWh = prefs.getDouble("chgWh", 0);
  T.disWh = prefs.getDouble("disWh", 0); T.carWh = prefs.getDouble("carWh", 0);
  prefs.end();
}
static void checkDayRollover() {
  if (!timeValid()) return;
  uint32_t k = dayKey();
  if (k != T.day) {
    T = Today(); T.day = k;
    T.pv0 = D.pvTotal; T.imp0 = D.impTotal; T.exp0 = D.expTotal;
    saveToday();
  }
  // Zähler-Snapshot nachholen, falls um Mitternacht noch keine Zähler da waren
  if (isnan(T.pv0) && !isnan(D.pvTotal))   { T.pv0 = D.pvTotal - T.pvWh / 1000; }
  if (isnan(T.imp0) && !isnan(D.impTotal)) { T.imp0 = D.impTotal - T.impWh / 1000; }
  if (isnan(T.exp0) && !isnan(D.expTotal)) { T.exp0 = D.expTotal - T.expWh / 1000; }
}

// ================================================================ Datenquellen
static bool fetchEmmaLive() {
  uint16_t r[8];
  if (!mb.read(30354, 8, r)) { strlcpy(lastError, mb.lastError, sizeof(lastError)); return false; }
  float pv = s32(r), load = s32(r + 2), feed = s32(r + 4), bat = s32(r + 6);
  delay(50);
  uint16_t s;
  float soc = NAN;
  if (mb.read(30368, 1, &s) && s != 0xFFFF) soc = s / 100.0f;
  delay(50);
  uint16_t g[2];
  float grid = NAN;
  if (mb.read(31657, 2, g)) grid = s32(g);
  if (isnan(grid)) grid = feed;                          // Fallback

  D.pv = nz(pv); D.house = nz(load); D.grid = nz(grid) * GRID_SIGN;
  D.batt = nz(bat) * BATT_SIGN; D.soc = soc; D.rawFeedIn = feed;
  return true;
}

static void fetchEmmaCounters() {
  uint16_t r[4];
  if (mb.read(30348, 4, r)) D.pvTotal = u64(r) / 100.0;
  delay(50);
  if (mb.read(31679, 4, r)) D.expTotal = u64(r) / 100.0;
  delay(50);
  if (mb.read(31687, 4, r)) D.impTotal = u64(r) / 100.0;
}

static void addEvccFields(JsonObject f) {
  f["pvPower"] = true; f["homePower"] = true; f["gridPower"] = true;
  f["grid"]["power"] = true;
  f["batteryPower"] = true; f["batterySoc"] = true;
  f["battery"]["power"] = true; f["battery"]["soc"] = true;
  JsonObject lp = f["loadpoints"].add<JsonObject>();
  lp["chargePower"] = true; lp["vehicleSoc"] = true; lp["connected"] = true;
  lp["charging"] = true; lp["mode"] = true; lp["vehicleTitle"] = true;
  lp["title"] = true; lp["chargedEnergy"] = true;
  lp["vehicleName"] = true; lp["vehicleRange"] = true;
  JsonObject v = f["vehicles"]["*"].to<JsonObject>();     // Wildcard: alle Fahrzeuge
  v["title"] = true; v["soc"] = true; v["range"] = true;
}

static float num(JsonVariant v) { return (v.is<float>() || v.is<int>()) ? v.as<float>() : NAN; }

static float pick(JsonVariant a, JsonVariant b) {
  if (a.is<float>() || a.is<int>()) return a.as<float>();
  if (b.is<float>() || b.is<int>()) return b.as<float>();
  return NAN;
}

static bool fetchEvcc() {
  HTTPClient http;
  http.useHTTP10(true);                       // kein chunked encoding
  http.setTimeout(4000);
  String url = String("http://") + cfg.evccHost + ":" + EVCC_PORT + "/api/state";
  if (!http.begin(url)) { strcpy(lastError, "evcc begin"); return false; }
  int code = http.GET();
  if (code != 200) { snprintf(lastError, sizeof(lastError), "evcc HTTP %d", code); http.end(); return false; }

  JsonDocument filter;
  addEvccFields(filter.to<JsonObject>());
  addEvccFields(filter["result"].to<JsonObject>());
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, http.getStream(), DeserializationOption::Filter(filter));
  http.end();
  if (err) { snprintf(lastError, sizeof(lastError), "JSON %s", err.c_str()); return false; }

  JsonVariant r = doc.as<JsonVariant>();
  if (doc["result"].is<JsonObject>()) r = doc["result"].as<JsonVariant>();
  D.pv    = nz(r["pvPower"].as<float>());
  D.house = nz(r["homePower"].as<float>());
  D.grid  = nz(pick(r["gridPower"], r["grid"]["power"])) * GRID_SIGN;
  // evcc: batteryPower + = Entladen -> intern + = Laden
  D.batt  = -nz(pick(r["batteryPower"], r["battery"]["power"])) * BATT_SIGN;
  D.soc   = pick(r["batterySoc"], r["battery"]["soc"]);

  JsonVariant lp = r["loadpoints"][0];
  if (!lp.isNull()) {
    D.car = nz(lp["chargePower"].as<float>());
    D.carSoc = lp["vehicleSoc"].is<float>() || lp["vehicleSoc"].is<int>() ? lp["vehicleSoc"].as<float>() : NAN;
    D.carConnected = lp["connected"] | false;
    D.carCharging = lp["charging"] | false;
    D.carMode = (const char*)(lp["mode"] | "");
    D.carName = (const char*)(lp["vehicleTitle"] | (const char*)(lp["title"] | ""));
    D.carSession = lp["chargedEnergy"].is<float>() || lp["chargedEnergy"].is<int>() ? lp["chargedEnergy"].as<float>() / 1000.0f : NAN;
    D.carVehicle = (const char*)(lp["vehicleName"] | "");
  }

  // Fahrzeugliste: SoC/Reichweite aus der Fahrzeug-API (auch ohne Kabel)
  int n = 0;
  JsonObject vs = r["vehicles"].as<JsonObject>();
  if (!vs.isNull()) {
    for (JsonPair kv : vs) {
      if (n >= MAX_CARS) break;
      JsonObject v = kv.value().as<JsonObject>();
      Car& c = cars[n++];
      if (c.name != kv.key().c_str()) c = Car();   // anderes Fahrzeug an dieser Stelle
      c.name = kv.key().c_str();
      c.title = (const char*)(v["title"] | kv.key().c_str());
      float soc = num(v["soc"]), range = num(v["range"]);
      // Angestecktes Auto: Werte vom Ladepunkt sind aktueller
      if (c.name == D.carVehicle && D.carConnected) {
        if (!isnan(D.carSoc)) soc = D.carSoc;
        float lr = num(lp["vehicleRange"]);
        if (!isnan(lr) && lr > 0) range = lr;
      }
      // 0 % / 0 km heisst bei evcc oft "unbekannt" -> nur übernehmen, wenn plausibel
      if (!isnan(soc) && soc > 0) c.soc = soc;
      if (!isnan(range) && range > 0) c.range = range;
    }
  }
  nCars = n;
  return true;
}

static bool evccSetMode(const char* mode) {
  HTTPClient http;
  String url = String("http://") + cfg.evccHost + ":" + EVCC_PORT + "/api/loadpoints/" + EVCC_LOADPOINT + "/mode/" + mode;
  if (!http.begin(url)) return false;
  int code = http.POST("");
  http.end();
  if (code != 200) snprintf(lastError, sizeof(lastError), "Modus: HTTP %d", code);
  return code == 200;
}

// ================================================================ Integration / Verlauf
static void integrate() {
  uint32_t now = millis();
  if (lastIntegrate) {
    double h = (now - lastIntegrate) / 3.6e6;
    if (h < 0.1) {
      T.pvWh += max(D.pv, 0.0f) * h;
      if (D.grid > 0) T.impWh += D.grid * h; else T.expWh += -D.grid * h;
      T.houseWh += max(D.house, 0.0f) * h;
      if (D.batt > 0) T.chgWh += D.batt * h; else T.disWh += -D.batt * h;
      if (!isnan(D.car)) T.carWh += max(D.car, 0.0f) * h;
    }
  }
  lastIntegrate = now;

  accPv += D.pv; accHouse += D.house + (cfg.source == SRC_EVCC ? nz(D.car) : 0); accGrid += D.grid; accN++;
  if (now - lastMinute >= 60000) {
    lastMinute = now;
    hPv[hHead]    = (int16_t)(accPv / accN / 10);
    hHouse[hHead] = (int16_t)(accHouse / accN / 10);
    hGrid[hHead]  = (int16_t)(accGrid / accN / 10);
    hHead = (hHead + 1) % HIST; if (hCount < HIST) hCount++;
    accPv = accHouse = accGrid = 0; accN = 0;
    if (page == P_HIST) { extern void drawHistory(); drawHistory(); }
  }
}

// ================================================================ Zeichnen: Basis
static void textAt(int x, int y, const String& s, uint16_t col, const lgfx::IFont* f,
                   textdatum_t d = textdatum_t::top_left) {
  tft.setFont(f); tft.setTextColor(col); tft.setTextDatum(d); tft.drawString(s, x, y);
}

// Flackerfreies Feld: Sprite zeichnen und am Stück rausschieben
static void field(int x, int y, int w, int h, const String& s, uint16_t col, const lgfx::IFont* f,
                  uint16_t bg = C_BOX, textdatum_t d = textdatum_t::middle_center) {
  spr.setColorDepth(16);
  if (!spr.createSprite(w, h)) return;
  spr.fillScreen(bg);
  spr.setFont(f); spr.setTextColor(col); spr.setTextDatum(d);
  int tx = (d == textdatum_t::middle_left) ? 0 : (d == textdatum_t::middle_right ? w - 1 : w / 2);
  spr.drawString(s, tx, h / 2);
  spr.pushSprite(x, y);
  spr.deleteSprite();
}

static void box(int x, int y, int w, int h, const char* label, uint16_t accent) {
  tft.fillRoundRect(x, y, w, h, 8, C_BOX);
  tft.drawRoundRect(x, y, w, h, 8, C_BORDER);
  tft.fillRect(x + 8, y, w - 16, 3, accent);
  if (label && label[0]) textAt(x + w / 2, y + 7, label, C_DIM, &fonts::FreeSans9pt7b, textdatum_t::top_center);
}

static void drawStatusBar() {
  struct tm t; char buf[32] = "--:--";
  if (timeValid()) { time_t n = time(nullptr); localtime_r(&n, &t); strftime(buf, sizeof(buf), "%H:%M  %d.%m.", &t); }
  field(8, 2, 150, 26, buf, C_TEXT, &fonts::FreeSansBold9pt7b, C_BG, textdatum_t::middle_left);

  const char* src = cfg.source == SRC_EMMA ? "EMMA" : "evcc";
  uint32_t age = D.valid ? (millis() - D.ts) / 1000 : 9999;
  uint16_t dot = age < 20 ? C_EXP : (age < 120 ? C_WARN : C_IMP);
  field(180, 2, 120, 26, src, C_DIM, &fonts::FreeSans9pt7b, C_BG);
  tft.fillCircle(312, 15, 5, dot);

  int rssi = WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : -127;
  int bars = rssi > -60 ? 4 : rssi > -70 ? 3 : rssi > -80 ? 2 : rssi > -90 ? 1 : 0;
  tft.fillRect(430, 2, 44, 26, C_BG);
  for (int i = 0; i < 4; i++) {
    int bh = 5 + i * 5;
    tft.fillRect(440 + i * 8, 24 - bh, 5, bh, i < bars ? C_TEXT : C_LINE);
  }
}

static void drawTabs() {
  int tw = W / P_COUNT;
  tft.fillRect(0, TAB_Y, W, H - TAB_Y, C_BG);
  tft.drawFastHLine(0, TAB_Y, W, C_BORDER);
  for (int i = 0; i < P_COUNT; i++) {
    bool a = i == page;
    if (a) tft.fillRect(i * tw + 4, TAB_Y + 4, tw - 8, H - TAB_Y - 8, C_BOX);
    if (a) tft.fillRect(i * tw + 14, H - 6, tw - 28, 3, C_ACCENT);
    textAt(i * tw + tw / 2, TAB_Y + (H - TAB_Y) / 2 - 2, PAGE_NAMES[i], a ? C_TEXT : C_DIM,
           &fonts::FreeSans9pt7b, textdatum_t::middle_center);
  }
}

// ================================================================ Seite: Fluss
// Knoten
static const int PVX = 185, PVY = 36, PVW = 110, PVH = 58;
static const int GX = 8,   GY = 128, GW = 110, GH = 64;
static const int HX = 185, HY = 128, HW = 110, HH = 64;
static const int BX = 362, BY = 128, BW = 110, BH = 64;
static const int AX = 185, AY = 214, AW = 110, AH = 60;

struct Flow { int x0, y0, x1, y1; float power; uint16_t col; float phase; };
static Flow flows[4] = {
  {240, PVY + PVH, 240, HY, 0, C_PV, 0},          // PV -> Haus
  {GX + GW, 160, HX, 160, 0, C_IMP, 0},           // Netz -> Haus
  {HX + HW, 160, BX, 160, 0, C_BATT, 0},          // Haus -> Batterie
  {240, HY + HH, 240, AY, 0, C_CAR, 0},           // Haus -> Auto
};
static bool hasCar() { return cfg.source == SRC_EVCC; }

static void drawFlowStatic() {
  box(PVX, PVY, PVW, PVH, "Solar", C_PV);
  box(GX, GY, GW, GH, "Netz", C_IMP);
  box(HX, HY, HW, HH, "Haus", C_HOUSE);
  box(BX, BY, BW, BH, "Batterie", C_BATT);
  if (hasCar()) box(AX, AY, AW, AH, "Auto", C_CAR);
  else box(AX, AY, AW, AH, "Autarkie", C_EXP);

  // Ecken: Tageswerte
  textAt(10, 40, "PV heute", C_DIM, &fonts::FreeSans9pt7b);
  textAt(470, 40, "Verbrauch heute", C_DIM, &fonts::FreeSans9pt7b, textdatum_t::top_right);
  textAt(10, 214, "Bezug heute", C_DIM, &fonts::FreeSans9pt7b);
  textAt(470, 214, "Einspeisung heute", C_DIM, &fonts::FreeSans9pt7b, textdatum_t::top_right);
}

static void drawFlowValues() {
  const lgfx::IFont* big = &fonts::FreeSansBold12pt7b;
  field(PVX + 4, PVY + 26, PVW - 8, 28, fmtW(D.pv), C_PV, big);

  uint16_t gc = D.grid > 20 ? C_IMP : (D.grid < -20 ? C_EXP : C_TEXT);
  field(GX + 4, GY + 26, GW - 8, 34, fmtW(D.grid), gc, big);
  tft.fillRect(GX + 8, GY, GW - 16, 3, gc);

  float cons = D.house;
  field(HX + 4, HY + 26, HW - 8, 34, fmtW(cons), C_HOUSE, big);

  // Batterie: Leistung + SoC-Balken mit Prozent
  field(BX + 4, BY + 22, BW - 8, 20, fmtW(D.batt), C_BATT, &fonts::FreeSansBold9pt7b);
  {
    int bw = BW - 16, bh = 16;
    int fill = isnan(D.soc) ? 0 : (int)(bw * constrain(D.soc, 0, 100) / 100);
    spr.setColorDepth(16);
    if (spr.createSprite(bw, bh)) {
      spr.fillScreen(C_BOX);
      spr.fillRoundRect(0, 0, bw, bh, 4, C_LINE);
      if (fill > 0) spr.fillRoundRect(0, 0, max(fill, 8), bh, 4, D.soc < 15 ? C_IMP : C_BATT);
      spr.setFont(&fonts::Font2); spr.setTextColor(C_TEXT); spr.setTextDatum(textdatum_t::middle_center);
      spr.drawString(fmtPct(D.soc), bw / 2, bh / 2 + 1);
      spr.pushSprite(BX + 8, BY + 44);
      spr.deleteSprite();
    }
  }

  if (hasCar()) {
    String s = D.carConnected ? fmtW(D.car) : String("--");
    field(AX + 4, AY + 24, AW - 8, 22, s, C_CAR, &fonts::FreeSansBold9pt7b);
    String nm;
    for (int i = 0; i < nCars; i++) if (cars[i].name == D.carVehicle) nm = cars[i].title;
    String s2 = !D.carConnected ? String("frei")
              : (nm.length() ? nm.substring(0, 9) + " " : String("")) + (isnan(D.carSoc) ? String("") : fmtPct(D.carSoc));
    field(AX + 4, AY + 44, AW - 8, 14, s2, C_DIM, &fonts::Font2);
  } else {
    field(AX + 4, AY + 26, AW - 8, 30, fmtPct(autarkyNow()), C_EXP, big);
  }

  field(10, 60, 165, 30, fmtKWh(pvToday()), C_PV, big, C_BG, textdatum_t::middle_left);
  field(305, 60, 165, 30, fmtKWh(consToday()), C_HOUSE, big, C_BG, textdatum_t::middle_right);
  field(10, 234, 165, 30, fmtKWh(impToday()), C_IMP, big, C_BG, textdatum_t::middle_left);
  field(305, 234, 165, 30, fmtKWh(expToday()), C_EXP, big, C_BG, textdatum_t::middle_right);

  flows[0].power = D.pv;
  flows[1].power = D.grid;
  flows[1].col = D.grid >= 0 ? C_IMP : C_EXP;
  flows[2].power = D.batt;
  flows[3].power = hasCar() ? nz(D.car) : 0;
}

// Animierte Punkte auf den Verbindungslinien
static void animateFlows() {
  int n = hasCar() ? 4 : 3;
  for (int i = 0; i < n; i++) {
    Flow& f = flows[i];
    bool vert = f.x0 == f.x1;
    int len = vert ? (f.y1 - f.y0) : (f.x1 - f.x0);
    int sw = vert ? 12 : len, sh = vert ? len : 12;
    spr.setColorDepth(16);
    if (!spr.createSprite(sw, sh)) continue;
    spr.fillScreen(C_BG);
    bool active = fabsf(f.power) > 20;
    if (vert) spr.fillRect(4, 0, 4, len, active ? C_LINE : rgb(32, 38, 50));
    else      spr.fillRect(0, 4, len, 4, active ? C_LINE : rgb(32, 38, 50));
    if (active) {
      float speed = 0.6f + min(fabsf(f.power) / 1500.0f, 4.0f);
      float spacing = 22;
      f.phase = fmodf(f.phase + (f.power > 0 ? speed : -speed), spacing);
      for (float p = fmodf(f.phase, spacing); p < len; p += spacing) {
        float q = p < 0 ? p + spacing : p;
        if (q >= len) continue;
        if (vert) spr.fillCircle(6, (int)q, 4, f.col);
        else      spr.fillCircle((int)q, 6, 4, f.col);
      }
    }
    spr.pushSprite(vert ? f.x0 - 6 : f.x0, vert ? f.y0 : f.y0 - 6);
    spr.deleteSprite();
  }
}

// ================================================================ Seite: Verlauf
void drawHistory() {
  const int X0 = 52, Y0 = 40, X1 = 470, Y1 = 250;
  tft.fillRect(0, TOP + 2, W, TAB_Y - TOP - 3, C_BG);

  int maxv = 100;  // in 10 W
  for (int i = 0; i < hCount; i++) {
    maxv = max(maxv, (int)abs(hPv[i])); maxv = max(maxv, (int)abs(hHouse[i])); maxv = max(maxv, (int)abs(hGrid[i]));
  }
  int stepKw = maxv <= 200 ? 1 : maxv <= 500 ? 2 : maxv <= 1000 ? 5 : 10;     // kW pro Linie
  int topKw = ((maxv / 100) / stepKw + 1) * stepKw;
  int minv = 0;
  for (int i = 0; i < hCount; i++) minv = min(minv, (int)hGrid[i]);
  int botKw = minv < -5 ? -((-minv / 100) / stepKw + 1) * stepKw : 0;

  auto yOf = [&](float kw) {
    int y = Y1 - (int)((kw - botKw) * (Y1 - Y0) / (float)(topKw - botKw));
    return constrain(y, Y0, Y1);
  };
  for (int k = botKw; k <= topKw; k += stepKw) {
    int y = yOf(k);
    tft.drawFastHLine(X0, y, X1 - X0, k == 0 ? C_BORDER : C_LINE);
    char b[8]; snprintf(b, sizeof(b), "%d", k);
    textAt(X0 - 6, y, b, C_DIM, &fonts::Font2, textdatum_t::middle_right);
  }
  textAt(X0 - 6, Y0 - 12, "kW", C_DIM, &fonts::Font2, textdatum_t::middle_right);
  const char* xl[] = {"-4h", "-3h", "-2h", "-1h", "jetzt"};
  for (int i = 0; i <= 4; i++) {
    int x = X0 + i * (X1 - X0) / 4;
    tft.drawFastVLine(x, Y0, Y1 - Y0, C_LINE);
    textAt(x, Y1 + 4, xl[i], C_DIM, &fonts::Font2, textdatum_t::top_center);
  }

  if (hCount < 2) {
    textAt((X0 + X1) / 2, (Y0 + Y1) / 2, "Verlauf sammelt sich (1 Punkt/Minute)", C_DIM,
           &fonts::FreeSans9pt7b, textdatum_t::middle_center);
  } else {
    auto xOf = [&](int age) { return X1 - age * (X1 - X0) / (HIST - 1); };   // age 0 = jetzt
    for (int a = 0; a < hCount - 1; a++) {
      int i0 = (hHead - 1 - a + HIST) % HIST, i1 = (hHead - 2 - a + HIST) % HIST;
      int xa = xOf(a), xb = xOf(a + 1);
      tft.drawLine(xb, yOf(hHouse[i1] / 100.0f), xa, yOf(hHouse[i0] / 100.0f), C_HOUSE);
      uint16_t gc = hGrid[i0] >= 0 ? C_IMP : C_EXP;
      tft.drawLine(xb, yOf(hGrid[i1] / 100.0f), xa, yOf(hGrid[i0] / 100.0f), gc);
      tft.drawLine(xb, yOf(hPv[i1] / 100.0f), xa, yOf(hPv[i0] / 100.0f), C_PV);
      tft.drawLine(xb, yOf(hPv[i1] / 100.0f) - 1, xa, yOf(hPv[i0] / 100.0f) - 1, C_PV);
    }
  }
  // Legende
  int ly = Y1 + 22;
  tft.fillRect(X0, ly - 3, 14, 4, C_PV);    textAt(X0 + 18, ly, "Solar", C_DIM, &fonts::Font2, textdatum_t::middle_left);
  tft.fillRect(X0 + 80, ly - 3, 14, 4, C_HOUSE); textAt(X0 + 98, ly, "Verbrauch", C_DIM, &fonts::Font2, textdatum_t::middle_left);
  tft.fillRect(X0 + 190, ly - 3, 14, 4, C_IMP);  textAt(X0 + 208, ly, "Bezug", C_DIM, &fonts::Font2, textdatum_t::middle_left);
  tft.fillRect(X0 + 270, ly - 3, 14, 4, C_EXP);  textAt(X0 + 288, ly, "Einspeisung", C_DIM, &fonts::Font2, textdatum_t::middle_left);
}

// ================================================================ Seite: Heute
static const int TW = 150, TH = 72;
static int tileX(int c) { return 10 + c * (TW + 10); }
static int tileY(int r) { return 40 + r * (TH + 8); }

static void drawTodayStatic() {
  const char* lbl[6] = {"Solar-Ertrag", "Verbrauch", "Netzbezug", "Einspeisung", "Eigenverbrauch", "Autarkie"};
  uint16_t ac[6] = {C_PV, C_HOUSE, C_IMP, C_EXP, C_PV, C_EXP};
  for (int i = 0; i < 6; i++) box(tileX(i % 3), tileY(i / 3), TW, TH, lbl[i], ac[i]);
  textAt(10, 206, "Batterie geladen / entladen", C_DIM, &fonts::FreeSans9pt7b);
  if (hasCar()) textAt(10, 244, "Auto geladen (heute)", C_DIM, &fonts::FreeSans9pt7b);
}

static void drawTodayValues() {
  double pv = pvToday(), imp = impToday(), exp_ = expToday(), cons = consToday();
  float ev  = pv > 0.05 ? constrain(100.0 * (pv - exp_) / pv, 0.0, 100.0) : NAN;
  float aut = cons > 0.05 ? constrain(100.0 * (cons - imp) / cons, 0.0, 100.0) : NAN;
  String v[6] = {fmtKWh(pv), fmtKWh(cons), fmtKWh(imp), fmtKWh(exp_), fmtPct(ev), fmtPct(aut)};
  uint16_t c[6] = {C_PV, C_HOUSE, C_IMP, C_EXP, C_TEXT, C_TEXT};
  for (int i = 0; i < 6; i++)
    field(tileX(i % 3) + 4, tileY(i / 3) + 30, TW - 8, 34, v[i], c[i], &fonts::FreeSansBold12pt7b);

  String b = fmtKWh(T.chgWh / 1000) + "  /  " + fmtKWh(T.disWh / 1000);
  field(250, 202, 220, 26, b, C_BATT, &fonts::FreeSansBold9pt7b, C_BG, textdatum_t::middle_right);
  if (hasCar()) field(250, 240, 220, 26, fmtKWh(T.carWh / 1000), C_CAR, &fonts::FreeSansBold9pt7b, C_BG, textdatum_t::middle_right);
}

// ================================================================ Seite: Auto
static const char* MODES[4]  = {"off", "now", "minpv", "pv"};
static const char* MLABEL[4] = {"Aus", "Sofort", "Min+PV", "PV"};
static const int MBY = 222, MBH = 50, MBW = 108;
static int modeBtnX(int i) { return 10 + i * (MBW + 10); }

static int carsDrawn = -1;
static const int CY = 36, CH = 118, CW = 225;
static int cardX(int i) { return 10 + i * (CW + 10); }

static void drawCarStatic() {
  if (!hasCar()) {
    textAt(W / 2, 110, "Fahrzeugdaten kommen von evcc.", C_TEXT, &fonts::FreeSans12pt7b, textdatum_t::middle_center);
    textAt(W / 2, 145, "Im Setup Quelle \"evcc\" waehlen:", C_DIM, &fonts::FreeSans9pt7b, textdatum_t::middle_center);
    textAt(W / 2, 170, String("http://") + HOSTNAME + ".local/setup", C_DIM, &fonts::FreeSans9pt7b, textdatum_t::middle_center);
    return;
  }
  int n = max(nCars, 1);
  for (int i = 0; i < MAX_CARS; i++) {
    if (i < n) box(cardX(i), CY, CW, CH, "", C_CAR);
    else tft.fillRect(cardX(i), CY, CW, CH, C_BG);
  }
  textAt(10, 166, "Ladeleistung", C_DIM, &fonts::FreeSans9pt7b);
  textAt(470, 166, "Diese Ladung", C_DIM, &fonts::FreeSans9pt7b, textdatum_t::top_right);
  carsDrawn = nCars;
}

// Eine Fahrzeugkarte: Name, SoC-Balken, Reichweite, Status
static void drawCarCard(int i, const String& title, float soc, float range, bool plugged, bool charging) {
  int x = cardX(i);
  field(x + 6, CY + 6, CW - 12, 22, title, C_TEXT, &fonts::FreeSansBold9pt7b);

  int bw = CW - 24, bh = 30;
  spr.setColorDepth(16);
  if (spr.createSprite(bw, bh)) {
    spr.fillScreen(C_BOX);
    spr.fillRoundRect(0, 0, bw, bh, 6, C_LINE);
    if (!isnan(soc)) {
      uint16_t col = soc < 20 ? C_IMP : C_CAR;
      spr.fillRoundRect(0, 0, max(12, (int)(bw * constrain(soc, 0, 100) / 100)), bh, 6, col);
    }
    spr.setFont(&fonts::FreeSansBold12pt7b); spr.setTextColor(C_TEXT); spr.setTextDatum(textdatum_t::middle_center);
    spr.drawString(fmtPct(soc), bw / 2, bh / 2 + 1);
    spr.pushSprite(x + 12, CY + 34);
    spr.deleteSprite();
  }

  String r = isnan(range) ? String("Reichweite --") : String((int)roundf(range)) + " km";
  field(x + 6, CY + 68, CW - 12, 20, r, C_TEXT, &fonts::FreeSans9pt7b);
  String st = !plugged ? "nicht angesteckt" : (charging ? "laedt" : "angesteckt");
  field(x + 6, CY + 90, CW - 12, 20, st, charging ? C_EXP : (plugged ? C_CAR : C_DIM), &fonts::FreeSans9pt7b);
}

static void drawCarValues() {
  if (!hasCar()) return;
  if (carsDrawn != nCars) drawCarStatic();

  if (nCars == 0) {
    // ältere evcc-Version ohne Fahrzeugliste: nur Ladepunkt
    String t = D.carName.length() ? D.carName : String("Fahrzeug");
    drawCarCard(0, t, D.carSoc, NAN, D.carConnected, D.carCharging);
  } else {
    for (int i = 0; i < nCars; i++) {
      bool plugged = D.carConnected && cars[i].name == D.carVehicle;
      drawCarCard(i, cars[i].title, cars[i].soc, cars[i].range, plugged, plugged && D.carCharging);
    }
  }

  field(10, 186, 200, 28, D.carConnected ? fmtW(D.car) : String("--"), C_CAR, &fonts::FreeSansBold12pt7b, C_BG, textdatum_t::middle_left);
  field(270, 186, 200, 28, fmtKWh(D.carSession), C_CAR, &fonts::FreeSansBold12pt7b, C_BG, textdatum_t::middle_right);

  for (int i = 0; i < 4; i++) {
    bool a = D.carMode == MODES[i];
    tft.fillRoundRect(modeBtnX(i), MBY, MBW, MBH, 10, a ? C_ACCENT : C_BOX);
    tft.drawRoundRect(modeBtnX(i), MBY, MBW, MBH, 10, a ? C_ACCENT : C_BORDER);
    textAt(modeBtnX(i) + MBW / 2, MBY + MBH / 2, MLABEL[i], C_TEXT, &fonts::FreeSansBold9pt7b, textdatum_t::middle_center);
  }
}

// ================================================================ Seite: Info
static void drawInfoValues() {
  char l[12][64]; int n = 0;
  snprintf(l[n++], 64, "IP: %s   RSSI: %d dBm", WiFi.localIP().toString().c_str(), WiFi.RSSI());
  snprintf(l[n++], 64, "Quelle: %s", cfg.source == SRC_EMMA ? "EMMA Modbus TCP" : "evcc /api/state");
  snprintf(l[n++], 64, "Uptime: %lu min   Heap: %u kB", millis() / 60000, ESP.getFreeHeap() / 1024);
  snprintf(l[n++], 64, "Daten-Alter: %lu s", D.valid ? (millis() - D.ts) / 1000 : 0);
  snprintf(l[n++], 64, "Fehler: %s", lastError[0] ? lastError : "keine");
  snprintf(l[n++], 64, "PV %.0f W | Haus %.0f W", D.pv, D.house);
  snprintf(l[n++], 64, "Netz %.0f W (+Bezug) | 30358 roh: %.0f", D.grid, D.rawFeedIn);
  snprintf(l[n++], 64, "Batt %.0f W (+Laden) | SoC %.1f %%", D.batt, D.soc);
  snprintf(l[n++], 64, "Zaehler PV %.2f | Imp %.2f | Exp %.2f", D.pvTotal, D.impTotal, D.expTotal);
  snprintf(l[n++], 64, "Einstellungen: http://%s/setup", WiFi.localIP().toString().c_str());
  for (int i = 0; i < n; i++)
    field(10, 36 + i * 24, 460, 22, l[i], i == 4 && lastError[0] ? C_WARN : C_TEXT, &fonts::Font2, C_BG, textdatum_t::middle_left);
}

// ================================================================ Seitensteuerung
static void drawPage() {
  tft.fillRect(0, TOP, W, TAB_Y - TOP, C_BG);
  switch (page) {
    case P_FLOW:  drawFlowStatic(); drawFlowValues(); break;
    case P_HIST:  drawHistory(); break;
    case P_TODAY: drawTodayStatic(); drawTodayValues(); break;
    case P_CAR:   drawCarStatic(); drawCarValues(); break;
    case P_INFO:  drawInfoValues(); break;
  }
  drawTabs();
}
static void updatePage() {
  switch (page) {
    case P_FLOW:  drawFlowValues(); break;
    case P_TODAY: drawTodayValues(); break;
    case P_CAR:   drawCarValues(); break;
    case P_INFO:  drawInfoValues(); break;
    default: break;
  }
}

// ================================================================ Helligkeit / LED
static uint8_t targetBright() {
  if (millis() < wakeUntil) return BRIGHT_DAY;
  if (timeValid()) {
    struct tm t; time_t n = time(nullptr); localtime_r(&n, &t);
    int h = t.tm_hour;
    bool night = NIGHT_START > NIGHT_END ? (h >= NIGHT_START || h < NIGHT_END) : (h >= NIGHT_START && h < NIGHT_END);
    if (night) return BRIGHT_NIGHT;
  }
  return BRIGHT_DAY;
}
static void updateLed() {
  if (!LED_ENABLED) return;
  bool fresh = D.valid && millis() - D.ts < 60000;
  bool green = fresh && D.grid < -LED_THRESHOLD_W;
  bool red = fresh && D.grid > LED_THRESHOLD_W;
  bool night = curBright < BRIGHT_DAY && millis() >= wakeUntil;
  digitalWrite(4, (red && !night) ? LOW : HIGH);     // aktiv LOW
  digitalWrite(16, (green && !night) ? LOW : HIGH);
  digitalWrite(17, HIGH);
}

// ================================================================ Touch
static void handleTouch() {
  int32_t x, y;
  bool down = tft.getTouch(&x, &y);
  if (down && !touchDown) {
    touchDown = true;
    bool wasDim = curBright < BRIGHT_DAY && millis() >= wakeUntil;
    wakeUntil = millis() + WAKE_SECONDS * 1000UL;
    if (curBright != BRIGHT_DAY) { curBright = BRIGHT_DAY; tft.setBrightness(curBright); updateLed(); }
    if (wasDim) return;                               // erster Tap weckt nur

    if (y >= TAB_Y) {
      int p = x / (W / P_COUNT);
      if (p >= 0 && p < P_COUNT && p != page) { page = p; drawPage(); }
      return;
    }
    if (page == P_CAR && hasCar() && y >= MBY && y < MBY + MBH) {
      for (int i = 0; i < 4; i++) {
        if (x >= modeBtnX(i) && x < modeBtnX(i) + MBW) {
          tft.drawRoundRect(modeBtnX(i), MBY, MBW, MBH, 10, C_TEXT);
          if (evccSetMode(MODES[i])) { D.carMode = MODES[i]; lastPoll = 0; }
          drawCarValues();
        }
      }
      return;
    }
    // Wischen ersetzt: Tap links/rechts im Inhalt = Seite zurück/vor
    if (x < 60)       { page = (page + P_COUNT - 1) % P_COUNT; drawPage(); }
    else if (x > 420) { page = (page + 1) % P_COUNT; drawPage(); }
  } else if (!down) {
    touchDown = false;
  }
}

// ================================================================ Webserver
static void handleJson() {
  JsonDocument d;
  d["pv"] = D.pv; d["house"] = D.house; d["grid"] = D.grid; d["battery"] = D.batt;
  if (!isnan(D.soc)) d["soc"] = D.soc;
  if (hasCar()) {
    d["car"] = D.car; if (!isnan(D.carSoc)) d["carSoc"] = D.carSoc; d["carMode"] = D.carMode;
    JsonArray ca = d["vehicles"].to<JsonArray>();
    for (int i = 0; i < nCars; i++) {
      JsonObject o = ca.add<JsonObject>();
      o["name"] = cars[i].title;
      if (!isnan(cars[i].soc)) o["soc"] = cars[i].soc;
      if (!isnan(cars[i].range)) o["range"] = cars[i].range;
    }
  }
  JsonObject t = d["today"].to<JsonObject>();
  t["pv"] = pvToday(); t["import"] = impToday(); t["export"] = expToday();
  t["consumption"] = consToday(); t["battCharged"] = T.chgWh / 1000; t["battDischarged"] = T.disWh / 1000;
  d["age_s"] = D.valid ? (millis() - D.ts) / 1000 : -1;
  d["error"] = lastError;
  String out; serializeJson(d, out);
  web.send(200, "application/json", out);
}
static void handleRoot() {
  String h = F("<!doctype html><meta name=viewport content='width=device-width'><meta http-equiv=refresh content=5>"
               "<title>Energie</title><style>body{font-family:sans-serif;background:#0a0e16;color:#eee;padding:16px}"
               "td{padding:6px 14px}</style><h2>Energie-Display</h2><table>");
  auto row = [&](const char* k, const String& v) { h += "<tr><td>"; h += k; h += "</td><td><b>"; h += v; h += "</b></td></tr>"; };
  row("Solar", fmtW(D.pv)); row("Haus", fmtW(D.house));
  row(D.grid >= 0 ? "Netzbezug" : "Einspeisung", fmtW(D.grid));
  row(D.batt >= 0 ? "Batterie laedt" : "Batterie entlaedt", fmtW(D.batt)); row("SoC", fmtPct(D.soc));
  if (hasCar()) {
    row("Ladeleistung", fmtW(D.car));
    for (int i = 0; i < nCars; i++)
      row(cars[i].title.c_str(), fmtPct(cars[i].soc) + (isnan(cars[i].range) ? String("") : "  /  " + String((int)cars[i].range) + " km"));
  }
  row("PV heute", fmtKWh(pvToday())); row("Bezug heute", fmtKWh(impToday())); row("Einspeisung heute", fmtKWh(expToday()));
  row("Fehler", lastError[0] ? lastError : "keine");
  h += F("</table><p><a style=color:#6af href=/json>JSON</a></p>");
  web.send(200, "text/html", h);
}

// ================================================================ Einstellungen / Handy-Setup
static void loadConfig() {
  prefs.begin("cfg", true);
  String defSsid = String(WIFI_SSID) == "DEIN_WLAN" ? "" : WIFI_SSID;
  char ip[20]; IPAddress e(EMMA_IP); snprintf(ip, sizeof(ip), "%u.%u.%u.%u", e[0], e[1], e[2], e[3]);
  cfg.ssid = prefs.getString("ssid", defSsid);
  cfg.pass = prefs.getString("pass", WIFI_PASS);
  cfg.emmaIp = prefs.getString("emma", ip);
  cfg.evccHost = prefs.getString("evcc", EVCC_HOST);
  cfg.source = prefs.getInt("src", DATA_SOURCE);
  prefs.end();
}
static void saveConfig() {
  prefs.begin("cfg", false);
  prefs.putString("ssid", cfg.ssid); prefs.putString("pass", cfg.pass);
  prefs.putString("emma", cfg.emmaIp); prefs.putString("evcc", cfg.evccHost);
  prefs.putInt("src", cfg.source);
  prefs.end();
}

static String htmlEsc(const String& v) { String o = v; o.replace("&", "&amp;"); o.replace("\"", "&quot;"); o.replace("<", "&lt;"); return o; }

static String setupPage(bool scan) {
  String h = F("<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width'>"
               "<title>Energie-Display Setup</title><style>body{font-family:sans-serif;background:#0a0e16;color:#eee;"
               "padding:18px;max-width:480px;margin:auto}label{display:block;margin-top:16px;color:#9ab}"
               "input,select{width:100%;padding:12px;font-size:17px;margin-top:6px;border-radius:8px;border:1px solid #345;"
               "background:#18202e;color:#fff;box-sizing:border-box}button{margin-top:24px;width:100%;padding:15px;"
               "font-size:18px;background:#0a8cff;color:#fff;border:0;border-radius:10px}small{color:#789}</style>"
               "<h2>Energie-Display</h2><form method=post action=/save>");
  h += F("<label>WLAN</label><input name=ssid list=nets value=\""); h += htmlEsc(cfg.ssid); h += F("\"><datalist id=nets>");
  if (scan) {
    int n = WiFi.scanNetworks();
    for (int i = 0; i < n; i++) { h += "<option value=\""; h += htmlEsc(WiFi.SSID(i)); h += "\">"; }
    WiFi.scanDelete();
  }
  h += F("</datalist><label>WLAN-Passwort</label><input name=pass type=password value=\""); h += htmlEsc(cfg.pass);
  h += F("\"><label>Datenquelle</label><select name=src><option value=1");
  if (cfg.source == SRC_EMMA) h += " selected";
  h += F(">Huawei EMMA direkt</option><option value=2");
  if (cfg.source == SRC_EVCC) h += " selected";
  h += F(">evcc (mit Autos)</option></select><label>IP des EMMA</label><input name=emma inputmode=decimal value=\"");
  h += htmlEsc(cfg.emmaIp);
  h += F("\"><label>IP von evcc / NAS <small>(nur bei evcc)</small></label><input name=evcc inputmode=decimal value=\"");
  h += htmlEsc(cfg.evccHost);
  h += F("\"><button>Speichern &amp; neu starten</button></form>");
  return h;
}

static void handleSave() {
  if (web.hasArg("ssid")) cfg.ssid = web.arg("ssid");
  if (web.hasArg("pass")) cfg.pass = web.arg("pass");
  if (web.hasArg("emma")) cfg.emmaIp = web.arg("emma");
  if (web.hasArg("evcc")) cfg.evccHost = web.arg("evcc");
  if (web.hasArg("src")) cfg.source = web.arg("src").toInt() == SRC_EVCC ? SRC_EVCC : SRC_EMMA;
  saveConfig();
  web.send(200, "text/html", F("<meta charset=utf-8><body style='font-family:sans-serif;background:#0a0e16;color:#eee;padding:20px'>"
                               "<h2>Gespeichert</h2>Das Display startet neu und verbindet sich mit dem WLAN.</body>"));
  delay(1500);
  ESP.restart();
}

// Eigenes WLAN "Energie-Display" aufmachen und auf Eingaben vom Handy warten
static void runSetupPortal(const char* reason) {
  WiFi.disconnect(true);
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP("Energie-Display");
  DNSServer dns;
  dns.start(53, "*", WiFi.softAPIP());

  tft.fillScreen(C_BG);
  textAt(W / 2, 30, "Einrichtung", C_TEXT, &fonts::FreeSansBold18pt7b, textdatum_t::top_center);
  if (reason && reason[0]) textAt(W / 2, 78, reason, C_WARN, &fonts::FreeSans9pt7b, textdatum_t::top_center);
  const char* steps[] = {
    "1.  Mit dem Handy ins WLAN  \"Energie-Display\"",
    "2.  Die Setup-Seite oeffnet sich automatisch",
    "     (sonst im Browser: 192.168.4.1)",
    "3.  WLAN, Passwort und EMMA-IP eintragen",
    "4.  Speichern - fertig"};
  for (int i = 0; i < 5; i++) textAt(40, 120 + i * 32, steps[i], C_TEXT, &fonts::FreeSans12pt7b);

  web.on("/", []() { web.send(200, "text/html", setupPage(true)); });
  web.on("/save", HTTP_POST, handleSave);
  web.onNotFound([]() { web.sendHeader("Location", "http://192.168.4.1/"); web.send(302, "text/plain", ""); });
  web.begin();
  uint32_t t0 = millis();
  while (true) {
    dns.processNextRequest(); web.handleClient(); delay(5);
    // Router nur kurz weg? Nach 5 Min ohne Eingabe neu versuchen
    if (!cfg.ssid.isEmpty() && WiFi.softAPgetStationNum() == 0 && millis() - t0 > 300000) ESP.restart();
  }
}

// ================================================================ Setup / Loop
static void connectWifi() {
  if (cfg.ssid.isEmpty()) runSetupPortal("");
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(HOSTNAME);
  WiFi.begin(cfg.ssid.c_str(), cfg.pass.c_str());
  tft.fillScreen(C_BG);
  textAt(W / 2, 140, "Verbinde mit WLAN ...", C_TEXT, &fonts::FreeSans12pt7b, textdatum_t::middle_center);
  textAt(W / 2, 172, cfg.ssid, C_DIM, &fonts::FreeSans9pt7b, textdatum_t::middle_center);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 30000) delay(200);
  if (WiFi.status() != WL_CONNECTED) runSetupPortal("WLAN-Verbindung fehlgeschlagen - bitte pruefen");

  // IP kurz anzeigen (fuer Router-Reservierung und EMMA-Freigabe)
  tft.fillScreen(C_BG);
  textAt(W / 2, 110, "Verbunden", C_EXP, &fonts::FreeSansBold18pt7b, textdatum_t::middle_center);
  textAt(W / 2, 160, "IP dieses Displays:", C_DIM, &fonts::FreeSans12pt7b, textdatum_t::middle_center);
  textAt(W / 2, 200, WiFi.localIP().toString(), C_TEXT, &fonts::FreeSansBold18pt7b, textdatum_t::middle_center);
  delay(5000);
}

void setup() {
  Serial.begin(115200);
  pinMode(4, OUTPUT); pinMode(16, OUTPUT); pinMode(17, OUTPUT);
  digitalWrite(4, HIGH); digitalWrite(16, HIGH); digitalWrite(17, HIGH);

  tft.init();
  tft.setRotation(DISPLAY_ROTATION);
  tft.setBrightness(BRIGHT_DAY); curBright = BRIGHT_DAY;
  wakeUntil = millis() + WAKE_SECONDS * 1000UL;

  loadConfig();
  connectWifi();
  configTzTime(TZ_INFO, "ch.pool.ntp.org", "pool.ntp.org");

  ArduinoOTA.setHostname(HOSTNAME);
  ArduinoOTA.onStart([]() {
    tft.fillScreen(C_BG);
    textAt(W / 2, H / 2, "Update ...", C_TEXT, &fonts::FreeSans12pt7b, textdatum_t::middle_center);
  });
  ArduinoOTA.begin();
  MDNS.addService("http", "tcp", 80);
  web.on("/", handleRoot);
  web.on("/json", handleJson);
  web.on("/setup", []() { web.send(200, "text/html", setupPage(false)); });

  // Update per Browser: http://<IP>/update  -> firmware-ota.bin hochladen
  web.on("/update", HTTP_GET, []() {
    web.send(200, "text/html", F("<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width'>"
      "<body style='font-family:sans-serif;background:#0a0e16;color:#eee;padding:20px;max-width:480px;margin:auto'>"
      "<h2>Firmware-Update</h2><p>Neueste Datei: <a style=color:#6af "
      "href='https://olihaus.github.io/energie-display/firmware-ota.bin'>firmware-ota.bin</a> herunterladen, "
      "dann hier ausw&auml;hlen.</p><form method=post enctype=multipart/form-data>"
      "<input type=file name=fw accept=.bin style='margin:16px 0'><br>"
      "<button style='padding:14px 24px;font-size:17px;background:#0a8cff;color:#fff;border:0;border-radius:10px'>"
      "Update starten</button></form>"));
  });
  web.on("/update", HTTP_POST,
    []() {
      bool ok = !Update.hasError();
      web.send(200, "text/html", ok ? F("<meta charset=utf-8><body style='font-family:sans-serif;padding:20px'>"
                                        "<h2>Update ok</h2>Das Display startet neu.")
                                    : F("<h2>Update fehlgeschlagen</h2>"));
      delay(1500);
      if (ok) ESP.restart();
    },
    []() {
      HTTPUpload& up = web.upload();
      if (up.status == UPLOAD_FILE_START) {
        tft.fillScreen(C_BG);
        textAt(W / 2, H / 2, "Update ...", C_TEXT, &fonts::FreeSans12pt7b, textdatum_t::middle_center);
        Update.begin(UPDATE_SIZE_UNKNOWN);
      } else if (up.status == UPLOAD_FILE_WRITE) {
        Update.write(up.buf, up.currentSize);
      } else if (up.status == UPLOAD_FILE_END) {
        Update.end(true);
      }
    });
  web.on("/save", HTTP_POST, handleSave);
  web.begin();

  IPAddress emma;
  if (!emma.fromString(cfg.emmaIp)) emma = IPAddress(EMMA_IP);
  mb.begin(emma, EMMA_PORT, EMMA_UNIT_ID);
  loadToday();
  lastMinute = millis();

  tft.fillScreen(C_BG);
  drawStatusBar();
  drawPage();
}

void loop() {
  ArduinoOTA.handle();
  web.handleClient();
  handleTouch();

  static uint32_t lastWifiCheck = 0;
  if (millis() - lastWifiCheck > 10000) {
    lastWifiCheck = millis();
    if (WiFi.status() != WL_CONNECTED) WiFi.reconnect();
  }

  // Daten holen
  if (WiFi.status() == WL_CONNECTED && (lastPoll == 0 || millis() - lastPoll >= POLL_MS)) {
    lastPoll = millis();
    bool ok;
    if (cfg.source == SRC_EMMA) {
      ok = fetchEmmaLive();
      if (ok && (lastCounter == 0 || millis() - lastCounter >= COUNTER_MS)) {
        lastCounter = millis(); delay(50); fetchEmmaCounters();
      }
    } else {
      ok = fetchEvcc();
    }
    if (ok) {
      D.valid = true; D.ts = millis(); lastError[0] = 0;
      checkDayRollover();
      integrate();
      updatePage();
      updateLed();
    }
    if (millis() - lastSave > 600000) { lastSave = millis(); if (T.day) saveToday(); }
  }

  // Animation ~25 fps
  static uint32_t lastAnim = 0;
  if (page == P_FLOW && millis() - lastAnim >= 40) { lastAnim = millis(); animateFlows(); }

  // Statusleiste + Helligkeit
  static uint32_t lastSec = 0;
  if (millis() - lastSec >= 1000) {
    lastSec = millis();
    drawStatusBar();
    uint8_t b = targetBright();
    if (b != curBright) { curBright = b; tft.setBrightness(b); updateLed(); }
  }
}
