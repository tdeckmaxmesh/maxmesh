#pragma once
// maxmesh diagnostics: a small ring of recent events (sleep/wake, buttons, lock/unlock, renders, keys) that
// survives crashes and software restarts (RTC memory) and is also written to flash at important moments, so
// even a freeze followed by the reset button leaves a trace. At every start a report of the previous run is
// written to /mx_lastrun.txt and one line is appended to /mx_boots.txt (console: !bootlog).
#include <Arduino.h>
#include <FS.h>

enum MxEvType : uint8_t {
  EV_NONE = 0,
  EV_SLEEP,      // a = requested ms
  EV_WAKE,       // a = wake cause | pins: bit8 BOOT low, bit9 KB INT low, bit10 LoRa DIO1 high
  EV_BTN,        // a = bit0 down, bit1 latched
  EV_UNLOCK,
  EV_LOCK,       // a = 1 button, 2 auto-lock, 3 Alt+L / menu
  EV_BTN_IGNORED,// a = ms since last toggle
  EV_RENDER,     // a = screen
  EV_KEY,        // a = key code
  EV_USB_RESTART,
  EV_POWEROFF,   // a = 1 button, 2 menu, 3 low battery
  EV_CLOCK,      // a = unix time (written with each flush)
  EV_SAVE,       // a = ms the contact save took
  EV_COUNT
};

void mxEv(uint8_t type, uint32_t a = 0);        // record an event (cheap)
void mxEvFlushSoon();                           // ask for a flash copy at the next safe moment
void mxLogBegin(fs::FS& fs, int reset_reason);  // at start: write the previous run's report
void mxLogLoop(fs::FS& fs, uint32_t unix_now);  // in the main loop: does the flash copies
void mxLogFlushNow(fs::FS& fs, uint32_t unix_now);   // before power-off / restart
void mxLogPrint(fs::FS& fs);                    // console dump
