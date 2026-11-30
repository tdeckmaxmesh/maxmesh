#include "MxLog.h"
#include <esp_attr.h>

#define EV_N        48
#define EV_MAGIC    0x4D584556u   // "MXEV"
#define EV_FILE     "/mx_events"
#define LASTRUN     "/mx_lastrun.txt"
#define BOOTS       "/mx_boots.txt"
#define BOOTS_MAX   4096          // keep the boot list short

struct MxEv { uint32_t ms; uint32_t a; uint8_t type; uint8_t pad[3]; };
struct MxRing { uint32_t magic; uint32_t head; uint32_t boot; uint32_t up_s; MxEv ev[EV_N]; };

RTC_NOINIT_ATTR static MxRing r_ring;      // survives panics, watchdogs and software restarts
static bool s_flush_req = false;
static uint32_t s_last_flush = 0;

static const char* evName(uint8_t t) {
  static const char* n[] = { "-", "sleep", "wake", "button", "UNLOCK", "LOCK", "btn-ignored", "render", "key",
                             "usb-restart", "POWEROFF", "clock", "contact-save" };
  return t < EV_COUNT ? n[t] : "?";
}

void mxEv(uint8_t type, uint32_t a) {
  if (r_ring.magic != EV_MAGIC) return;
  MxEv& e = r_ring.ev[r_ring.head % EV_N];
  e.ms = millis(); e.a = a; e.type = type;
  r_ring.head++;
  r_ring.up_s = millis() / 1000;
  if (type == EV_UNLOCK || type == EV_LOCK || type == EV_BTN || type == EV_POWEROFF || type == EV_USB_RESTART)
    s_flush_req = true;
  if (type == EV_WAKE && (a & 0x100)) s_flush_req = true;     // woken by the side button
}

void mxEvFlushSoon() { s_flush_req = true; }

static void writeRing(fs::FS& fs) {
  File f = fs.open(EV_FILE ".tmp", "w", true);
  if (!f) return;
  size_t w = f.write((const uint8_t*)&r_ring, sizeof(r_ring));
  f.close();
  if (w == sizeof(r_ring) && !fs.rename(EV_FILE ".tmp", EV_FILE)) { fs.remove(EV_FILE); fs.rename(EV_FILE ".tmp", EV_FILE); }
}

void mxLogFlushNow(fs::FS& fs, uint32_t unix_now) {
  if (r_ring.magic != EV_MAGIC) return;
  mxEv(EV_CLOCK, unix_now);
  writeRing(fs);
  s_flush_req = false; s_last_flush = millis();
}

void mxLogLoop(fs::FS& fs, uint32_t unix_now) {
  uint32_t now = millis();
  if (r_ring.magic == EV_MAGIC) r_ring.up_s = now / 1000;   // how long this run has lasted (for the next report)
  if ((s_flush_req && now - s_last_flush > 5000) || now - s_last_flush > 10UL * 60 * 1000) mxLogFlushNow(fs, unix_now);
}

static void dumpRing(Print& out, const MxRing& r) {
  uint32_t n = r.head < EV_N ? r.head : EV_N;
  for (uint32_t i = r.head - n; i != r.head; i++) {
    const MxEv& e = r.ev[i % EV_N];
    out.printf("  %8.3fs %-12s %lu", e.ms / 1000.0, evName(e.type), (unsigned long)e.a);
    if (e.type == EV_WAKE) out.printf("  (cause %lu%s%s%s%s)", (unsigned long)(e.a & 0xFF), (e.a & 0x100) ? " BOOT" : "",
                                     (e.a & 0x200) ? " KB" : "", (e.a & 0x400) ? " LORA" : "", (e.a & 0x800) ? " TOUCH" : "");
    out.print("\n");
  }
}

static const char* reasonName(int r) {
  switch (r) {
    case 1: return "power-on/reset button"; case 3: return "software restart"; case 4: return "PANIC (crash)";
    case 5: return "interrupt WATCHDOG"; case 6: return "task WATCHDOG (hang)"; case 7: return "other watchdog";
    case 8: return "deep sleep wake (power button)"; case 9: return "BROWNOUT (battery dip)"; case 2: return "external pin";
    default: return "unknown";
  }
}

void mxLogBegin(fs::FS& fs, int reason) {
  // the previous run: RTC ring if it survived (crash / software restart), else the last flash copy
  MxRing prev; bool have = false; const char* src = "";
  if (r_ring.magic == EV_MAGIC && r_ring.head > 0) { prev = r_ring; have = true; src = "memory"; }
  else {
    File f = fs.open(EV_FILE, "r");
    if (f) { have = f.read((uint8_t*)&prev, sizeof(prev)) == sizeof(prev) && prev.magic == EV_MAGIC; f.close(); src = "flash copy"; }
  }
  uint32_t boot = have ? prev.boot + 1 : 1;

  File rep = fs.open(LASTRUN, "w", true);
  if (rep) {
    rep.printf("Start #%lu, reason %d = %s\n", (unsigned long)boot, reason, reasonName(reason));
    if (have) {
      rep.printf("Previous run #%lu: up ~%lu s, last %u events (from %s):\n", (unsigned long)prev.boot,
                 (unsigned long)prev.up_s, (unsigned)(prev.head < EV_N ? prev.head : EV_N), src);
      dumpRing(rep, prev);
    } else rep.print("No record of the previous run.\n");
    rep.close();
  }
  // one line per start, keep the list short
  File b = fs.open(BOOTS, "a", true);
  if (b) {
    b.printf("#%lu reason=%d %s prev_up=%lus\n", (unsigned long)boot, reason, reasonName(reason), have ? (unsigned long)prev.up_s : 0UL);
    size_t sz = b.size(); b.close();
    if (sz > BOOTS_MAX) {                         // drop the older half
      File in = fs.open(BOOTS, "r"); String s = in ? in.readString() : String(); if (in) in.close();
      int cut = s.indexOf('\n', s.length() / 2);
      File out = fs.open(BOOTS, "w", true); if (out) { out.print(s.substring(cut + 1)); out.close(); }
    }
  }
  memset(&r_ring, 0, sizeof(r_ring));
  r_ring.magic = EV_MAGIC; r_ring.boot = boot;
  writeRing(fs);
}

void mxLogPrint(fs::FS& fs) {
  for (const char* p : { BOOTS, LASTRUN }) {
    Serial.printf("==== %s\n", p);
    File f = fs.open(p, "r");
    if (f) { while (f.available()) Serial.write(f.read()); f.close(); }
  }
  Serial.println("==== this run (memory):");
  dumpRing(Serial, r_ring);
  Serial.println("OK");
}
