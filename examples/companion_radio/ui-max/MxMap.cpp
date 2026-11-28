#include "MxMap.h"
#include "MxSD.h"
#include <SD.h>
#include <GxEPD2.h>
#include <helpers/AdvertDataHelpers.h>

#define BLACK GxEPD_BLACK
#define WHITE GxEPD_WHITE

void mxProject(double lat, double lon, int z, double& px, double& py) {
  if (lat > 85.0511) lat = 85.0511;
  if (lat < -85.0511) lat = -85.0511;
  double n = 256.0 * (double)(1UL << z);
  px = (lon + 180.0) / 360.0 * n;
  double r = lat * DEG_TO_RAD;
  py = (1.0 - log(tan(r) + 1.0 / cos(r)) / PI) / 2.0 * n;
}

void mxUnproject(double px, double py, int z, double& lat, double& lon) {
  double n = 256.0 * (double)(1UL << z);
  lon = px / n * 360.0 - 180.0;
  lat = atan(sinh(PI * (1.0 - 2.0 * py / n))) * RAD_TO_DEG;
}

double MxMap::metersPerPixel(double lat, int z) {
  return 156543.03392 * cos(lat * DEG_TO_RAD) / (double)(1UL << z);
}

void MxMap::open() {
  // forget cached tiles (and "no tile here" answers): the card may have changed since the last visit
  for (auto& t : _cache) { t.z = -1; t.used = 0; }
  _opened = true;
  _sd_ok = mxSdMount();
  if (!_sd_ok) return;
  File f = SD.open("/maps/info.txt");
  if (f) {
    String s = f.readStringUntil('\n'); f.close();
    int a, b; float la, lo;
    if (sscanf(s.c_str(), "%d %d %f %f", &a, &b, &la, &lo) == 4 && a >= 0 && b <= 20 && a <= b) {
      zmin = a < 3 ? 3 : a; zmax = b; _tiles_known = true;
      if (!has_center) center(la, lo);
    }
  }
}

const uint8_t* MxMap::tile(int tz, int tx, int ty) {
  int n = 1 << tz;
  if (!_sd_ok || tx < 0 || ty < 0 || tx >= n || ty >= n) return nullptr;
  Tile* lru = &_cache[0];
  for (auto& t : _cache) {
    if (t.data && t.z == tz && t.x == tx && t.y == ty) { t.used = ++_clock; return t.present ? t.data : nullptr; }
    if (!t.data) { lru = &t; break; }
    if (t.used < lru->used) lru = &t;
  }
  if (!lru->data) lru->data = (uint8_t*)ps_malloc(8192);
  if (!lru->data) return nullptr;
  lru->z = tz; lru->x = tx; lru->y = ty; lru->used = ++_clock; lru->present = false;
  char p[40]; snprintf(p, sizeof(p), "/maps/%d/%d/%d.bin", tz, tx, ty);
  if (SD.exists(p)) {
    File f = SD.open(p);
    if (f) { lru->present = f.read(lru->data, 8192) == 8192; f.close(); }
  }
  return lru->present ? lru->data : nullptr;
}

void MxMap::pan(int dx, int dy) {
  double px, py; mxProject(clat, clon, z, px, py);
  mxUnproject(px + dx, py + dy, z, clat, clon);
}

void MxMap::zoomBy(int dz) {
  z += dz;
  int top = _tiles_known ? zmax : 18;   // with map tiles on the card, stop at their deepest level
  if (z < 3) z = 3;
  if (z > top) z = top;
}

// ---- drawing helpers ----
struct Rect { int x0, y0, x1, y1; };
static bool overlaps(const Rect& a, const Rect& b) { return a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1; }

static void symbol(Adafruit_GFX& g, int x, int y, uint8_t type, bool fav) {
  switch (type) {
    case ADV_TYPE_REPEATER:   // filled triangle (a tower)
      g.fillTriangle(x, y - 6, x - 6, y + 4, x + 6, y + 4, WHITE);
      g.fillTriangle(x, y - 4, x - 4, y + 3, x + 4, y + 3, BLACK);
      break;
    case ADV_TYPE_ROOM:       // filled square
      g.fillRect(x - 5, y - 5, 11, 11, WHITE);
      g.fillRect(x - 4, y - 4, 9, 9, BLACK);
      break;
    case ADV_TYPE_SENSOR:     // x
      g.fillRect(x - 4, y - 4, 9, 9, WHITE);
      g.drawLine(x - 3, y - 3, x + 3, y + 3, BLACK); g.drawLine(x - 3, y + 3, x + 3, y - 3, BLACK);
      break;
    default:                  // companion: circle (filled = favourite)
      g.fillCircle(x, y, 5, WHITE);
      if (fav) g.fillCircle(x, y, 4, BLACK); else { g.drawCircle(x, y, 4, BLACK); g.drawCircle(x, y, 3, BLACK); }
      break;
  }
}

void MxMap::draw(Adafruit_GFX& g, int x0, int y0, int w, int h, const MapPt* pts, int n, int sel,
                 bool have_me, double mylat, double mylon) {
  g.fillRect(x0, y0, w, h, WHITE);
  double cx, cy; mxProject(clat, clon, z, cx, cy);
  long left = lround(cx) - w / 2, top = lround(cy) - h / 2;

  // tiles
  _tiles_drawn = false;
  if (_sd_ok) {
    long tx0 = (long)floor(left / 256.0), ty0 = (long)floor(top / 256.0);
    long tx1 = (long)floor((left + w - 1) / 256.0), ty1 = (long)floor((top + h - 1) / 256.0);
    for (long ty = ty0; ty <= ty1; ty++) for (long tx = tx0; tx <= tx1; tx++) {
      const uint8_t* t = tile(z, tx, ty);
      if (!t) continue;
      _tiles_drawn = true;
      long ox = tx * 256 - left, oy = ty * 256 - top;     // tile origin on screen (relative to x0,y0)
      int ry0 = oy < 0 ? -oy : 0, ry1 = oy + 256 > h ? h - oy : 256;
      int rx0 = ox < 0 ? -ox : 0, rx1 = ox + 256 > w ? w - ox : 256;
      for (int ry = ry0; ry < ry1; ry++) {
        const uint8_t* row = t + ry * 32;
        for (int rx = rx0; rx < rx1; ) {
          uint8_t b = row[rx >> 3];
          if (!b) { rx = (rx | 7) + 1; continue; }
          if (b & (0x80 >> (rx & 7))) g.drawPixel(x0 + ox + rx, y0 + oy + ry, BLACK);
          rx++;
        }
      }
    }
  }

  // contacts (selected one last, on top)
  Rect labels[64]; int nl = 0;
  auto plot = [&](int i, bool selected) {
    double px, py; mxProject(pts[i].lat / 1e6, pts[i].lon / 1e6, z, px, py);
    int sx = x0 + (int)lround(px - left), sy = y0 + (int)lround(py - top);
    if (sx < x0 + 6 || sx > x0 + w - 7 || sy < y0 + 7 || sy > y0 + h - 7) return;   // keep symbols inside the map area
    if (selected) { g.drawCircle(sx, sy, 10, BLACK); g.drawCircle(sx, sy, 11, BLACK); g.drawCircle(sx, sy, 12, WHITE); }
    symbol(g, sx, sy, pts[i].type, pts[i].fav);
    // label to the right, if it doesn't collide
    char nm[12]; strncpy(nm, pts[i].name, 10); nm[10] = 0;
    int tw = strlen(nm) * 6;
    Rect r = { sx + 8, sy - 4, sx + 8 + tw + 2, sy + 5 };
    if (r.x1 > x0 + w) r = { sx - 9 - tw - 2, sy - 4, sx - 7, sy + 5 };
    if (r.y0 < y0 || r.y1 > y0 + h || r.x0 < x0) return;
    if (!selected) { for (int k = 0; k < nl; k++) if (overlaps(r, labels[k])) return; }
    if (nl < 64) labels[nl++] = r;
    g.fillRect(r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0, WHITE);
    g.setFont(nullptr); g.setTextColor(BLACK); g.setTextSize(1);
    g.setCursor(r.x0 + 1, r.y0 + 1); g.print(nm);
  };
  for (int i = 0; i < n; i++) if (i != sel) plot(i, false);
  if (sel >= 0 && sel < n) plot(sel, true);

  // me
  if (have_me) {
    double px, py; mxProject(mylat, mylon, z, px, py);
    int sx = x0 + (int)lround(px - left), sy = y0 + (int)lround(py - top);
    if (sx >= x0 && sx < x0 + w && sy >= y0 && sy < y0 + h) {
      g.fillCircle(sx, sy, 7, WHITE); g.drawCircle(sx, sy, 6, BLACK); g.fillCircle(sx, sy, 3, BLACK);
      g.drawFastHLine(sx - 10, sy, 4, BLACK); g.drawFastHLine(sx + 7, sy, 4, BLACK);
      g.drawFastVLine(sx, sy - 10, 4, BLACK); g.drawFastVLine(sx, sy + 7, 4, BLACK);
    }
  }

  // scale bar (bottom left): metric + imperial
  double mpp = metersPerPixel(clat, z);
  static const double nice[] = { 10, 20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000, 50000, 100000, 200000, 500000 };
  double m = nice[0];
  for (double v : nice) if (v / mpp <= 70) m = v;
  int bl = (int)lround(m / mpp);
  char sl[28];
  if (m >= 1000) snprintf(sl, sizeof(sl), "%g km/%.1f mi", m / 1000, m / 1609.344);
  else snprintf(sl, sizeof(sl), "%g m/%g ft", m, round(m * 3.28084 / 10) * 10);
  int bx = x0 + 4, by = y0 + h - 6, tw = strlen(sl) * 6;
  g.fillRect(bx - 2, by - 12, (bl > tw ? bl : tw) + 5, 17, WHITE);
  g.fillRect(bx, by, bl, 3, BLACK);
  g.drawFastVLine(bx, by - 3, 6, BLACK); g.drawFastVLine(bx + bl - 1, by - 3, 6, BLACK);
  g.setFont(nullptr); g.setTextColor(BLACK); g.setTextSize(1);
  g.setCursor(bx, by - 11); g.print(sl);

  // attribution (required by the OpenStreetMap licence)
  if (_tiles_drawn) {
    const char* at = "(c) OpenStreetMap";
    int aw = strlen(at) * 6;
    g.fillRect(x0 + w - aw - 3, y0 + h - 10, aw + 3, 10, WHITE);
    g.setCursor(x0 + w - aw - 1, y0 + h - 9); g.print(at);
  }
}
