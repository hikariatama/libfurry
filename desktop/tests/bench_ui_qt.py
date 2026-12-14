#!/usr/bin/env python3
"""Apples-to-apples live Qt UI performance benchmark matching scratch/bench_ui_before.mjs (Chromium/React)."""
import http.server
import json
import os
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request
import zlib


def make_valid_png(w=64, h=64, rgb=(108, 96, 176)) -> bytes:
    def chunk(tag: bytes, data: bytes) -> bytes:
        crc = zlib.crc32(tag + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)
    raw = b"".join(b"\x00" + bytes(rgb) * w for _ in range(h))
    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress(raw, 6))
        + chunk(b"IEND", b"")
    )


TINY_PNG = make_valid_png()


def free_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def start_thumb_server():
    port = free_port()

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, format, *args):
            pass

        def do_GET(self):
            if self.path.startswith("/data/"):
                self.send_response(200)
                self.send_header("Content-Type", "image/png")
                self.send_header("Content-Length", str(len(TINY_PNG)))
                self.end_headers()
                self.wfile.write(TINY_PNG)
                return
            if self.path.startswith("/posts.json"):
                body = b"[]"
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            self.send_response(404)
            self.end_headers()

    srv = http.server.ThreadingHTTPServer(("127.0.0.1", port), Handler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv, port


def qa_call(qa_port: int, endpoint: str, payload=None):
    data = json.dumps(payload).encode("utf-8") if payload is not None else b"{}"
    req = urllib.request.Request(
        f"http://127.0.0.1:{qa_port}{endpoint}",
        data=data,
        headers={"Content-Type": "application/json"},
        method="POST",
    )
    with urllib.request.urlopen(req, timeout=30) as resp:
        return json.loads(resp.read().decode("utf-8"))


def main():
    if len(sys.argv) < 2:
        print("Usage: bench_ui_qt.py <path-to-libfurry-binary>", file=sys.stderr)
        sys.exit(2)
    app_bin = sys.argv[1]
    srv, media_port = start_thumb_server()
    qa_port = free_port()

    with tempfile.TemporaryDirectory(prefix="libfurry-qt-bench-") as tmp:
        profile = os.path.join(tmp, "profile")
        os.makedirs(profile, exist_ok=True)
        env = os.environ.copy()
        env["QT_QPA_PLATFORM"] = "offscreen"
        env["LIBFURRY_QA_PORT"] = str(qa_port)
        env["LIBFURRY_REDUCE_MOTION"] = "1"

        t0 = time.monotonic()
        proc = subprocess.Popen(
            [app_bin, "--profile", profile, "--api-base", f"http://127.0.0.1:{media_port}"],
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        try:
            # Wait for QA ready
            while True:
                try:
                    qa_call(qa_port, "/state")
                    break
                except Exception:
                    time.sleep(0.01)

            # Load 50 pages = 8,000 synthetic posts identically to bench_ui_before.mjs
            qa_call(qa_port, "/load_synthetic_session", {
                "pages": 50,
                "thumbUrl": f"http://127.0.0.1:{media_port}/data/thumb.png",
            })

            # Wait for initial tiles to decode & render
            deadline = time.monotonic() + 10.0
            while time.monotonic() < deadline:
                st = qa_call(qa_port, "/state")
                if st["thumbsCached"] >= 10:
                    break
                time.sleep(0.01)
            cold_start_ms = round((time.monotonic() - t0) * 1000.0, 1)

            # Run 100-step scroll benchmark (stepPx=420, full synchronous repaint per step)
            scroll_res = qa_call(qa_port, "/bench_scroll", {"steps": 100, "stepPx": 420})
            binary_kb = round(os.path.getsize(app_bin) / 1024.0, 1)

            qa_call(qa_port, "/quit")
            proc.wait(timeout=10)

            out = {
                "qt_binary_size_kb": binary_kb,
                "qt_cold_start_to_tiles_ms": cold_start_ms,
                "qt_total_rss_mb_8k_posts": scroll_res["rssMb"],
                "qt_scroll_100steps": {
                    "totalMs": scroll_res["totalMs"],
                    "meanStepMs": scroll_res["meanStepMs"],
                    "p95StepMs": scroll_res["p95StepMs"],
                    "tilesPainted": scroll_res["tilesPainted"],
                },
            }
            print(json.dumps(out, indent=2))
        finally:
            if proc.poll() is None:
                proc.terminate()
                proc.wait(timeout=5)
            srv.shutdown()


if __name__ == "__main__":
    main()
