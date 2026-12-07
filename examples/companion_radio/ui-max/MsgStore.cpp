#include "MsgStore.h"
#include <esp_heap_caps.h>

#define MSG_DIR     "/mx_m"
#define META_FILE   "/mx_m/meta"
#define LEGACY_FILE "/mx_msgs"            // single-file layout (400 messages) of maxmesh <= 1.4.1
#define LEGACY_TMP  "/mx_msgs.tmp"
#define MSG_MAGIC   0x4D584D31            // "MXM1" (legacy file)
#define META_MAGIC  0x4D584D32            // "MXM2"

struct FileHeader { uint32_t magic; uint16_t rec_size; uint16_t count; };
struct Meta { uint32_t magic; uint16_t rec_size; uint16_t seg; uint32_t size; int32_t head; int32_t count; uint32_t lost_unread; };

static void segPath(int s, char* out) { sprintf(out, MSG_DIR "/s%02d", s); }

// write a file completely to a temp copy, then swap it in (a reset mid-save keeps the old copy)
static bool writeSafe(fs::FS& fs, const char* path, const uint8_t* a, size_t na, const uint8_t* b = nullptr, size_t nb = 0) {
  char tmp[40]; snprintf(tmp, sizeof(tmp), "%s.tmp", path);
  File f = fs.open(tmp, "w", true);
  if (!f) return false;
  size_t w = f.write(a, na);
  if (b && nb) w += f.write(b, nb);
  f.close();
  if (w != na + nb) { fs.remove(tmp); return false; }
  if (!fs.rename(tmp, path)) { fs.remove(path); fs.rename(tmp, path); }
  return true;
}

bool MsgStore::begin(fs::FS& fs) {
  _fs = &fs;
  _msgs = (StoredMsg*) heap_caps_calloc(MSG_STORE_SIZE, sizeof(StoredMsg), MALLOC_CAP_SPIRAM);
  if (!_msgs) return false;
  _count = 0; _head = 0;
  if (!loadSegments() && loadLegacy()) {        // first start after updating: move the old file over
    markAll(true);
    saveIfNeeded(true);
    if (fs.exists(META_FILE)) { fs.remove(LEGACY_FILE); fs.remove(LEGACY_TMP); }
  }
  for (int i = 0; i < _count; i++) {
    StoredMsg* m = at(i);
    m->text[MSG_TEXT_MAX - 1] = 0;
    m->author[MSG_AUTHOR_MAX - 1] = 0;
    if (m->status == MS_SENDING) m->status = MS_FAILED;   // reboot interrupted it
  }
  return true;
}

bool MsgStore::loadSegments() {
  File f = _fs->open(META_FILE, "r");
  if (!f) return false;
  Meta mt; bool ok = f.read((uint8_t*)&mt, sizeof(mt)) == sizeof(mt); f.close();
  if (!ok || mt.magic != META_MAGIC || mt.rec_size != sizeof(StoredMsg) || mt.seg != MSG_SEG || mt.size != MSG_STORE_SIZE ||
      mt.head < 0 || mt.head >= MSG_STORE_SIZE || mt.count < 0 || mt.count > MSG_STORE_SIZE) return false;
  for (int s = 0; s < MSG_NSEG; s++) {
    char p[24]; segPath(s, p);
    File g = _fs->open(p, "r");
    if (!g) continue;                              // segment never written: stays empty
    g.read((uint8_t*)&_msgs[s * MSG_SEG], MSG_SEG * sizeof(StoredMsg));
    g.close();
  }
  _head = mt.head; _count = mt.count; _lost_unread = mt.lost_unread;
  return true;
}

bool MsgStore::loadLegacy() {
  if (!_fs->exists(LEGACY_FILE) && _fs->exists(LEGACY_TMP)) _fs->rename(LEGACY_TMP, LEGACY_FILE);
  File f = _fs->open(LEGACY_FILE, "r");
  if (!f) return false;
  FileHeader h;
  if (f.read((uint8_t*)&h, sizeof(h)) == sizeof(h) && h.magic == MSG_MAGIC && h.rec_size == sizeof(StoredMsg)) {
    int n = min((int)h.count, MSG_STORE_SIZE);
    for (int i = 0; i < n; i++) {
      if (f.read((uint8_t*)&_msgs[i], sizeof(StoredMsg)) != sizeof(StoredMsg)) break;
      _count++;
    }
  }
  f.close();
  return _count > 0;
}

void MsgStore::touchSlot(int phys) {
  if (!_seg_dirty && !_meta_dirty) _dirty_since = millis();
  _seg_dirty |= 1ULL << (phys / MSG_SEG);
}

void MsgStore::markAll(bool segments) {
  if (!_seg_dirty && !_meta_dirty) _dirty_since = millis();
  _meta_dirty = true;
  if (segments) _seg_dirty = (MSG_NSEG >= 64) ? ~0ULL : ((1ULL << MSG_NSEG) - 1);
}

StoredMsg* MsgStore::add() {
  int idx;
  if (_count < MSG_STORE_SIZE) {
    idx = (_head + _count) % MSG_STORE_SIZE;
    _count++;
  } else {
    idx = _head;                    // overwrite oldest
    if (_msgs[idx].flags & MF_UNREAD) _lost_unread++;
    _head = (_head + 1) % MSG_STORE_SIZE;
  }
  memset(&_msgs[idx], 0, sizeof(StoredMsg));
  touchSlot(idx);
  _meta_dirty = true;
  return &_msgs[idx];
}

void MsgStore::markDirty(StoredMsg* m) {
  if (m >= _msgs && m < _msgs + MSG_STORE_SIZE) touchSlot(m - _msgs);
}

void MsgStore::markRead(const ConvKey& k) {
  for (int i = 0; i < _count; i++) {
    StoredMsg* m = at(i);
    if ((m->flags & MF_UNREAD) && m->conv == k) { m->flags &= ~MF_UNREAD; touchSlot(m - _msgs); }
  }
}

int MsgStore::unreadFor(const ConvKey& k) {
  int n = 0;
  for (int i = 0; i < _count; i++) {
    StoredMsg* m = at(i);
    if ((m->flags & MF_UNREAD) && m->conv == k) n++;
  }
  return n;
}

int MsgStore::totalUnread() {
  int n = _lost_unread;
  for (int i = 0; i < _count; i++) if (at(i)->flags & MF_UNREAD) n++;
  return n;
}

void MsgStore::eraseConv(const ConvKey& k) {
  // compact in place, keeping order
  int w = 0;
  for (int r = 0; r < _count; r++) {
    StoredMsg* src = at(r);
    if (src->conv == k) continue;
    StoredMsg* dst = &_msgs[(_head + w) % MSG_STORE_SIZE];
    if (dst != src) *dst = *src;
    w++;
  }
  _count = w;
  markAll(true);
}

StoredMsg* MsgStore::findByAck(uint32_t ack) {
  if (ack == 0) return nullptr;
  for (int i = _count - 1; i >= 0; i--) {
    StoredMsg* m = at(i);
    if ((m->flags & MF_OUT) && m->ack == ack) return m;
  }
  return nullptr;
}

void MsgStore::saveIfNeeded(bool force) {
  if ((!_seg_dirty && !_meta_dirty) || !_fs) return;
  if (!force && millis() - _dirty_since < 45000) return;   // batch writes
  _fs->mkdir(MSG_DIR);
  for (int s = 0; s < MSG_NSEG; s++) {
    if (!(_seg_dirty & (1ULL << s))) continue;
    char p[24]; segPath(s, p);
    if (!writeSafe(*_fs, p, (const uint8_t*)&_msgs[s * MSG_SEG], MSG_SEG * sizeof(StoredMsg))) return;   // retry next time
    _seg_dirty &= ~(1ULL << s);
  }
  Meta mt = { META_MAGIC, (uint16_t)sizeof(StoredMsg), MSG_SEG, MSG_STORE_SIZE, _head, _count, _lost_unread };
  if (!writeSafe(*_fs, META_FILE, (const uint8_t*)&mt, sizeof(mt))) return;
  _meta_dirty = false;
}
