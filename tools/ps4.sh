#!/bin/sh
# Пульт разработчика: логи, скриншоты, установка, управление (нужны FTP GoldHEN и «Режим отладки» в приложении).
# Использование: PS4_IP=192.168.1.50 ps4.sh <команда> [аргументы]  (или адрес в файле tools/.ps4ip)
set -e
HOST=${PS4_IP:-$(cat "$(dirname "$0")/.ps4ip" 2>/dev/null)}
[ -n "$HOST" ] || { echo "укажите адрес консоли: PS4_IP=… или файл tools/.ps4ip"; exit 1; }
export HOST
APP="$(cd "$(dirname "$0")/../app" && pwd)"

ftp_get() {  # $1 — путь на консоли, $2 — локальный файл
  python3 - "$1" "$2" <<'EOF'
import os, sys, ftplib
p, out = sys.argv[1], sys.argv[2]
f = ftplib.FTP(); f.connect(os.environ["HOST"], 2121, timeout=20); f.login(); f.voidcmd("TYPE I")
c = f.transfercmd("RETR " + p)
data = b""
while True:
    k = c.recv(65536)
    if not k: break
    data += k
c.close(); f.voidresp(); f.quit()
open(out, "wb").write(data)
EOF
}

ftp_put() {
  python3 - "$1" "$2" <<'EOF'
import os, sys, ftplib
f = ftplib.FTP(); f.connect(os.environ["HOST"], 2121, timeout=20); f.login(); f.voidcmd("TYPE I")
with open(sys.argv[1], "rb") as fh: f.storbinary("STOR " + sys.argv[2], fh)
f.quit()
EOF
}

case "$1" in
  log)     rm -f /tmp/ps4log; ftp_get /data/ps4hub/log.txt /tmp/ps4log || { echo "лога нет"; exit 0; }; tail -100 /tmp/ps4log ;;
  crash)   ftp_get /data/ps4hub/crash.txt /tmp/ps4crash; cat /tmp/ps4crash ;;
  shot)    curl -s -X POST "http://$HOST:8787/shot" >/dev/null; sleep 1
           python3 - <<'EOF'
import ftplib, os
f = ftplib.FTP(); f.connect(os.environ["HOST"], 2121, timeout=20); f.login()
names = []
f.retrlines("LIST /data/ps4hub", lambda l: names.append(l.split()[-1]))
shots = sorted([n for n in names if n.startswith("shot_")], key=lambda n: int(n[5:].split(".")[0]))  # по номеру, не по алфавиту
if not shots: print("нет скриншотов"); raise SystemExit
src = "/data/ps4hub/" + shots[-1]
f.voidcmd("TYPE I"); c = f.transfercmd("RETR " + src); d = b""
while True:
    k = c.recv(65536)
    if not k: break
    d += k
c.close(); f.voidresp()
for n in shots: f.delete("/data/ps4hub/" + n)  # старые снимки не копим
f.quit()
open("/tmp/ps4shot.bmp", "wb").write(d)
print("/tmp/ps4shot.bmp")
EOF
           python3 - <<'EOF'
import struct, zlib
d = open("/tmp/ps4shot.bmp", "rb").read()
off = struct.unpack("<I", d[10:14])[0]; w = struct.unpack("<i", d[18:22])[0]; h = struct.unpack("<i", d[22:26])[0]
rows = []
for y in range(h - 1, -1, -1):
    row = d[off + y * w * 4: off + y * w * 4 + w * 4]; out = bytearray([0])
    for x in range(w):
        b, g, r, a = row[x*4:x*4+4]; out += bytes((r, g, b))
    rows.append(bytes(out))
def ch(t, dd):
    c = struct.pack(">I", len(dd)) + t + dd
    return c + struct.pack(">I", zlib.crc32(t + dd) & 0xFFFFFFFF)
open("/tmp/ps4shot.png", "wb").write(b"\x89PNG\r\n\x1a\n" + ch(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + ch(b"IDAT", zlib.compress(b"".join(rows), 6)) + ch(b"IEND", b""))
print("/tmp/ps4shot.png")
EOF
           ;;
  key)     curl -s -X POST "http://$HOST:8787/key?k=$2" ;;
  search)  curl -s -X POST "http://$HOST:8787/search?q=$2" ;;
  install) ftp_put "$2" /data/pkg/upload.pkg; echo "залито, ставь через Debug Settings -> /data/pkg/upload.pkg" ;;
  deploy)  cd "$APP" && ./build.sh >/dev/null && \
           ftp_put "build/IV0000-BREW00201_00-PS4HUB0000000000.pkg" /data/pkg/ps4hub.pkg && echo "залито" ;;
  *)       echo "log | crash | shot | key <up|down|ok|back|refresh|prev|next> | install <pkg> | build | deploy" ;;
esac
