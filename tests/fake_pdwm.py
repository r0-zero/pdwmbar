#!/usr/bin/env python3
"""A stand-in for pdwm's IPC socket, for tests that have no real pdwm.

It answers list_monitors and list_clients from a small fixed state, applies
view, toggleview, setlayout, cyclelayout and shiftview to that state, sends
"monitor" events to subscribers, and logs every request line to LOG.

usage: fake_pdwm.py SOCKET LOG [WIDTH HEIGHT]
Send SIGUSR1 to make window 0x300001 urgent on tag 4 (an event test).
"""
import json
import os
import selectors
import signal
import socket
import sys

path, log = sys.argv[1], sys.argv[2]
width = int(sys.argv[3]) if len(sys.argv) > 3 else 1280
height = int(sys.argv[4]) if len(sys.argv) > 4 else 720

LAYOUTS = ["[]=", "TTT", "[M]", "|M|", "><>"]
mon = {"num": 0, "x": 0, "y": 0, "w": width, "h": height, "tags": 1, "occupied": 0b101,
       "urgent": 0, "selected": True, "showbar": True, "focused": 0x300001,
       "layout": LAYOUTS[0]}
clients = [
    {"window": 0x300001, "class": "St", "instance": "st", "title": "st: ~/.local/src/PHYX",
     "tags": 1, "monitor": 0, "floating": False, "focused": True, "visible": True,
     "hidden": False, "fullscreen": False, "sticky": False, "urgent": False, "pid": 1},
    {"window": 0x300002, "class": "firefox", "instance": "Navigator", "title": "Firefox",
     "tags": 4, "monitor": 0, "floating": False, "focused": False, "visible": False,
     "hidden": False, "fullscreen": False, "sticky": False, "urgent": False, "pid": 2},
]
subs = []
sel = selectors.DefaultSelector()
logf = open(log, "a", buffering=1)


def send(conn, obj):
    try:
        conn.sendall((json.dumps(obj) + "\n").encode())
    except OSError:
        pass


def broadcast_monitor():
    for s in list(subs):
        send(s, {"event": "monitor", "monitor": dict(mon)})


def handle(conn, line):
    logf.write(line + "\n")
    try:
        req = json.loads(line)
    except ValueError:
        send(conn, {"ok": False, "error": "bad json"})
        return
    cmd = req.get("cmd")
    if cmd == "ping":
        send(conn, {"ok": True, "version": "pdwm-fake", "ipc": 1})
    elif cmd == "list_monitors":
        send(conn, {"ok": True, "ntags": 10, "tagnames": [str(i) for i in range(1, 10)],
                    "layouts": LAYOUTS, "monitors": [dict(mon)]})
    elif cmd == "list_clients":
        send(conn, {"ok": True, "clients": clients})
    elif cmd == "subscribe":
        subs.append(conn)
        send(conn, {"ok": True})
    elif cmd in ("view", "toggleview"):
        mask = 1 << (int(req.get("tag", 1)) - 1)
        mon["tags"] = mask if cmd == "view" else (mon["tags"] ^ mask) or mon["tags"]
        send(conn, {"ok": True, "monitor": 0, "tags": mon["tags"]})
        broadcast_monitor()
    elif cmd == "setlayout":
        mon["layout"] = LAYOUTS[int(req["layout"])]
        send(conn, {"ok": True, "layout": mon["layout"]})
        broadcast_monitor()
    elif cmd == "cyclelayout":
        i = (LAYOUTS.index(mon["layout"]) + (1 if req.get("step", 1) > 0 else -1)) % len(LAYOUTS)
        mon["layout"] = LAYOUTS[i]
        send(conn, {"ok": True, "tags": mon["tags"], "layout": mon["layout"]})
        broadcast_monitor()
    elif cmd == "shiftview":
        t = mon["tags"]
        mon["tags"] = ((t << 1) | (t >> 8)) & 0x1ff if req.get("step", 1) > 0 else \
            ((t >> 1) | (t << 8)) & 0x1ff
        send(conn, {"ok": True, "tags": mon["tags"], "layout": mon["layout"]})
        broadcast_monitor()
    else:
        send(conn, {"ok": True})


def on_usr1(*_):
    mon["urgent"] = 0b1000
    mon["occupied"] |= 0b1000
    broadcast_monitor()


signal.signal(signal.SIGUSR1, on_usr1)

if os.path.exists(path):
    os.unlink(path)
srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
srv.bind(path)
srv.listen(16)
sel.register(srv, selectors.EVENT_READ)
bufs = {}
while True:
    for key, _ in sel.select():
        s = key.fileobj
        if s is srv:
            c, _ = srv.accept()
            bufs[c] = b""
            sel.register(c, selectors.EVENT_READ)
            continue
        try:
            data = s.recv(4096)
        except OSError:
            data = b""
        if not data:
            sel.unregister(s)
            if s in subs:
                subs.remove(s)
            bufs.pop(s, None)
            s.close()
            continue
        bufs[s] += data
        while b"\n" in bufs[s]:
            line, bufs[s] = bufs[s].split(b"\n", 1)
            handle(s, line.decode())
