# Energie-Display – so einfach geht's

## Einmalig auf dem PC
1. **VS Code** installieren (code.visualstudio.com).
2. In VS Code links auf das Quadrat-Symbol klicken, **PlatformIO IDE** suchen, installieren und VS Code neu starten.

## Display bespielen
3. Diese ZIP entpacken. In VS Code unter **Datei → Ordner öffnen** den Ordner `emma-display` wählen.
4. Das Display per USB anschliessen.
5. Unten in der blauen Leiste auf **→** (Upload) klicken und etwa 5 Minuten warten.

## Einrichten per Handy
6. Auf dem Display steht jetzt „Einrichtung“. Verbinde dich mit dem Handy mit dem WLAN **Energie-Display**.
7. Die Seite öffnet sich von selbst (sonst im Browser `192.168.4.1` eingeben). Dort WLAN, Passwort und EMMA-IP eintragen und auf **Speichern** tippen.
8. Das Display zeigt danach seine **IP**. Diese IP im Router fest reservieren und in FusionSolar beim EMMA unter Modbus-TCP als **Client IP-Adresse** eintragen.

Einstellungen kannst du später jederzeit unter `http://<IP-des-Displays>/setup` ändern.
Falls eine rote Fehlermeldung kommt oder es bei „Connecting…“ hängen bleibt: BOOT gedrückt halten, kurz RST drücken, BOOT loslassen.

---
## Technisches
- Seiten: Fluss · Verlauf · Heute · Auto (evcc) · Info
- Vorzeichen falsch? `GRID_SIGN` / `BATT_SIGN` in `config.h`
- Display-Probleme: `DISPLAY_INVERT`, `DISPLAY_BGR`, `DISPLAY_ROTATION`, `TOUCH_I2C_ADDR` in `config.h`
- Register (EMMA, Unit 0): 30354 PV, 30356 Last, 30360 Batterie, 30368 SoC, 31657 Netz, 30348/31679/31687 Zähler
