#pragma once
// ======================================================================
//  KONFIGURATION
//  Normalerweise musst du hier NICHTS ändern: WLAN, EMMA-IP und Quelle
//  gibst du nach dem Flashen bequem per Handy ein (WLAN "Energie-Display").
//  Diese Werte sind nur Vorgaben.
// ======================================================================

// --- WLAN -------------------------------------------------------------
#define WIFI_SSID       "DEIN_WLAN"
#define WIFI_PASS       "DEIN_PASSWORT"
#define HOSTNAME        "energie-display"   // -> http://energie-display.local

// --- Datenquelle -------------------------------------------------------
// SRC_EMMA : liest direkt per Modbus TCP vom Huawei EMMA (ohne evcc)
// SRC_EVCC : liest von evcc (/api/state) – inkl. Wallbox, Auto-SoC, Lademodus
// WICHTIG: Der EMMA akzeptiert nur EINEN Modbus-Client. Läuft evcc schon
// am EMMA, dann SRC_EVCC verwenden.
#define SRC_EMMA 1
#define SRC_EVCC 2
#define DATA_SOURCE     SRC_EMMA

// EMMA (Modbus TCP muss in FusionSolar mit Installateur-Konto aktiviert sein:
// Gerät in Betrieb nehmen > Kommunikationseinstellungen > Modbus TCP)
#define EMMA_IP         192, 168, 8, 50     // Kommas statt Punkte!
#define EMMA_PORT       502
#define EMMA_UNIT_ID    0

// evcc
#define EVCC_HOST       "192.168.8.20"      // z.B. IP vom NAS
#define EVCC_PORT       7070
#define EVCC_LOADPOINT  1                   // für Lademodus-Buttons

// --- Vorzeichen (falls Richtung falsch angezeigt wird: auf -1 setzen) --
// Intern gilt: Netz + = Bezug, - = Einspeisung | Batterie + = Laden
#define GRID_SIGN       1
#define BATT_SIGN       1

// --- Abfrage -----------------------------------------------------------
#define POLL_MS         5000                // Live-Werte
#define COUNTER_MS      60000               // Zählerstände (EMMA)

// --- Anzeige -----------------------------------------------------------
#define BRIGHT_DAY      200                 // 0..255
#define BRIGHT_NIGHT    10                  // 0 = Display nachts aus
#define NIGHT_START     22                  // Stunde
#define NIGHT_END       6
#define WAKE_SECONDS    60                  // nach Touch hell
#define DISPLAY_INVERT  false               // Farben invertiert? -> true
#define DISPLAY_BGR     false               // Rot/Blau vertauscht? -> true
#define DISPLAY_ROTATION 1                  // 1 oder 3 (Querformat)
#define TOUCH_I2C_ADDR  0x5D                // Touch tot? -> 0x14 probieren

// --- RGB-LED auf der Rückseite -----------------------------------------
#define LED_ENABLED     true
#define LED_THRESHOLD_W 500                 // grün = Überschuss, rot = Bezug

// Zeitzone Schweiz
#define TZ_INFO         "CET-1CEST,M3.5.0,M10.5.0/3"
