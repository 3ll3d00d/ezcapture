# A stand-in for DisplayCAL's Resolve pattern server, for testing the filter's Resolve client without DisplayCAL.
#
# It behaves like DisplayCAL (docs/pattern-generator-plan.md A.5): it listens, sends 50% grey once connected, steps
# through a few patches, sends full field black and holds the connection open until Ctrl+C.
#
#   python tools/fake_resolve.py [--port 20002] [--ls] [--video] [--delay 1.0]
#
# --ls sends the 8-bit LS shape instead of the 10-bit CM shape, --video encodes video levels (pair it with
# pattern_range = limited).
import argparse
import socket
import struct
import time

p = argparse.ArgumentParser()
p.add_argument("--port", type=int, default=20002)
p.add_argument("--ls", action="store_true")
p.add_argument("--video", action="store_true")
p.add_argument("--delay", type=float, default=1.0)
a = p.parse_args()
bits = 8 if a.ls else 10


def enc(v):
    if a.video:
        s = 1 << (bits - 8)
        return round(16 * s + v * 219 * s)
    return round(v * ((1 << bits) - 1))


def msg(rgb, bg=(0, 0, 0), x=0.45, y=0.45, w=0.1, h=0.1778):
    c = [enc(v) for v in rgb]
    b = [enc(v) for v in bg]
    if a.ls:
        xml = ('<?xml version="1.0" encoding="UTF-8" ?><calibration><shapes><rectangle>'
               f'<color red="{c[0]:d}" green="{c[1]:d}" blue="{c[2]:d}" />'
               f'<geometry x="{x:.4f}" y="{y:.4f}" cx="{w:.4f}" cy="{h:.4f}" />'
               '</rectangle></shapes></calibration>')
    else:
        xml = ('<?xml version="1.0" encoding="utf-8"?><calibration>'
               f'<color red="{c[0]:d}" green="{c[1]:d}" blue="{c[2]:d}" bits="{bits:d}"/>'
               f'<background red="{b[0]:d}" green="{b[1]:d}" blue="{b[2]:d}" bits="{bits:d}"/>'
               f'<geometry x="{x:.4f}" y="{y:.4f}" cx="{w:.4f}" cy="{h:.4f}"/></calibration>')
    data = xml.encode("utf-8")
    return struct.pack(">I", len(data)) + data


srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
srv.bind(("", a.port))
srv.listen(1)
print(f"waiting for connection on :{a.port}")
conn, addr = srv.accept()
print("connected", addr)
conn.sendall(msg((0.5,) * 3, (0.5,) * 3, 0, 0, 1, 1))  # first patch after connect
time.sleep(3)  # DisplayCAL starting Argyll
patches = [(1, 1, 1), (0, 0, 0), (1, 0, 0), (0, 1, 0), (0, 0, 1), (0.5, 0.5, 0.5)]
for rgb in patches:
    conn.sendall(msg(rgb, (0.22,) * 3))
    print("sent", rgb)
    time.sleep(a.delay)
conn.sendall(msg((0, 0, 0), (0, 0, 0), 0, 0, 1, 1))  # end of run: black, stay connected
print("run finished, connection held open (Ctrl+C to close)")
try:
    while True:
        time.sleep(1)
except KeyboardInterrupt:
    conn.close()
    srv.close()
