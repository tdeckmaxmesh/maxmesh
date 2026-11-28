"""
sd_upload.py - copy a folder to the T-Deck MAX's microSD card over USB (maxmesh test console).

  python sd_upload.py mapout/maps /maps          # local folder -> card folder
  python sd_upload.py mapout/maps /maps --skip-existing-list done.txt

Each file: "!sdput <len> <path>" -> READY, data in 1024-byte chunks (each acknowledged with K), then the
device answers "OK <crc32>", which is checked; a failed file is retried. A pulled card reader is faster
for big maps; this needs nothing but the USB cable.
"""
import argparse, os, sys, time, zlib
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import maxctl as m


def line_until(s, ok, timeout=10):
    """read lines (pyserial keeps the rest of a burst buffered) until ok(line) or ERR..."""
    t0 = time.time()
    while time.time() - t0 < timeout:
        l = s.readline().decode(errors="replace").strip()
        if not l: continue
        if ok(l) or l.startswith("ERR"): return l
    return None


def put(s, data, path):
    s.reset_input_buffer()
    m.send(s, f"!sdput {len(data)} {path}")
    r = line_until(s, lambda l: l == "READY")
    if r != "READY":
        return False, r or "no answer"
    for i in range(0, len(data), 1024):
        s.write(data[i:i + 1024])
        r = line_until(s, lambda l: l == "K")
        if r != "K":
            return False, r or "no ack"
    r = line_until(s, lambda l: l.startswith("OK "))
    if not r or not r.startswith("OK"):
        return False, r or "no result"
    want = zlib.crc32(data) & 0xFFFFFFFF
    got = int(r.split()[1], 16)
    if got != want:
        return False, f"crc mismatch {got:08x} != {want:08x}"
    return True, r


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("src")
    ap.add_argument("dst")
    ap.add_argument("--done", default=None, help="file listing already-uploaded paths (resume)")
    a = ap.parse_args()
    files = []
    for root, _, names in os.walk(a.src):
        for nm in names:
            lp = os.path.join(root, nm)
            rel = os.path.relpath(lp, a.src).replace("\\", "/")
            files.append((lp, a.dst.rstrip("/") + "/" + rel))
    done = set()
    if a.done and os.path.exists(a.done):
        done = set(open(a.done).read().split())
    todo = [f for f in files if f[1] not in done]
    total = sum(os.path.getsize(lp) for lp, _ in todo)
    print(f"{len(todo)} files, {total // 1024} KB to upload ({len(files) - len(todo)} already done)")
    s = m.open_port()
    s.timeout = 0.5
    t0 = time.time(); sent = 0
    log = open(a.done, "a") if a.done else None
    for k, (lp, rp) in enumerate(todo):
        data = open(lp, "rb").read()
        for attempt in range(3):
            ok, msg = put(s, data, rp)
            if ok: break
            print(f"  retry {rp}: {msg}")
            time.sleep(1)
        else:
            sys.exit(f"failed: {rp}")
        sent += len(data)
        if log: log.write(rp + "\n"); log.flush()
        if k % 50 == 0 or k == len(todo) - 1:
            el = time.time() - t0
            rate = sent / el / 1024 if el else 0
            eta = (total - sent) / 1024 / rate if rate else 0
            print(f"  {k + 1}/{len(todo)}  {sent // 1024} KB  {rate:.0f} KB/s  ~{eta / 60:.1f} min left", flush=True)
    print(f"done in {(time.time() - t0) / 60:.1f} min")


if __name__ == "__main__":
    main()
