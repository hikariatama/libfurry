#!/usr/bin/env python3
"""Offscreen end-to-end Qt GUI integration test suite against a local mock e621 server."""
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


def start_mock_e621():
    port = free_port()

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, format, *args):
            pass

        def do_GET(self):
            if self.path.startswith("/data/"):
                if self.path.endswith(".webm"):
                    # Minimal deterministic byte payload for video streaming proxy smoke test.
                    body = b"\x1a\x45\xdf\xa3" + b"\x00" * 4096
                    self.send_response(200)
                    self.send_header("Content-Type", "video/webm")
                    self.send_header("Accept-Ranges", "bytes")
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)
                    return
                self.send_response(200)
                self.send_header("Content-Type", "image/png")
                self.send_header("Content-Length", str(len(TINY_PNG)))
                self.end_headers()
                self.wfile.write(TINY_PNG)
                return
            if self.path.startswith("/posts.json"):
                posts = []
                for i in range(40):
                    pid = 900000 - i
                    is_vid = (i == 2)
                    ext = "webm" if is_vid else "png"
                    posts.append({
                        "id": pid,
                        "width": 1200 + (i % 5) * 120,
                        "height": 900 + (i % 4) * 140,
                        "file_ext": ext,
                        "file_url": f"http://127.0.0.1:{port}/data/full/{pid}.{ext}",
                        "preview_url": f"http://127.0.0.1:{port}/data/prev/{pid}.png",
                        "preview_webp": f"http://127.0.0.1:{port}/data/prev/{pid}.png",
                        "sample_url": f"http://127.0.0.1:{port}/data/sample/{pid}.png",
                        "duration": 12.5 if is_vid else None,
                        "tags": "fox wolf solo hi_res",
                        "pools": "123" if i == 0 else "",
                        "rating": "s",
                        "score": 50 + i,
                        "fav_count": 10 + i,
                        "is_favorited": False,
                        "vote": 0,
                        "uploader": "mock_artist",
                    })
                body = json.dumps(posts).encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("ETag", '"mock-etag-1"')
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if self.path.startswith("/posts/") and self.path.endswith(".json"):
                pid = int(self.path.split("/")[2].split(".")[0])
                detail = {
                    "post": {
                        "id": pid,
                        "file": {"url": f"http://127.0.0.1:{port}/data/full/{pid}.png", "ext": "png", "size": len(TINY_PNG)},
                        "sample": {"url": f"http://127.0.0.1:{port}/data/sample/{pid}.png"},
                        "preview": {"url": f"http://127.0.0.1:{port}/data/prev/{pid}.png"},
                        "tags": {"artist": ["mock_artist"], "species": ["fox"], "general": ["solo", "hi_res"]},
                        "pools": [123],
                        "uploader_name": "mock_artist",
                        "created_at": "2026-12-01T10:00:00Z",
                        "fav_count": 25,
                        "comment_count": 2,
                        "score": {"total": 75},
                        "sources": ["https://example.invalid/source"],
                    }
                }
                body = json.dumps(detail).encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            self.send_response(404)
            self.end_headers()

    srv = http.server.ThreadingHTTPServer(("127.0.0.1", port), Handler)
    t = threading.Thread(target=srv.serve_forever, daemon=True)
    t.start()
    return srv, port


def qa_call(qa_port: int, endpoint: str, payload=None):
    data = json.dumps(payload).encode("utf-8") if payload is not None else b"{}"
    req = urllib.request.Request(
        f"http://127.0.0.1:{qa_port}{endpoint}",
        data=data,
        headers={"Content-Type": "application/json"},
        method="POST",
    )
    with urllib.request.urlopen(req, timeout=10) as resp:
        return json.loads(resp.read().decode("utf-8"))


def wait_for_qa(qa_port: int, proc: subprocess.Popen, timeout=15.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            out, err = proc.communicate(timeout=2)
            raise RuntimeError(
                f"libfurry exited early with code {proc.returncode}\n"
                f"stdout:\n{out.decode('utf-8', 'replace')}\n"
                f"stderr:\n{err.decode('utf-8', 'replace')}"
            )
        try:
            return qa_call(qa_port, "/state")
        except Exception:
            time.sleep(0.05)
    proc.terminate()
    try:
        out, err = proc.communicate(timeout=2)
    except subprocess.TimeoutExpired:
        proc.kill()
        out, err = proc.communicate()
    raise RuntimeError(
        f"QA server did not start in time\n"
        f"stdout:\n{out.decode('utf-8', 'replace')}\n"
        f"stderr:\n{err.decode('utf-8', 'replace')}"
    )


def main():
    if len(sys.argv) < 2:
        print("Usage: test_gui_offscreen.py <path-to-libfurry-binary>", file=sys.stderr)
        sys.exit(2)
    app_bin = sys.argv[1]
    srv, api_port = start_mock_e621()
    qa_port = free_port()

    with tempfile.TemporaryDirectory(prefix="libfurry-qa-") as tmp:
        profile = os.path.join(tmp, "profile")
        os.makedirs(profile, exist_ok=True)
        env = os.environ.copy()
        env["QT_QPA_PLATFORM"] = "offscreen"
        env["LIBFURRY_QA_PORT"] = str(qa_port)
        env["LIBFURRY_REDUCE_MOTION"] = "1"

        proc = subprocess.Popen(
            [app_bin, "--profile", profile, "--api-base", f"http://127.0.0.1:{api_port}"],
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        try:
            st = wait_for_qa(qa_port, proc)
            # Wait for initial order:hot search & thumbs
            deadline = time.monotonic() + 10.0
            while time.monotonic() < deadline:
                st = qa_call(qa_port, "/state")
                if st["slotCount"] == 40 and st["thumbsCached"] >= 10:
                    break
                time.sleep(0.05)
            assert st["query"] == "order:hot", f"Expected order:hot, got {st['query']}"
            assert st["slotCount"] == 40, f"Expected 40 slots, got {st['slotCount']}"
            assert st["thumbsCached"] >= 10, f"Expected cached thumbs, got {st['thumbsCached']}"
            assert st["gridPillX"] > 900, f"Topbar gridPill overlapped searchPill on initial show: {st}"
            assert st["shimmerActive"] is False, f"Shimmer timer stayed active after load: {st}"

            # Grid style & columns
            for style in ("masonry", "square", "apple"):
                qa_call(qa_port, "/style", {"style": style})
                st = qa_call(qa_port, "/state")
                assert st["gridStyle"] == style, st
            qa_call(qa_port, "/columns", {"columns": 6})
            assert qa_call(qa_port, "/state")["columns"] == 6

            # Theme switching
            qa_call(qa_port, "/theme", {"theme": "light"})
            assert qa_call(qa_port, "/state")["isLight"] is True
            qa_call(qa_port, "/theme", {"theme": "dark"})
            assert qa_call(qa_port, "/state")["isLight"] is False

            # Rating filter preserves empty draft without mutating search box!
            qa_call(qa_port, "/rating", {"rating": "s"})
            deadline = time.monotonic() + 5.0
            while time.monotonic() < deadline:
                st = qa_call(qa_port, "/state")
                if not st["loading"] and st["slotCount"] == 40:
                    break
                time.sleep(0.05)
            assert st["query"] == "order:hot rating:s", st
            assert st["draft"] == "", f"Rating filter mutated draft: {st['draft']}"
            assert st["slotCount"] == 40, st

            # Shift+? shortcut + Escape step-back (submenu -> menu -> closed)
            qa_call(qa_port, "/key", {"seq": "?", "shift": True})
            assert qa_call(qa_port, "/state")["activePanel"] == "shortcuts"
            qa_call(qa_port, "/key", {"seq": "Escape"})
            assert qa_call(qa_port, "/state")["activePanel"] == "menu"
            qa_call(qa_port, "/key", {"seq": "Escape"})
            assert qa_call(qa_port, "/state")["activePanel"] == ""

            # Clicking menu button twice toggles open then closed without reopening
            menu_x = qa_call(qa_port, "/state")["menuBtnX"]
            qa_call(qa_port, "/click", {"x": menu_x, "y": 22})
            assert qa_call(qa_port, "/state")["activePanel"] == "menu"
            qa_call(qa_port, "/click", {"x": menu_x, "y": 22})
            assert qa_call(qa_port, "/state")["activePanel"] == ""

            # Menu keyboard navigation does not leak Space/Return to gallery behind it
            qa_call(qa_port, "/panel", {"name": "menu"})
            qa_call(qa_port, "/key", {"seq": "Down"})
            qa_call(qa_port, "/key", {"seq": "Return"})
            st = qa_call(qa_port, "/state")
            assert not st["viewerOpen"] and st["activePanel"] not in ("", "menu"), st
            qa_call(qa_port, "/panel", {"name": ""})

            # Gallery keyboard navigation (Right, PgDown, End, Home, Return)
            qa_call(qa_port, "/key", {"seq": "Right"})
            assert qa_call(qa_port, "/state")["focusedIndex"] == 1
            qa_call(qa_port, "/key", {"seq": "PgDown"})
            assert qa_call(qa_port, "/state")["focusedIndex"] >= 6
            qa_call(qa_port, "/key", {"seq": "End"})
            assert qa_call(qa_port, "/state")["focusedIndex"] == 39
            qa_call(qa_port, "/key", {"seq": "Home"})
            assert qa_call(qa_port, "/state")["focusedIndex"] == 0

            # Viewer open/close, Shift++ zoom, Escape popover priority, and side panel close layout
            qa_call(qa_port, "/key", {"seq": "Return"})
            st = qa_call(qa_port, "/state")
            assert st["viewerOpen"] is True and st["viewerPostId"] == 900000, st
            qa_call(qa_port, "/key", {"seq": "+", "shift": True})
            assert qa_call(qa_port, "/state")["viewerZoom"] > 1.2
            qa_call(qa_port, "/key", {"seq": "Right"})
            st = qa_call(qa_port, "/state")
            assert st["viewerPostId"] == 899999 and abs(st["viewerZoom"] - 1.0) < 0.01 and st["viewerCursor"] == 0, st

            x_closed = st["viewerNextBtnX"]
            qa_call(qa_port, "/key", {"seq": "B"})
            assert qa_call(qa_port, "/state")["viewerNextBtnX"] < x_closed - 150
            qa_call(qa_port, "/click", {"x": 1454, "y": 124})
            st = qa_call(qa_port, "/state")
            assert st["viewerSideMode"] == "" and abs(st["viewerNextBtnX"] - x_closed) <= 2, st

            qa_call(qa_port, "/key", {"seq": "Ctrl+/"})
            qa_call(qa_port, "/key", {"seq": "Escape"})
            qa_call(qa_port, "/key", {"seq": "Escape"})
            st = qa_call(qa_port, "/state")
            assert st["viewerOpen"] is True and st["activePanel"] == "", st

            # Video post opens cleanly, toggles mute via M without crashing, and closes cleanly
            qa_call(qa_port, "/open_viewer", {"postId": 899998})
            st = qa_call(qa_port, "/state")
            assert st["viewerOpen"] is True and st["viewerPostId"] == 899998, st
            qa_call(qa_port, "/key", {"seq": "M"})
            st = qa_call(qa_port, "/state")
            assert st["viewerVideoMuted"] is True, st
            qa_call(qa_port, "/key", {"seq": "M"})
            assert qa_call(qa_port, "/state")["viewerVideoMuted"] is False

            qa_call(qa_port, "/close_viewer")
            assert qa_call(qa_port, "/state")["viewerOpen"] is False

            # Cycle through all popovers without crashing or losing active state
            for panel in ("menu", "history", "filter", "settings", "account", "blacklist", "watchlist", "downloads", "shortcuts"):
                qa_call(qa_port, "/panel", {"name": panel})
                assert qa_call(qa_port, "/state")["activePanel"] == panel
            qa_call(qa_port, "/panel", {"name": ""})
            assert qa_call(qa_port, "/state")["activePanel"] == ""

            # Clean quit & check persisted settings/session
            qa_call(qa_port, "/quit")
            proc.wait(timeout=10)
            assert proc.returncode == 0, f"Non-zero exit {proc.returncode}"
            assert os.path.isfile(os.path.join(profile, "settings.json")), "settings.json not flushed on close"
            assert os.path.isfile(os.path.join(profile, "session.json")), "session.json not flushed on close"

            # Verify non-macOS window controls layout on both right (Windows/default Linux) and left (OS-preferred Linux)
            for mode in ("right", "left"):
                p2_port = free_port()
                env2 = env.copy()
                env2["LIBFURRY_QA_PORT"] = str(p2_port)
                env2["LIBFURRY_WINDOW_CONTROLS"] = mode
                prof2 = os.path.join(tmp, f"profile-{mode}")
                os.makedirs(prof2, exist_ok=True)
                p2 = subprocess.Popen(
                    [app_bin, "--profile", prof2, "--api-base", f"http://127.0.0.1:{api_port}"],
                    env=env2,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                )
                try:
                    st2 = wait_for_qa(p2_port, p2)
                    assert st2["windowControlsSide"] == mode, st2
                    assert st2["windowControlsVisible"] is True and st2["windowControlsWidth"] >= 90, st2
                    if mode == "right":
                        assert st2["searchPillX"] == 5, st2
                        assert st2["gridPillX"] + st2["gridPillWidth"] + 6 == st2["windowControlsX"], st2
                    else:
                        assert st2["windowControlsX"] == 5, st2
                        assert st2["windowControlsX"] + st2["windowControlsWidth"] + 6 == st2["searchPillX"], st2
                        assert st2["gridPillX"] > st2["searchPillX"] + st2["searchPillWidth"], st2
                    qa_call(p2_port, "/quit")
                    p2.wait(timeout=10)
                    assert p2.returncode == 0, f"Non-zero exit for mode={mode}: {p2.returncode}"
                finally:
                    if p2.poll() is None:
                        p2.terminate()
                        p2.wait(timeout=5)

            print("PASS: all offscreen Qt GUI checks succeeded!")
        except Exception:
            if proc.poll() is None:
                proc.terminate()
            try:
                out, err = proc.communicate(timeout=3)
            except subprocess.TimeoutExpired:
                proc.kill()
                out, err = proc.communicate()
            print(f"=== libfurry exited with rc={proc.returncode} ===", file=sys.stderr)
            if out:
                print(f"--- stdout ---\n{out.decode('utf-8', 'replace')}", file=sys.stderr)
            if err:
                print(f"--- stderr ---\n{err.decode('utf-8', 'replace')}", file=sys.stderr)
            raise
        finally:
            if proc.poll() is None:
                proc.terminate()
                proc.wait(timeout=5)
            srv.shutdown()


if __name__ == "__main__":
    main()
