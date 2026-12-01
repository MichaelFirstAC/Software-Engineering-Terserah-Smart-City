"""
Smart City dashboard - reads both Arduino boards and shows live status.

  Node 1 (streetlight_parking.ino) sends  SL,...  and  PK,...  lines
  Node 2 (traffic.ino)             sends  TR,...  lines
The dashboard does not care which port is which: it reads every port you give it
and sorts the lines by their tag.

Usage:  python -m pip install pyserial
        python dashboard.py COM3 COM8                     (Windows, two boards)
        python dashboard.py /dev/ttyACM0 /dev/ttyACM1     (Linux/Mac)
        python dashboard.py COM3                          (still works with one board)
Every line is also logged to smartcity_log.csv (timestamp, port, raw line).
"""
import csv
import queue
import sys
import threading
import time
import tkinter as tk

import serial

PORTS = sys.argv[1:] or ["COM3", "COM8"]
BAUD = 9600
STALE_S = 3.0          # a node with no line for this long is shown as "no data"

lines = queue.Queue()
log_lock = threading.Lock()


def reader(port):
    while True:
        try:
            with serial.Serial(port, BAUD, timeout=1) as ser:
                lines.put((time.time(), port, "LINK,up"))
                time.sleep(2)  # an Uno resets when its port opens
                while True:
                    raw = ser.readline().decode(errors="ignore").strip()
                    if raw:
                        now = time.time()
                        with log_lock, open("smartcity_log.csv", "a", newline="") as f:
                            csv.writer(f).writerow([now, port, raw])
                        lines.put((now, port, raw))
        except serial.SerialException:
            lines.put((time.time(), port, "LINK,down"))
            time.sleep(2)  # auto-reconnect; the board's 1 s heartbeat resyncs the state


def parse(raw):
    parts = raw.split(",")
    tag, kv = parts[0], {}
    for p in parts[1:]:
        if "=" in p:
            k, v = p.split("=", 1)
            kv[k] = v
    return tag, kv


# ---------------- window ----------------
root = tk.Tk()
root.title("Smart City Dashboard - B5BC8 Terserah")
root.configure(padx=18, pady=14)
H = ("Segoe UI", 11, "bold")
M = ("Consolas", 12)
S = ("Segoe UI", 9)

v = {k: tk.StringVar(value="-") for k in
     ("sl", "pk", "tr", "n1", "n2", "links")}


def block(title, key, sub_key=None):
    tk.Label(root, text=title, font=H).pack(anchor="w")
    tk.Label(root, textvariable=v[key], font=M).pack(anchor="w")
    if sub_key:
        tk.Label(root, textvariable=v[sub_key], font=S, fg="#5a6772").pack(anchor="w")
    tk.Frame(root, height=8).pack()


block("Streetlight", "sl")
block("Parking", "pk", "n1")
block("Traffic light", "tr", "n2")
tk.Label(root, text="Boards", font=H).pack(anchor="w")
tk.Label(root, textvariable=v["links"], font=M, justify="left").pack(anchor="w")

last = {"node1": None, "node2": None}     # time of last data line from each node
node_port = {"node1": "?", "node2": "?"}  # which port each node turned out to be on
link = {p: "connecting" for p in PORTS}


def age(t):
    if t is None:
        return "waiting for data"
    a = time.time() - t
    return f"no data for {a:.0f} s" if a > STALE_S else f"updated {a:.1f} s ago"


def poll():
    try:
        while True:
            t, port, raw = lines.get_nowait()
            tag, kv = parse(raw)
            if tag == "LINK":
                link[port] = "connected" if raw.endswith("up") else "disconnected - retrying"
            elif tag == "SL":
                v["sl"].set(f"LDR {kv.get('ldr')}  dark={kv.get('dark')}  "
                            f"light={'ON' if kv.get('led') == '1' else 'OFF'}"
                            f"{'  PIR FAULT' if kv.get('fault') == '1' else ''}")
                last["node1"], node_port["node1"] = t, port
            elif tag == "PK":
                v["pk"].set(f"{kv.get('state')}  (dist {kv.get('dist')} cm)")
                last["node1"], node_port["node1"] = t, port
            elif tag == "TR":
                v["tr"].set(f"{kv.get('phase')}  score A={kv.get('a')} B={kv.get('b')}"
                            f"{'  (extended)' if kv.get('ext') == '1' else ''}")
                last["node2"], node_port["node2"] = t, port
    except queue.Empty:
        pass
    v["n1"].set(f"Node 1 (streetlight + parking) on {node_port['node1']}: {age(last['node1'])}")
    v["n2"].set(f"Node 2 (traffic) on {node_port['node2']}: {age(last['node2'])}")
    v["links"].set("\n".join(f"{p}: {link[p]}" for p in PORTS))
    root.after(100, poll)


for p in PORTS:
    threading.Thread(target=reader, args=(p,), daemon=True).start()
poll()
root.mainloop()
