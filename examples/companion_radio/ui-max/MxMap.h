#pragma once
// maxmesh map: Web-Mercator ("slippy map") view of my position and every contact that shares its location,
// drawn over optional offline map tiles from the microSD card.
//
// Tiles: /maps/<z>/<x>/<y>.bin = 256x256 pixels, 1 bit per pixel, 1 = black, rows of 32 bytes, MSB first
// (8192 bytes). All-white tiles are simply absent. /maps/info.txt (optional): "zmin zmax lat lon".
// Made by maxmesh/tools/make_map.py from OpenStreetMap data (c) OpenStreetMap contributors (ODbL).
#include <Arduino.h>
#include <Adafruit_GFX.h>

struct MapPt {
  int32_t lat, lon;     // 1e-6 degrees
  uint8_t type;         // ADV_TYPE_*
  uint8_t fav;
  char name[16];
  uint8_t pub[32];
};

class MxMap {
public:
  double clat = 0, clon = 0;   // view centre
  int z = 13;
  int zmin = 3, zmax = 17;
  bool has_center = false;

  void open();                 // mount the SD card (once) and read /maps/info.txt
  bool sdOk() const { return _sd_ok; }
  bool tilesSeen() const { return _tiles_drawn; }

  // Draw the map into the rectangle. pts = located contacts, sel = selected index or -1.
  void draw(Adafruit_GFX& g, int x0, int y0, int w, int h, const MapPt* pts, int n, int sel,
            bool have_me, double mylat, double mylon);
  void pan(int dx, int dy);    // in screen pixels
  void zoomBy(int dz);
  void center(double lat, double lon) { clat = lat; clon = lon; has_center = true; }

  static double metersPerPixel(double lat, int z);

private:
  bool _sd_ok = false, _opened = false, _tiles_drawn = false, _tiles_known = false;
  struct Tile { int z, x, y; bool present; uint32_t used; uint8_t* data; };
  Tile _cache[12] = {};
  uint32_t _clock = 0;
  const uint8_t* tile(int tz, int tx, int ty);   // nullptr = white / missing
};

// Global pixel coordinates at zoom z (256-px tiles).
void mxProject(double lat, double lon, int z, double& px, double& py);
void mxUnproject(double px, double py, int z, double& lat, double& lon);
