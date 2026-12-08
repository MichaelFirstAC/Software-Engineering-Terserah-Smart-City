"""
Smart City dashboard - reads both Arduino boards and shows every live value.

  Node 1 (streetlight_parking.ino) sends  SL,...  and  PK,...  lines
  Node 2 (traffic.ino)             sends  TR,...  lines
The dashboard does not care which port is which: it reads every port you give it
and sorts the lines by their tag.

Usage:  python -m pip install pyserial
        python dashboard.py COM3 COM7                     (Windows, two boards)
        python dashboard.py /dev/ttyACM0 /dev/ttyACM1     (Linux/Mac)
        python dashboard.py COM3                          (still works with one board)
Every line is also logged to smartcity_log.csv (timestamp, port, raw line).

Shown live:
  Streetlight: LDR reading (real or fake), dark thresholds, dark yes/no, PIR now,
               PIR warm-up left, lamp ON/OFF, lamp hold time left, stuck-PIR fault
  Parking:     distance, FREE/OCCUPIED, confirm count, thresholds
  Traffic:     both signal heads, current step, time left in the step, green length,
               extension, occupancy score A/B, distance under each sensor
Countdowns tick down smoothly between updates from the boards.

Debug controls (Streetlight): Dark / Light / Real LDR buttons and a slider send
DARK, LIGHT, AUTO or L=<value> to Node 1. "Clear PIR fault" sends CLR.
Replies show under the buttons.
"""
import csv
import queue
import sys
import threading
import time
import tkinter as tk

import serial

PORTS = sys.argv[1:] or ["COM3", "COM7"]
BAUD = 9600
STALE_S = 3.0          # a node with no line for this long is shown as "no data"

lines = queue.Queue()
log_lock = threading.Lock()
open_ports = {}        # port -> open serial.Serial, used to send commands


def reader(port):
    while True:
        try:
            with serial.Serial(port, BAUD, timeout=1) as ser:
                open_ports[port] = ser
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
            open_ports.pop(port, None)
            lines.put((time.time(), port, "LINK,down"))
            time.sleep(2)  # auto-reconnect; the board's 1 s heartbeat resyncs the state


def parse(raw):
    parts = raw.split(",")
    tag, kv = parts[0], {}
    for p in parts[1:]:
        if "=" in p:
            k, val = p.split("=", 1)
            kv[k] = val
    return tag, kv


def num(kv, key, default=None):
    try:
        return int(kv.get(key))
    except (TypeError, ValueError):
        return default


# ---------------- state kept by the dashboard ----------------
SL, PK, TR = {}, {}, {}                     # latest key/values of each line type
got = {"SL": None, "PK": None, "TR": None}  # time each line type last arrived
last = {"node1": None, "node2": None}
node_port = {"node1": "?", "node2": "?"}
link = {p: "connecting" for p in PORTS}


def countdown(kv, key, t):
    """Milliseconds left, ticked down from the moment the line arrived."""
    ms = num(kv, key)
    if ms is None or t is None:
        return None
    return max(0, ms - (time.time() - t) * 1000)


def fnum(kv, key, default=None):
    """Decimal value (traffic distances and detect ranges are sent with decimals)."""
    try:
        return float(kv.get(key))
    except (TypeError, ValueError):
        return default


def secs(ms):
    return "-" if ms is None else f"{ms / 1000:.1f} s"


# ---------------- window ----------------
root = tk.Tk()
root.title("Smart City Dashboard - B5BC8 Terserah")
root.configure(padx=16, pady=12)
H = ("Segoe UI", 12, "bold")
K = ("Segoe UI", 10)
M = ("Consolas", 11)
S = ("Segoe UI", 9)
GOOD, WARN, BAD, MUTED = "#1a8a4a", "#a96a00", "#c2332b", "#5a6772"


def section(title, row, col):
    f = tk.LabelFrame(root, text=title, font=H, padx=10, pady=6)
    f.grid(row=row, column=col, sticky="nsew", padx=6, pady=6)
    return f


def field(frame, r, label):
    tk.Label(frame, text=label, font=K, fg=MUTED).grid(row=r, column=0, sticky="w", padx=(0, 12))
    var = tk.StringVar(value="-")
    lab = tk.Label(frame, textvariable=var, font=M, anchor="w")
    lab.grid(row=r, column=1, sticky="w")
    return var, lab


# Streetlight
fs = section("Streetlight  (Uno #1)", 0, 0)
f_ldr, _ = field(fs, 0, "LDR reading")
f_thr, _ = field(fs, 1, "Dark below / light above")
f_dark, _ = field(fs, 2, "Dark?")
f_pir, _ = field(fs, 3, "PIR motion now")
f_warm, l_warm = field(fs, 4, "PIR warm-up left")
f_lamp, l_lamp = field(fs, 5, "Lamp")
f_hold, _ = field(fs, 6, "Lamp stays on for")
f_fault, l_fault = field(fs, 7, "PIR fault")

dbg = tk.Frame(fs)
dbg.grid(row=8, column=0, columnspan=2, sticky="w", pady=(8, 0))
reply = tk.StringVar(value="")    # replies from node 1 (streetlight / parking)
reply2 = tk.StringVar(value="")   # replies from node 2 (traffic)
det_synced = False                # slider copied from the board once


def send_node(node, cmd):
    """Send one command line to node1 (streetlight_parking.ino) or node2 (traffic.ino)."""
    port = node_port[node]
    out = reply if node == "node1" else reply2
    ser = open_ports.get(port)
    if ser is None:
        tags = "SL/PK" if node == "node1" else "TR"
        out.set(f"{'Node 1' if node == 'node1' else 'Node 2'} not found yet - wait for its {tags} lines")
        return
    try:
        ser.write((cmd + "\n").encode())
        out.set(f"sent {cmd} to {port}")
    except serial.SerialException as e:
        out.set(f"could not send: {e}")


def send_node1(cmd):
    send_node("node1", cmd)


def send_node2(cmd):
    send_node("node2", cmd)


tk.Label(dbg, text="Debug LDR:", font=S).pack(side="left")
tk.Button(dbg, text="Dark", command=lambda: send_node1("DARK")).pack(side="left", padx=2)
tk.Button(dbg, text="Light", command=lambda: send_node1("LIGHT")).pack(side="left", padx=2)
tk.Button(dbg, text="Real LDR", command=lambda: send_node1("AUTO")).pack(side="left", padx=2)
ldr_scale = tk.Scale(dbg, from_=0, to=1023, orient="horizontal", length=150)
ldr_scale.set(500)
ldr_scale.pack(side="left", padx=(8, 2))
tk.Button(dbg, text="Set", command=lambda: send_node1(f"L={ldr_scale.get()}")).pack(side="left")
tk.Button(fs, text="Clear PIR fault", command=lambda: send_node1("CLR")).grid(row=10, column=0, sticky="w", pady=(4, 0))
tk.Label(fs, textvariable=reply, font=S, fg=MUTED).grid(row=9, column=0, columnspan=2, sticky="w")

# Parking
fp = section("Parking  (Uno #1)", 1, 0)
p_dist, _ = field(fp, 0, "Distance")
p_state, l_state = field(fp, 1, "Bay")
p_cnt, _ = field(fp, 2, "Confirming change")
p_thr, _ = field(fp, 3, "Occupied below / free from")
pdbg = tk.Frame(fp)
pdbg.grid(row=4, column=0, columnspan=2, sticky="w", pady=(8, 0))
tk.Label(pdbg, text="Debug parking:", font=S).pack(side="left")
tk.Button(pdbg, text="Car", command=lambda: send_node1("CAR")).pack(side="left", padx=2)
tk.Button(pdbg, text="Empty", command=lambda: send_node1("EMPTY")).pack(side="left", padx=2)
tk.Button(pdbg, text="Real sensor", command=lambda: send_node1("PAUTO")).pack(side="left", padx=2)
dist_scale = tk.Scale(pdbg, from_=0, to=50, orient="horizontal", length=120)
dist_scale.set(10)
dist_scale.pack(side="left", padx=(8, 2))
tk.Button(pdbg, text="Set cm", command=lambda: send_node1(f"D={dist_scale.get()}")).pack(side="left")
tk.Label(fp, textvariable=reply, font=S, fg=MUTED).grid(row=5, column=0, columnspan=2, sticky="w")

# Traffic
ft = section("Traffic light  (Uno #2)", 0, 1)
cv = tk.Canvas(ft, width=250, height=120, highlightthickness=0)
cv.grid(row=0, column=0, columnspan=2, sticky="w", pady=(0, 6))
heads = {}
for i, d in enumerate(("A", "B")):
    x = 10 + i * 125
    cv.create_rectangle(x, 8, x + 44, 112, fill="#1d2228", outline="")
    cv.create_text(x + 52, 60, text=d, font=H, anchor="w")
    heads[d] = [cv.create_oval(x + 8, 14 + k * 33, x + 36, 42 + k * 33, fill="#333", outline="") for k in range(3)]
t_phase, _ = field(ft, 1, "Current step")
t_left, _ = field(ft, 2, "Time left in step")
t_green, _ = field(ft, 3, "Green length")
t_ext, l_ext = field(ft, 4, "Extension")
t_score, _ = field(ft, 5, "Occupancy A / B")
t_dist, _ = field(ft, 6, "Distance A / B")
t_det, _ = field(ft, 7, "Car counted when")
tdbg = tk.Frame(ft)
tdbg.grid(row=8, column=0, columnspan=2, sticky="w", pady=(8, 0))
tk.Label(tdbg, text="Car counted up to   A:", font=S).pack(side="left")
det_a = tk.Entry(tdbg, width=7, font=M, justify="right")
det_a.pack(side="left", padx=(4, 2))
tk.Label(tdbg, text="cm    B:", font=S).pack(side="left")
det_b = tk.Entry(tdbg, width=7, font=M, justify="right")
det_b.pack(side="left", padx=(4, 2))
tk.Label(tdbg, text="cm", font=S).pack(side="left")


def set_detect(_event=None):
    """Read both boxes, check them, send RA= / RB= to the traffic board."""
    vals = {}
    for lane, box in (("A", det_a), ("B", det_b)):
        txt = box.get().strip().replace(",", ".")
        try:
            v = float(txt)
        except ValueError:
            reply2.set(f"lane {lane}: '{txt}' is not a number (e.g. 7.95)")
            return
        if not 3 <= v <= 100:
            reply2.set(f"lane {lane}: {v:g} cm is out of range (3 to 100)")
            return
        vals[lane] = v
    send_node2(f"RA={vals['A']:.2f}")
    send_node2(f"RB={vals['B']:.2f}")


tk.Button(tdbg, text="Set", command=set_detect).pack(side="left", padx=(6, 0))
det_a.bind("<Return>", set_detect)
det_b.bind("<Return>", set_detect)
tk.Label(ft, text="Tip: about 2 cm below each lane's empty-road distance. Decimals OK. Saved on the board.",
         font=S, fg=MUTED).grid(row=9, column=0, columnspan=2, sticky="w")
tk.Label(ft, textvariable=reply2, font=S, fg=MUTED).grid(row=10, column=0, columnspan=2, sticky="w")

# Boards
fb = section("Boards", 1, 1)
b_n1, _ = field(fb, 0, "Node 1")
b_n2, _ = field(fb, 1, "Node 2")
b_links = tk.StringVar(value="")
tk.Label(fb, textvariable=b_links, font=M, justify="left").grid(row=2, column=0, columnspan=2, sticky="w", pady=(6, 0))

STEP_TEXT = {
    "A_GREEN": "A green, B red", "A_YELLOW": "A yellow (stopping), B red",
    "B_READY": "A red, B yellow (getting ready)", "B_GREEN": "A red, B green",
    "B_YELLOW": "A red, B yellow (stopping)", "A_READY": "A yellow (getting ready), B red",
}
LAMP_ON = ("#ff3b3b", "#ffc21a", "#36d16a")


def set_heads(phase):
    lit = {"A": {"A_GREEN": 2, "A_YELLOW": 1, "A_READY": 1}.get(phase, 0),
           "B": {"B_GREEN": 2, "B_YELLOW": 1, "B_READY": 1}.get(phase, 0)}
    for d in ("A", "B"):
        on = -1 if phase is None else lit[d]
        for k, oid in enumerate(heads[d]):
            cv.itemconfig(oid, fill=LAMP_ON[k] if k == on else "#333")


def age(t):
    if t is None:
        return "waiting for data"
    a = time.time() - t
    return f"no data for {a:.0f} s" if a > STALE_S else f"updated {a:.1f} s ago"


def dist_text(v):
    if v is None:
        return "-"
    return "no echo" if v < 0 else f"{v:g} cm"


def refresh():
    # streetlight
    if SL:
        fake = " (FAKE)" if SL.get("forced") == "1" else ""
        f_ldr.set(f"{SL.get('ldr', '-')}{fake}")
        f_thr.set(f"{SL.get('ton', '-')} / {SL.get('toff', '-')}")
        dark = SL.get("dark") == "1"
        f_dark.set("yes" if dark else "no")
        f_pir.set("motion" if SL.get("pir") == "1" else "none")
        warm = countdown(SL, "warm", got["SL"])
        f_warm.set(f"{secs(warm)} (PIR ignored)" if warm else "ready")
        l_warm.config(fg=WARN if warm else GOOD)
        on = SL.get("led") == "1"
        f_lamp.set("ON" if on else "OFF")
        l_lamp.config(fg=WARN if on else MUTED)
        hold = countdown(SL, "hold", got["SL"])
        if hold:
            f_hold.set(secs(hold) + ("" if dark else "  (not dark, so lamp stays off)"))
        else:
            f_hold.set("-  (no recent motion)")
        fault = SL.get("fault") == "1"
        f_fault.set("STUCK HIGH - lamp forced off" if fault else "ok")
        l_fault.config(fg=BAD if fault else GOOD)
    # parking
    if PK:
        p_dist.set(dist_text(num(PK, "dist")) + ("  (FAKE)" if PK.get("forced") == "1" else ""))
        occ = PK.get("state") == "OCC"
        p_state.set("OCCUPIED (red)" if occ else "FREE (green)")
        l_state.config(fg=BAD if occ else GOOD)
        cnt, need = num(PK, "cnt", 0), num(PK, "need", 3)
        p_cnt.set(f"{cnt}/{need} readings" if cnt else "-  (stable)")
        p_thr.set(f"{PK.get('occ', '-')} cm / {PK.get('free', '-')} cm")
    # traffic
    if TR:
        ph = TR.get("phase")
        set_heads(ph)
        t_phase.set(STEP_TEXT.get(ph, ph))
        rest = TR.get("rest") == "1"
        ext = TR.get("ext") == "1"
        left = secs(countdown(TR, "left", got["TR"]))
        other = "B" if ph == "A_GREEN" else "A"
        t_left.set(f"until a car waits on {other} (forced switch in {left})" if rest else left)
        t_green.set(secs(num(TR, "green")))
        if rest:
            t_ext.set(f"resting on green - lane {other} is empty")
        else:
            t_ext.set("+5 s given (lane leads by 3+)" if ext else "standard timing")
        l_ext.config(fg=GOOD if (ext or rest) else MUTED)
        t_score.set(f"{TR.get('a', '-')}/10  ·  {TR.get('b', '-')}/10")
        t_dist.set(f"{dist_text(fnum(TR, 'da'))}  ·  {dist_text(fnum(TR, 'db'))}")
        da, db = fnum(TR, "deta"), fnum(TR, "detb")
        t_det.set(f"A: 2 to {da:g} cm  ·  B: 2 to {db:g} cm" if da is not None and db is not None else "-")
        global det_synced
        if not det_synced and da is not None and db is not None:
            for box, v in ((det_a, da), (det_b, db)):   # start the boxes at the board's saved values
                box.delete(0, "end")
                box.insert(0, f"{v:g}")
            det_synced = True
    else:
        set_heads(None)
    # boards
    b_n1.set(f"streetlight + parking on {node_port['node1']}: {age(last['node1'])}")
    b_n2.set(f"traffic on {node_port['node2']}: {age(last['node2'])}")
    b_links.set("\n".join(f"{p}: {link[p]}" for p in PORTS))


def poll():
    try:
        while True:
            t, port, raw = lines.get_nowait()
            tag, kv = parse(raw)
            if tag == "LINK":
                link[port] = "connected" if raw.endswith("up") else "disconnected - retrying"
            elif tag in ("SL", "PK"):
                store = SL if tag == "SL" else PK
                store.clear()
                store.update(kv)
                got[tag] = t
                last["node1"], node_port["node1"] = t, port
            elif tag == "TR":
                TR.clear()
                TR.update(kv)
                got["TR"] = t
                last["node2"], node_port["node2"] = t, port
            elif tag in ("ACK", "ERR"):
                (reply2 if port == node_port["node2"] else reply).set(f"{port}: {raw}")
    except queue.Empty:
        pass
    refresh()
    root.after(100, poll)


for p in PORTS:
    threading.Thread(target=reader, args=(p,), daemon=True).start()
poll()
root.mainloop()
