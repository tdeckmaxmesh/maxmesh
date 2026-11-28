#include "MxSD.h"
#include <SD.h>
#include <esp_rom_crc.h>
#include <esp_task_wdt.h>
#include <target.h>

static bool s_mounted = false;
static uint32_t s_last_try = 0;

bool mxSdMounted() { return s_mounted; }

bool mxSdMount() {
  if (s_mounted) return true;
  if (s_last_try && millis() - s_last_try < 10000) return false;
  s_last_try = millis();
  s_mounted = SD.begin(MAX_SD_CS, board.spi, 20000000, "/sd", 5, false);
  if (!s_mounted) { SD.end(); digitalWrite(MAX_SD_CS, HIGH); }
  return s_mounted;
}

void mxSdUnmount() {
  if (s_mounted) SD.end();
  s_mounted = false;
  digitalWrite(MAX_SD_CS, HIGH);
}

static bool mkParents(const char* path) {
  char p[96]; strncpy(p, path, sizeof(p) - 1); p[sizeof(p) - 1] = 0;
  for (char* s = p + 1; *s; s++) {
    if (*s != '/') continue;
    *s = 0;
    if (!SD.exists(p) && !SD.mkdir(p)) return false;
    *s = '/';
  }
  return true;
}

bool mxSdConsole(const char* line) {
  if (strncmp(line, "!sdput ", 7) == 0) {
    unsigned long len = 0; char path[96] = "";
    if (sscanf(line + 7, "%lu %95s", &len, path) != 2 || path[0] != '/') { Serial.println("ERR args"); return true; }
    if (!mxSdMount()) { Serial.println("ERR no card"); return true; }
    if (!mkParents(path)) { Serial.println("ERR mkdir"); return true; }
    File f = SD.open(path, FILE_WRITE);
    if (!f) { Serial.println("ERR open"); return true; }
    static bool big_rx = false;   // the USB receive buffer is 256 bytes by default: a 1 KB chunk would overflow it
    if (!big_rx) { Serial.setRxBufferSize(4096); big_rx = true; }
    Serial.println("READY");
    static uint8_t buf[1024];
    uint32_t crc = 0, got = 0; bool ok = true;
    while (got < len) {
      size_t want = len - got > sizeof(buf) ? sizeof(buf) : len - got, have = 0;
      uint32_t t0 = millis();
      while (have < want && millis() - t0 < 5000) {
        int a = Serial.available();
        if (a > 0) have += Serial.readBytes(buf + have, min((size_t)a, want - have));
        else delay(1);
      }
      if (have < want) { ok = false; break; }
      if (f.write(buf, want) != want) { ok = false; break; }
      crc = esp_rom_crc32_le(crc, buf, want);
      got += want;
      Serial.println("K");
      esp_task_wdt_reset();
    }
    f.close();
    if (!ok) { SD.remove(path); Serial.println("ERR transfer"); return true; }
    Serial.printf("OK %08lx\n", (unsigned long)crc);
    return true;
  }
  if (strncmp(line, "!sdrm ", 6) == 0) {         // remove a file (or an empty folder)
    if (!mxSdMount()) { Serial.println("ERR no card"); return true; }
    bool ok = SD.remove(line + 6) || SD.rmdir(line + 6);
    Serial.println(ok ? "OK" : "ERR");
    return true;
  }
  return false;
}
