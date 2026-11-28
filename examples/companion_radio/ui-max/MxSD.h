#pragma once
// microSD on the T-Deck MAX's shared SPI bus (LoRa + e-paper + SD). Mounted on first use and kept mounted;
// everything that touches it runs in the main loop, so it never collides with the radio or the screen.
#include <Arduino.h>

bool mxSdMount();      // true if a FAT card is mounted (retries a failed mount at most every 10 s)
bool mxSdMounted();
void mxSdUnmount();

// Test console upload: "!sdput <len> <path>" -> READY, then the PC sends <len> bytes in 1024-byte chunks,
// each answered with "K"; finally "OK <crc32 hex>". Creates parent folders. Returns true if handled.
bool mxSdConsole(const char* line);
