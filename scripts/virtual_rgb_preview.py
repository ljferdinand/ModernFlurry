#!/usr/bin/env python3
"""virtual_rgb_preview.py: ModernFlurry's Dynamic Lighting colours, without RGB hardware.

ModernFlurry's lighting thread (RgbSyncThreadProc in src/Flurry.cpp) can send the colours
it would give an RGB device over UDP: 24-byte packets to 127.0.0.1:19876, R, G, B for 8
zones from left to right, about 30 a second. This shows them as eight lamps, their hex
values, and a 20-second history that sweeps left to right like an oscilloscope.

Windows only, since that is where the sender is. To turn the sender on:
  1. In ModernFlurry's options, tick "Sync RGB hardware".
  2. Turn on the UDP output, which has no checkbox:
       reg add HKCU\\Software\\Flurry /v RgbUdpDebug /t REG_DWORD /d 1 /f
  3. Run:  python virtual_rgb_preview.py          (a window)
       or: python virtual_rgb_preview.py --console (coloured blocks in the terminal)
  4. Run the saver. The preview tile in Screen Saver Settings is the easy way, since a
     full-screen run covers this window; the history still records what it sent.
To turn the UDP output off again:
       reg add HKCU\\Software\\Flurry /v RgbUdpDebug /t REG_DWORD /d 0 /f

Nothing is installed; tkinter comes with the python.org Python for Windows.
"""
import socket
import sys
import time

PORT = 19876
ZONES = 8
PACKET_BYTES = ZONES * 3


def parse_packet(data):
    """24 bytes to eight (r, g, b) tuples; None for a packet of any other size."""
    if len(data) != PACKET_BYTES:
        return None
    return [(data[i * 3], data[i * 3 + 1], data[i * 3 + 2]) for i in range(ZONES)]


def hex_colour(rgb):
    return "#%02x%02x%02x" % rgb


def open_socket():
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind(("127.0.0.1", PORT))
    sock.setblocking(False)
    return sock


def drain(sock):
    """Read every queued packet; return the newest valid one and how many arrived."""
    latest, count = None, 0
    while True:
        try:
            data, _ = sock.recvfrom(1024)
        except BlockingIOError:
            break
        except OSError:
            break
        zones = parse_packet(data)
        if zones is not None:
            latest, count = zones, count + 1
    return latest, count


class Rate:
    """Packets per second over the last second, and the time of the last packet."""

    def __init__(self):
        self.stamps = []
        self.last = None

    def add(self, n, now):
        if n:
            self.stamps.extend([now] * n)
            self.last = now
        self.stamps = [t for t in self.stamps if now - t <= 1.0]

    def status(self, now):
        if self.last is None:
            return ("Waiting for packets on 127.0.0.1:%d. Is \"Sync RGB hardware\" ticked, RgbUdpDebug set to 1, "
                    "and the saver running?" % PORT)
        age = now - self.last
        if age > 1.0:
            return "No packets for %.0f s (the saver has stopped, or shows a still frame)." % age
        return "%d packets/s" % len(self.stamps)


def run_console(seconds=None):
    sock = open_socket()
    rate = Rate()
    start = time.monotonic()
    shown = None
    print("Listening on 127.0.0.1:%d; Ctrl+C to stop." % PORT)
    try:
        while seconds is None or time.monotonic() - start < seconds:
            time.sleep(0.25)
            zones, n = drain(sock)
            now = time.monotonic()
            rate.add(n, now)
            if zones is not None:
                shown = zones
            if shown is None:
                line = rate.status(now)
            else:
                blocks = "".join("\x1b[48;2;%d;%d;%dm    \x1b[0m" % z for z in shown)
                line = "%s  %s  %s" % (blocks, " ".join(hex_colour(z) for z in shown), rate.status(now))
            print(line, flush=True)
    except KeyboardInterrupt:
        pass
    finally:
        sock.close()


def run_window():
    import tkinter as tk

    sock = open_socket()
    rate = Rate()
    bg = "#202020"
    lamp, gap = 72, 8
    history_seconds, column_ms = 20, 100
    columns = history_seconds * 1000 // column_ms
    cell_w, cell_h = 3, 12

    root = tk.Tk()
    root.title("ModernFlurry: virtual RGB lamps")
    root.configure(bg=bg)

    lamps_canvas = tk.Canvas(root, width=ZONES * (lamp + gap) + gap, height=lamp + 2 * gap, bg=bg,
                             highlightthickness=0)
    lamps_canvas.pack(padx=8, pady=(8, 0))
    lamps = [lamps_canvas.create_rectangle(gap + i * (lamp + gap), gap, gap + i * (lamp + gap) + lamp, gap + lamp,
                                           fill="#000000", outline="#555555") for i in range(ZONES)]
    hex_label = tk.Label(root, text="", fg="#dddddd", bg=bg, font=("Consolas", 10))
    hex_label.pack()

    width, height = columns * cell_w, ZONES * cell_h
    history = tk.Canvas(root, width=width, height=height, bg="#000000", highlightthickness=0)
    history.pack(padx=8, pady=8)
    image = tk.PhotoImage(width=width, height=height)
    history.create_image(0, 0, image=image, anchor="nw")
    cursor = history.create_line(0, 0, 0, height, fill="#808080")
    tk.Label(root, text="history: %d s, newest at the grey line; rows are zones 1 to 8" % history_seconds,
             fg="#888888", bg=bg).pack()
    status = tk.Label(root, text="", fg="#aaaaaa", bg=bg, wraplength=ZONES * (lamp + gap))
    status.pack(pady=(0, 8))

    state = {"zones": None, "column": 0, "next_column": time.monotonic()}

    def poll():
        zones, n = drain(sock)
        now = time.monotonic()
        rate.add(n, now)
        if zones is not None:
            state["zones"] = zones
            for item, z in zip(lamps, zones):
                lamps_canvas.itemconfigure(item, fill=hex_colour(z))
            hex_label.configure(text="  ".join(hex_colour(z) for z in zones))
        if now >= state["next_column"]:
            state["next_column"] = now + column_ms / 1000.0
            x0 = state["column"] * cell_w
            fresh = zones is not None or (rate.last is not None and now - rate.last <= 1.0)
            for i in range(ZONES):
                colour = hex_colour(state["zones"][i]) if (fresh and state["zones"]) else "#000000"
                image.put(colour, to=(x0, i * cell_h, x0 + cell_w, (i + 1) * cell_h))
            state["column"] = (state["column"] + 1) % columns
            cx = state["column"] * cell_w
            history.coords(cursor, cx, 0, cx, height)
        status.configure(text=rate.status(now))
        root.after(15, poll)

    def close():
        sock.close()
        root.destroy()

    root.protocol("WM_DELETE_WINDOW", close)
    poll()
    root.mainloop()


def main():
    try:
        if "--console" in sys.argv[1:]:
            run_console()
        else:
            run_window()
    except OSError as e:
        print("Cannot listen on 127.0.0.1:%d: %s. Is another previewer already running?" % (PORT, e))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
