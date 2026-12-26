#!/usr/bin/env python3
"""Check the options that go with each hop frequency: -H, -g, and -E.

Runs rtl_433 against a fake rtl_tcp server that repeats a signal and logs the
received frequency (1) and gain (4) commands.

Usage: hop-options-test.py <path-to-rtl_433-binary>
"""
import socket
import struct
import subprocess
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor

sys.dont_write_bytecode = True
from rtl_tcp_serve import synth_cu8

SIGNAL = synth_cu8("1010110011110000", 250000, 500, 1000, 1500, 500, 8000, 30000)


def run(binary, seconds, *options):
    commands = []
    server = socket.create_server(("127.0.0.1", 0))
    port = server.getsockname()[1]
    done = threading.Event()

    def receive(conn):
        data = b""
        try:
            while True:
                part = conn.recv(4096)
                if not part:
                    return
                data += part
                while len(data) >= 5:
                    commands.append(struct.unpack(">BI", data[:5]))
                    data = data[5:]
        except OSError:
            pass

    def serve():
        conn, _ = server.accept()
        with conn:
            conn.sendall(b"RTL0" + struct.pack(">II", 5, 29))
            threading.Thread(target=receive, args=(conn,), daemon=True).start()
            try:
                while not done.is_set():
                    conn.sendall(SIGNAL)
                    time.sleep(len(SIGNAL) / 2 / 250000)
            except OSError:
                pass

    threading.Thread(target=serve, daemon=True).start()
    subprocess.run([binary, "-c", "0", "-d", "rtl_tcp:127.0.0.1:%d" % port, "-R", "0",
                    "-X", "n=test,m=OOK_PWM,s=500,l=1000,y=1500,r=5000", "-F", "null",
                    "-T", str(seconds)] + list(options),
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=30)
    done.set()
    server.close()
    return [c[1] for c in commands if c[0] == 1], [c[1] for c in commands if c[0] == 4]


def main():
    binary = sys.argv[1]
    two = ["-f", "433.92M", "-f", "434.5M"]
    f1, f2 = 433920000, 434500000
    tests = [
        ("a gain for each frequency", 4, two + ["-H", "1", "-g", "10", "-g", "40"],
         lambda freqs, gains: len(freqs) >= 3 and gains[:3] == [100, 400, 100]),
        ("one gain for all frequencies", 3, two + ["-H", "1", "-g", "10"],
         lambda freqs, gains: len(freqs) >= 2 and gains == [100]),
        ("the last gain without hopping", 2, ["-f", "433.92M", "-g", "10", "-g", "40"],
         lambda freqs, gains: gains == [400]),
        ("hop, then wait", 3, two + ["-H", "60", "-E", "hop", "-E", "wait"],
         lambda freqs, gains: freqs == [f1, f2]),
        ("hop on all frequencies", 3, two + ["-H", "60", "-E", "hop"],
         lambda freqs, gains: len(freqs) >= 3),
        ("wait on all frequencies", 3, two + ["-H", "60", "-E", "wait"],
         lambda freqs, gains: freqs == [f1]),
    ]
    with ThreadPoolExecutor(len(tests)) as pool:
        results = list(pool.map(lambda t: run(binary, t[1], *t[2]), tests))
    failed = 0
    for (name, _, _, check), result in zip(tests, results):
        ok = check(*result)
        failed += not ok
        print("%s: %s %s" % ("OK" if ok else "FAIL", name, result))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
