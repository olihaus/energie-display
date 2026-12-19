#pragma once
// Minimaler Modbus-TCP-Client (Funktion 0x03, Holding Register)
// Hält die Verbindung offen – der EMMA mag keine ständigen Neuverbindungen.
#include <WiFi.h>

class ModbusTcp {
public:
  void begin(IPAddress ip, uint16_t port, uint8_t unit) { _ip = ip; _port = port; _unit = unit; }

  bool read(uint16_t addr, uint16_t n, uint16_t* out, int unit = -1) {
    if (n == 0 || n > 120) return false;
    if (!ensure()) return false;
    while (_c.available()) _c.read();

    uint8_t req[12];
    _tid++;
    req[0] = _tid >> 8; req[1] = _tid & 0xFF;
    req[2] = 0; req[3] = 0; req[4] = 0; req[5] = 6;
    req[6] = unit >= 0 ? (uint8_t)unit : _unit; req[7] = 0x03;
    req[8] = addr >> 8; req[9] = addr & 0xFF;
    req[10] = n >> 8;   req[11] = n & 0xFF;
    if (_c.write(req, 12) != 12) { fail("write"); return false; }

    uint8_t hdr[9];
    if (!readN(hdr, 9)) { fail("timeout"); return false; }
    if (hdr[7] & 0x80) {                       // Modbus-Exception
      snprintf(lastError, sizeof(lastError), "Exception %u @%u", hdr[8], addr);
      return false;
    }
    uint8_t bc = hdr[8];
    if (bc != n * 2) { fail("len"); return false; }
    uint8_t buf[240];
    if (!readN(buf, bc)) { fail("timeout2"); return false; }
    for (uint16_t i = 0; i < n; i++) out[i] = (buf[2 * i] << 8) | buf[2 * i + 1];
    lastError[0] = 0;
    return true;
  }

  // Huawei "2B"-Befehl (Read Device Identification, MEI 0x0E), ein Objekt lesen.
  // Gibt den Wert als String zurück, "" bei Fehler.
  String readDeviceId(uint8_t objectId, uint8_t unit = 0) {
    if (!ensure()) return "";
    while (_c.available()) _c.read();
    uint8_t req[11];
    _tid++;
    req[0] = _tid >> 8; req[1] = _tid & 0xFF; req[2] = 0; req[3] = 0; req[4] = 0; req[5] = 5;
    req[6] = unit; req[7] = 0x2B; req[8] = 0x0E; req[9] = 0x04; req[10] = objectId;   // 0x04 = einzelnes Objekt
    if (_c.write(req, 11) != 11) { fail("write"); return ""; }
    uint8_t hdr[7];
    if (!readN(hdr, 7)) { fail("2B timeout"); return ""; }
    uint16_t len = (hdr[4] << 8) | hdr[5];                 // Länge ab Unit-ID
    if (len < 2 || len > 260) { fail("2B len"); return ""; }
    uint8_t buf[260];
    if (!readN(buf, len - 1)) { fail("2B timeout2"); return ""; }
    if (buf[0] & 0x80) { snprintf(lastError, sizeof(lastError), "2B Exception %u", buf[1]); return ""; }
    // buf: FC 2B, MEI 0E, code, conformity, more, next, count, [id, len, value...]
    if (len - 1 < 9) return "";
    uint8_t vlen = buf[8];
    if (9 + vlen > len - 1) vlen = len - 1 - 9;
    String v;
    for (int i = 0; i < vlen; i++) v += (char)buf[9 + i];
    return v;
  }

  void stop() { _c.stop(); }
  char lastError[48] = "";

private:
  bool ensure() {
    if (_c.connected()) return true;
    _c.stop();
    if (!_c.connect(_ip, _port, 3000)) {
      snprintf(lastError, sizeof(lastError), "connect failed %s", _ip.toString().c_str());
      return false;
    }
    _c.setNoDelay(true);
    delay(1000);                                // Huawei braucht kurz nach dem Connect
    return true;
  }
  bool readN(uint8_t* b, size_t n) {
    uint32_t t0 = millis(); size_t got = 0;
    while (got < n) {
      if (millis() - t0 > 3000) return false;
      int a = _c.available();
      if (a > 0) got += _c.read(b + got, n - got);
      else delay(2);
    }
    return true;
  }
  void fail(const char* why) { snprintf(lastError, sizeof(lastError), "Modbus %s", why); _c.stop(); }

  WiFiClient _c;
  IPAddress _ip;
  uint16_t _port = 502, _tid = 0;
  uint8_t _unit = 0;
};
