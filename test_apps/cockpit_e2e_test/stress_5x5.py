#!/usr/bin/env python3
"""5+5 concurrency & backpressure stress verifier for ESP-Cockpit on ESP32-S31.

Implements docs/01-prd-v1-scope.md section 4.1:
  - Test A: 5-way concurrent full asymmetric TLS handshake burst
  - Test B: 5-way short HTTP Keep-Alive burst (50 read requests)
  - Test C: 5 HTTP (1 RPS each, 4 scalar attrs) + 5 WSS (1 msg/s, 2 paths) sustained load
  - Test D: Slow-client backpressure isolation + 2-way concurrent 100k PBKDF2 login + reconnect
"""

import argparse
import base64
import json
import os
import re
import socket
import ssl
import struct
import sys
import threading
import time
from typing import Any

import serial

FATAL_PATTERNS = [
    re.compile(r"Guru Meditation"),
    re.compile(r"Backtrace:"),
    re.compile(r"assert failed"),
    re.compile(r"CORRUPT"),
    re.compile(r"Task watchdog"),
    re.compile(r"Rebooting"),
]

READ_4_ATTRS_PARAMS = {
    "items": [
        {"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "enabled"}},
        {"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "setpoint"}},
        {"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "temp_c"}},
        {"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "mode"}},
        {"path": {"endpointId": "ch1", "clusterId": "io", "attributeId": "counter"}},
        {"path": {"endpointId": "ch1", "clusterId": "io", "attributeId": "energy_wh"}},
        {"path": {"endpointId": "ch1", "clusterId": "io", "attributeId": "fault_mask"}},
        {"path": {"endpointId": "ch1", "clusterId": "io", "attributeId": "calib_blob"}},
        {"path": {"endpointId": "ch1", "clusterId": "io", "attributeId": "schedule"}},
        {"path": {"endpointId": "ch1", "clusterId": "io", "attributeId": "levels"}},
    ]
}


def percentile(samples: list[float], pct: float) -> float:
    if not samples:
        return 0.0
    s = sorted(samples)
    idx = min(len(s) - 1, max(0, int(round((pct / 100.0) * (len(s) - 1)))))
    return s[idx]


class SerialConsole:
    def __init__(self, port: str, baud: int = 115200):
        self.ser = serial.Serial(port, baud, timeout=0.1, write_timeout=2.0)
        self.lines: list[str] = []
        self.fatal_hits: list[str] = []
        self.lock = threading.Lock()
        self.stop_evt = threading.Event()
        self.thread = threading.Thread(target=self._reader, daemon=True)
        self.thread.start()

    def _reader(self):
        buf = b""
        while not self.stop_evt.is_set():
            try:
                data = self.ser.read(4096)
            except serial.SerialException as e:
                with self.lock:
                    self.fatal_hits.append(f"SERIAL_ERR: {e}")
                break
            if not data:
                continue
            buf += data
            while b"\n" in buf:
                raw, buf = buf.split(b"\n", 1)
                line = raw.decode("utf-8", errors="replace").rstrip("\r")
                with self.lock:
                    self.lines.append(line)
                    for rx in FATAL_PATTERNS:
                        if rx.search(line):
                            self.fatal_hits.append(line)
                            break

    def mark(self) -> int:
        with self.lock:
            return len(self.lines)

    def send_cmd(self, cmd: str):
        self.ser.write(("\n" + cmd + "\n").encode("ascii"))
        self.ser.flush()

    def wait_for(self, pattern: str, since: int = 0, timeout: float = 10.0) -> str:
        rx = re.compile(pattern)
        deadline = time.monotonic() + timeout
        idx = since
        while time.monotonic() < deadline:
            with self.lock:
                while idx < len(self.lines):
                    line = self.lines[idx]
                    idx += 1
                    if rx.search(line):
                        return line
            time.sleep(0.05)
        raise TimeoutError(f"Timeout waiting for /{pattern}/ after {timeout}s")

    def ping(self, timeout: float = 5.0) -> dict[str, Any]:
        m = self.mark()
        self.send_cmd("PING")
        line = self.wait_for(
            r"\[E2E-CMD\] PONG ip=([0-9.]+) state=(\d+) admin=(\d+) init_win=(\d+) rec_win=(\d+) "
            r"free_int=(\d+) free_psram=(\d+)(?: min_int=(\d+) min_psram=(\d+))?",
            since=m,
            timeout=timeout,
        )
        mt = re.search(
            r"ip=([0-9.]+) state=(\d+) admin=(\d+) init_win=(\d+) rec_win=(\d+) "
            r"free_int=(\d+) free_psram=(\d+)(?: min_int=(\d+) min_psram=(\d+))?",
            line,
        )
        assert mt is not None
        return {
            "ip": mt.group(1),
            "state": int(mt.group(2)),
            "admin": int(mt.group(3)),
            "init_win": int(mt.group(4)),
            "rec_win": int(mt.group(5)),
            "free_int": int(mt.group(6)),
            "free_psram": int(mt.group(7)),
            "min_int": int(mt.group(8)) if mt.group(8) else int(mt.group(6)),
            "min_psram": int(mt.group(9)) if mt.group(9) else int(mt.group(7)),
        }

    def fatal_count(self) -> int:
        with self.lock:
            return len(self.fatal_hits)

    def close(self):
        self.stop_evt.set()
        self.thread.join(timeout=1.0)
        self.ser.close()


def make_ssl_ctx(ca_path: str) -> ssl.SSLContext:
    ctx = ssl.create_default_context(ssl.Purpose.SERVER_AUTH, cafile=ca_path)
    ctx.check_hostname = True
    return ctx


class KeepAliveHttpsClient:
    def __init__(self, ip: str, hostname: str, ca_path: str, timeout: float = 45.0):
        self.ip = ip
        self.hostname = hostname
        self.ca_path = ca_path
        self.timeout = timeout
        self.ctx = make_ssl_ctx(ca_path)
        self.sock: ssl.SSLSocket | None = None
        self.buf = bytearray()

    def connect(self) -> float:
        self.close()
        t0 = time.monotonic()
        raw = socket.create_connection((self.ip, 443), timeout=self.timeout)
        raw.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.sock = self.ctx.wrap_socket(raw, server_hostname=self.hostname)
        self.sock.settimeout(self.timeout)
        self.buf.clear()
        return (time.monotonic() - t0) * 1000.0

    def _recv_until(self, marker: bytes) -> int:
        assert self.sock is not None
        while True:
            idx = self.buf.find(marker)
            if idx >= 0:
                return idx
            chunk = self.sock.recv(8192)
            if not chunk:
                raise EOFError("TLS socket closed")
            self.buf.extend(chunk)

    def _recv_exact(self, n: int) -> bytes:
        assert self.sock is not None
        while len(self.buf) < n:
            chunk = self.sock.recv(8192)
            if not chunk:
                raise EOFError("TLS socket closed")
            self.buf.extend(chunk)
        out = bytes(self.buf[:n])
        del self.buf[:n]
        return out

    def rpc(
        self,
        method: str,
        params: dict[str, Any] | None,
        req_id: str,
        cookie: str | None = None,
        csrf: str | None = None,
        keep_alive: bool = True,
    ) -> tuple[int, dict[str, str], dict[str, Any] | None]:
        if self.sock is None:
            self.connect()
        assert self.sock is not None
        obj: dict[str, Any] = {"jsonrpc": "2.0", "id": req_id, "method": method}
        if params is not None:
            obj["params"] = params
        body = json.dumps(obj).encode("utf-8")
        hdrs = [
            "POST /rpc HTTP/1.1",
            f"Host: {self.hostname}",
            f"Origin: https://{self.hostname}",
            "Content-Type: application/json",
            f"Content-Length: {len(body)}",
            f"Connection: {'keep-alive' if keep_alive else 'close'}",
        ]
        if cookie:
            hdrs.append(f"Cookie: {cookie}")
        if csrf:
            hdrs.append(f"X-CSRF-Token: {csrf}")
        raw_req = ("\r\n".join(hdrs) + "\r\n\r\n").encode("latin1") + body
        self.sock.sendall(raw_req)

        end = self._recv_until(b"\r\n\r\n")
        head = bytes(self.buf[:end]).decode("latin1")
        del self.buf[:end + 4]
        lines = head.split("\r\n")
        status = int(lines[0].split(" ", 2)[1])
        resp_hdrs: dict[str, str] = {}
        for ln in lines[1:]:
            if ":" in ln:
                k, v = ln.split(":", 1)
                kl = k.strip().lower()
                resp_hdrs[kl] = (resp_hdrs[kl] + ", " + v.strip()) if kl in resp_hdrs else v.strip()

        te = resp_hdrs.get("transfer-encoding", "").lower()
        if te == "chunked":
            out = bytearray()
            while True:
                e = self._recv_until(b"\r\n")
                sz = int(bytes(self.buf[:e]).split(b";", 1)[0], 16)
                del self.buf[:e + 2]
                if sz == 0:
                    self._recv_exact(2)
                    break
                out.extend(self._recv_exact(sz))
                self._recv_exact(2)
            resp_body = bytes(out)
        elif "content-length" in resp_hdrs:
            resp_body = self._recv_exact(int(resp_hdrs["content-length"]))
        else:
            resp_body = b""

        if resp_hdrs.get("connection", "").lower() == "close" or not keep_alive:
            self.close()

        parsed = json.loads(resp_body.decode("utf-8")) if resp_body else None
        return status, resp_hdrs, parsed

    def close(self):
        if self.sock is not None:
            try:
                self.sock.close()
            except Exception:
                pass
            self.sock = None
        self.buf.clear()


class StressWsClient:
    def __init__(
        self,
        ip: str,
        hostname: str,
        ca_path: str,
        cookie: str,
        rcvbuf: int | None = None,
        timeout: float = 15.0,
    ):
        self.ctx = make_ssl_ctx(ca_path)
        self.raw_sock = socket.create_connection((ip, 443), timeout=timeout)
        if rcvbuf is not None:
            self.raw_sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, rcvbuf)
        self.raw_sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.sock = self.ctx.wrap_socket(self.raw_sock, server_hostname=hostname)
        self.sock.settimeout(timeout)
        self.rx_buf = bytearray()
        ws_key = base64.b64encode(os.urandom(16)).decode("ascii")
        lines = [
            "GET /rpc/ws HTTP/1.1",
            f"Host: {hostname}",
            f"Origin: https://{hostname}",
            "Upgrade: websocket",
            "Connection: Upgrade",
            f"Sec-WebSocket-Key: {ws_key}",
            "Sec-WebSocket-Version: 13",
            f"Cookie: {cookie}",
        ]
        self.sock.sendall(("\r\n".join(lines) + "\r\n\r\n").encode("latin1"))
        while b"\r\n\r\n" not in self.rx_buf:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise EOFError("WS handshake EOF")
            self.rx_buf.extend(chunk)
        idx = self.rx_buf.find(b"\r\n\r\n")
        head = bytes(self.rx_buf[:idx]).decode("latin1")
        del self.rx_buf[:idx + 4]
        self.handshake_status = int(head.split("\r\n", 1)[0].split(" ", 2)[1])
        if self.handshake_status != 101:
            raise RuntimeError(f"WS handshake failed: {self.handshake_status}")

    def _read_exact(self, n: int) -> bytes:
        while len(self.rx_buf) < n:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise EOFError("TLS socket closed")
            self.rx_buf.extend(chunk)
        out = bytes(self.rx_buf[:n])
        del self.rx_buf[:n]
        return out

    def send_text(self, text: str):
        payload = text.encode("utf-8")
        mask = os.urandom(4)
        hdr = bytearray([0x81])
        ln = len(payload)
        if ln < 126:
            hdr.append(0x80 | ln)
        elif ln < 65536:
            hdr.append(0x80 | 126)
            hdr.extend(struct.pack("!H", ln))
        else:
            hdr.append(0x80 | 127)
            hdr.extend(struct.pack("!Q", ln))
        hdr.extend(mask)
        masked = bytes(payload[i] ^ mask[i % 4] for i in range(ln))
        self.sock.sendall(bytes(hdr) + masked)

    def send_pong(self, payload: bytes = b""):
        mask = os.urandom(4)
        hdr = bytearray([0x8A, 0x80 | len(payload)]) + mask
        masked = bytes(payload[i] ^ mask[i % 4] for i in range(len(payload)))
        self.sock.sendall(bytes(hdr) + masked)

    def send_ping(self, payload: bytes = b""):
        mask = os.urandom(4)
        hdr = bytearray([0x89, 0x80 | len(payload)]) + mask
        masked = bytes(payload[i] ^ mask[i % 4] for i in range(len(payload)))
        self.sock.sendall(bytes(hdr) + masked)

    def recv_frame(self, timeout: float = 10.0) -> tuple[int, bytes]:
        self.sock.settimeout(timeout)
        while True:
            b0, b1 = self._read_exact(2)
            opcode = b0 & 0x0F
            masked = (b1 & 0x80) != 0
            ln = b1 & 0x7F
            if ln == 126:
                ln = struct.unpack("!H", self._read_exact(2))[0]
            elif ln == 127:
                ln = struct.unpack("!Q", self._read_exact(8))[0]
            mask = self._read_exact(4) if masked else b""
            data = self._read_exact(ln)
            if masked:
                data = bytes(data[i] ^ mask[i % 4] for i in range(ln))
            if opcode == 0x9:  # ping -> auto pong
                self.send_pong(data)
                continue
            return opcode, data

    def subscribe_two_paths(self, req_id: str) -> dict[str, Any]:
        self.send_text(json.dumps({
            "jsonrpc": "2.0",
            "id": req_id,
            "method": "esp_cockpit.subscribe",
            "params": {
                "items": [
                    {"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "setpoint"}},
                    {"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "temp_c"}},
                    {"path": {"endpointId": "ch1", "clusterId": "io", "attributeId": "counter"}},
                    {"path": {"endpointId": "ch1", "clusterId": "io", "attributeId": "schedule"}},
                    {"path": {"endpointId": "ch1", "clusterId": "io", "attributeId": "levels"}},
                ]
            },
        }))
        opcode, data = self.recv_frame(timeout=10.0)
        if opcode != 0x1:
            raise RuntimeError(f"Expected text subscribe ack, got opcode={opcode}")
        ack = json.loads(data.decode("utf-8"))
        if "result" not in ack:
            raise RuntimeError(f"Subscribe failed: {ack}")
        return ack["result"]

    def close(self):
        try:
            self.sock.close()
        except Exception:
            pass


def parse_cookie(set_cookie: str) -> str:
    return set_cookie.split(";", 1)[0].strip()


def run_test_a_tls_burst(ip: str, hostname: str, ca_path: str, cookie: str, csrf: str) -> dict[str, Any]:
    print("[TEST A] 5-way concurrent full asymmetric TLS handshake burst")
    lat_tls: list[float] = []
    lat_total: list[float] = []
    errs: list[str] = []
    lock = threading.Lock()
    barrier = threading.Barrier(5)

    def worker(idx: int):
        c = KeepAliveHttpsClient(ip, hostname, ca_path, timeout=20.0)
        try:
            barrier.wait()
            t0 = time.monotonic()
            hs_ms = c.connect()
            st, _, res = c.rpc("esp_cockpit.read", READ_4_ATTRS_PARAMS, f"ta-{idx}", cookie=cookie, csrf=csrf, keep_alive=False)
            tot_ms = (time.monotonic() - t0) * 1000.0
            if st != 200 or not res or "result" not in res:
                raise RuntimeError(f"status={st} res={res}")
            with lock:
                lat_tls.append(hs_ms)
                lat_total.append(tot_ms)
        except Exception as e:
            with lock:
                errs.append(f"w{idx}: {e}")
        finally:
            c.close()

    t_burst0 = time.monotonic()
    threads = [threading.Thread(target=worker, args=(i,)) for i in range(5)]
    for th in threads:
        th.start()
    for th in threads:
        th.join()
    burst_ms = (time.monotonic() - t_burst0) * 1000.0
    out = {
        "ok": len(lat_total),
        "fail": len(errs),
        "errors": errs,
        "burst_wall_ms": round(burst_ms, 1),
        "tls_p50_ms": round(percentile(lat_tls, 50), 1),
        "tls_max_ms": round(max(lat_tls) if lat_tls else 0.0, 1),
        "total_p50_ms": round(percentile(lat_total, 50), 1),
        "total_max_ms": round(max(lat_total) if lat_total else 0.0, 1),
    }
    print(f"  {out}")
    return out


def run_test_b_http_burst(ip: str, hostname: str, ca_path: str, cookie: str, csrf: str) -> dict[str, Any]:
    print("[TEST B] 5-way short HTTP Keep-Alive burst (5x10 = 50 read requests)")
    latencies: list[float] = []
    ok = 0
    s503 = 0
    fails = 0
    errs: list[str] = []
    lock = threading.Lock()
    barrier = threading.Barrier(5)

    def worker(idx: int):
        nonlocal ok, s503, fails
        c = KeepAliveHttpsClient(ip, hostname, ca_path, timeout=15.0)
        try:
            c.connect()
            barrier.wait()
            for j in range(10):
                t0 = time.monotonic()
                try:
                    st, _, res = c.rpc("esp_cockpit.read", READ_4_ATTRS_PARAMS, f"tb-{idx}-{j}", cookie=cookie, csrf=csrf)
                    dt = (time.monotonic() - t0) * 1000.0
                    with lock:
                        if st == 200 and res and "result" in res:
                            ok += 1
                            latencies.append(dt)
                        elif st == 503:
                            s503 += 1
                        else:
                            fails += 1
                            errs.append(f"w{idx}.{j}: st={st}")
                except Exception as e:
                    with lock:
                        fails += 1
                        errs.append(f"w{idx}.{j}: {e}")
                    c.close()
        finally:
            c.close()

    threads = [threading.Thread(target=worker, args=(i,)) for i in range(5)]
    for th in threads:
        th.start()
    for th in threads:
        th.join()
    out = {
        "ok": ok,
        "http_503": s503,
        "fail": fails,
        "errors": errs[:10],
        "p50_ms": round(percentile(latencies, 50), 1),
        "p95_ms": round(percentile(latencies, 95), 1),
        "p99_ms": round(percentile(latencies, 99), 1),
        "max_ms": round(max(latencies) if latencies else 0.0, 1),
    }
    print(f"  {out}")
    return out


def run_test_c_sustained(
    con: SerialConsole,
    ip: str,
    hostname: str,
    ca_path: str,
    cookie: str,
    csrf: str,
    duration_sec: int,
) -> dict[str, Any]:
    print(f"[TEST C] 5 HTTP (1 RPS each) + 5 WSS (1 Hz, 2 paths) sustained for {duration_sec}s")
    stop_evt = threading.Event()
    lock = threading.Lock()
    http_lat: list[float] = []
    http_ok = 0
    http_fail = 0
    http_reconnects = 0
    ws_msgs = [0] * 5
    ws_drops = [0] * 5
    ws_seq_errors = [0] * 5
    ws_frame_sizes: list[int] = []
    samples: list[dict[str, Any]] = []

    ws_clients: list[StressWsClient] = []
    for i in range(5):
        w = StressWsClient(ip, hostname, ca_path, cookie, timeout=20.0)
        w.subscribe_two_paths(f"tc-sub-{i}")
        ws_clients.append(w)

    def ws_reader(idx: int, w: StressWsClient):
        last_seq: dict[str, int] = {}
        while not stop_evt.is_set():
            try:
                opcode, data = w.recv_frame(timeout=3.0)
            except socket.timeout:
                continue
            except Exception:
                if not stop_evt.is_set():
                    with lock:
                        ws_drops[idx] += 1
                break
            if opcode == 0x8:
                if not stop_evt.is_set():
                    with lock:
                        ws_drops[idx] += 1
                break
            if opcode == 0x1:
                try:
                    msg = json.loads(data.decode("utf-8"))
                except Exception:
                    continue
                if msg.get("method") == "esp_cockpit.subscription.report":
                    with lock:
                        ws_msgs[idx] += 1
                        if len(ws_frame_sizes) < 200:
                            ws_frame_sizes.append(len(data))
                    for u in msg.get("params", {}).get("updates", []):
                        key = f"{u['path']['endpointId']}/{u['path']['clusterId']}/{u['path']['attributeId']}"
                        seq = int(u["sequence"])
                        prev = last_seq.get(key)
                        if prev is not None and seq <= prev:
                            with lock:
                                ws_seq_errors[idx] += 1
                        last_seq[key] = seq

    def http_worker(idx: int):
        nonlocal http_ok, http_fail, http_reconnects
        c = KeepAliveHttpsClient(ip, hostname, ca_path, timeout=15.0)
        next_t = time.monotonic() + (idx * 0.2)
        seq = 0
        try:
            c.connect()
        except Exception:
            pass
        while not stop_evt.is_set():
            wait = next_t - time.monotonic()
            if wait > 0:
                stop_evt.wait(wait)
            if stop_evt.is_set():
                break
            next_t += 1.0
            seq += 1
            t0 = time.monotonic()
            try:
                if c.sock is None:
                    c.connect()
                    with lock:
                        http_reconnects += 1
                st, _, res = c.rpc("esp_cockpit.read", READ_4_ATTRS_PARAMS, f"tc-{idx}-{seq}", cookie=cookie, csrf=csrf)
                dt = (time.monotonic() - t0) * 1000.0
                with lock:
                    if st == 200 and res and "result" in res:
                        http_ok += 1
                        http_lat.append(dt)
                    else:
                        http_fail += 1
            except Exception:
                with lock:
                    http_fail += 1
                c.close()
        c.close()

    con.send_cmd("PUSH_START 1000")
    ws_threads = [threading.Thread(target=ws_reader, args=(i, ws_clients[i]), daemon=True) for i in range(5)]
    http_threads = [threading.Thread(target=http_worker, args=(i,), daemon=True) for i in range(5)]
    for th in ws_threads + http_threads:
        th.start()

    t_start = time.monotonic()
    next_log = t_start + min(60.0, float(duration_sec))
    while True:
        elapsed = time.monotonic() - t_start
        if elapsed >= duration_sec:
            break
        if time.monotonic() >= next_log:
            try:
                hp = con.ping()
            except Exception:
                hp = {}
            with lock:
                snap = {
                    "elapsed_s": int(elapsed),
                    "http_ok": http_ok,
                    "http_fail": http_fail,
                    "http_p95_ms": round(percentile(http_lat, 95), 1),
                    "http_p99_ms": round(percentile(http_lat, 99), 1),
                    "ws_msgs_total": sum(ws_msgs),
                    "ws_drops_total": sum(ws_drops),
                    "free_int": hp.get("free_int"),
                    "min_int": hp.get("min_int"),
                    "free_psram": hp.get("free_psram"),
                }
                samples.append(snap)
            print(f"  [C t={snap['elapsed_s']:4d}s] http={snap['http_ok']}/{snap['http_fail']} "
                  f"p95={snap['http_p95_ms']}ms p99={snap['http_p99_ms']}ms "
                  f"ws_msgs={snap['ws_msgs_total']} drops={snap['ws_drops_total']} "
                  f"int={snap['free_int']} min_int={snap['min_int']} psram={snap['free_psram']}")
            next_log += 60.0
        time.sleep(0.5)

    stop_evt.set()
    con.send_cmd("PUSH_STOP")
    for w in ws_clients:
        w.close()
    for th in http_threads + ws_threads:
        th.join(timeout=5.0)
    time.sleep(2.0)
    post_heap = con.ping()

    out = {
        "duration_sec": duration_sec,
        "http_ok": http_ok,
        "http_fail": http_fail,
        "http_reconnects": http_reconnects,
        "http_p50_ms": round(percentile(http_lat, 50), 1),
        "http_p95_ms": round(percentile(http_lat, 95), 1),
        "http_p99_ms": round(percentile(http_lat, 99), 1),
        "http_max_ms": round(max(http_lat) if http_lat else 0.0, 1),
        "ws_msgs_per_client": ws_msgs,
        "ws_msgs_total": sum(ws_msgs),
        "ws_drops_per_client": ws_drops,
        "ws_seq_errors": sum(ws_seq_errors),
        "ws_avg_frame_bytes": round(sum(ws_frame_sizes) / len(ws_frame_sizes), 1) if ws_frame_sizes else 0.0,
        "post_heap": post_heap,
        "samples": samples,
    }
    print(f"  DONE: http={http_ok} ok/{http_fail} fail p50={out['http_p50_ms']} p95={out['http_p95_ms']} p99={out['http_p99_ms']} "
          f"ws_msgs={out['ws_msgs_total']} drops={sum(ws_drops)} seq_err={out['ws_seq_errors']} "
          f"post_int={post_heap['free_int']} min_int={post_heap['min_int']}")
    return out


def run_test_d_backpressure_and_kdf(
    con: SerialConsole,
    ip: str,
    hostname: str,
    ca_path: str,
    cookie: str,
    password: str,
) -> dict[str, Any]:
    print("[TEST D] Slow-client backpressure + 2-way concurrent 100k PBKDF2 login + reconnect")
    stop_evt = threading.Event()
    lock = threading.Lock()
    healthy_msgs = [0] * 4
    healthy_drops = [0] * 4
    login_results: list[dict[str, Any]] = []

    healthy = []
    for i in range(4):
        w = StressWsClient(ip, hostname, ca_path, cookie, timeout=20.0)
        w.subscribe_two_paths(f"td-h-{i}")
        healthy.append(w)

    # Slow client: tiny TCP receive buffer and never calls recv() while server blasts notifications.
    slow = StressWsClient(ip, hostname, ca_path, cookie, rcvbuf=4096, timeout=20.0)
    slow.subscribe_two_paths("td-slow")

    def healthy_reader(idx: int, w: StressWsClient):
        while not stop_evt.is_set():
            try:
                opcode, data = w.recv_frame(timeout=3.0)
            except socket.timeout:
                continue
            except Exception:
                if not stop_evt.is_set():
                    with lock:
                        healthy_drops[idx] += 1
                break
            if opcode == 0x8:
                if not stop_evt.is_set():
                    with lock:
                        healthy_drops[idx] += 1
                break
            if opcode == 0x1:
                try:
                    msg = json.loads(data.decode("utf-8"))
                    if msg.get("method") == "esp_cockpit.subscription.report":
                        with lock:
                            healthy_msgs[idx] += 1
                except Exception:
                    pass

    def kdf_login_worker(idx: int):
        c = KeepAliveHttpsClient(ip, hostname, ca_path, timeout=60.0)
        t0 = time.monotonic()
        try:
            st, hdrs, res = c.rpc("esp_cockpit.auth.login", {"password": password}, f"td-login-{idx}", keep_alive=False)
            dt = (time.monotonic() - t0) * 1000.0
            ok = (st == 200 and res is not None and "result" in res)
            new_cookie = parse_cookie(hdrs.get("set-cookie", "")) if ok else ""
            with lock:
                login_results.append({"idx": idx, "status": st, "ok": ok, "ms": round(dt, 1), "cookie": new_cookie})
        except Exception as e:
            with lock:
                login_results.append({"idx": idx, "status": 0, "ok": False, "err": str(e)})
        finally:
            c.close()

    h_threads = [threading.Thread(target=healthy_reader, args=(i, healthy[i]), daemon=True) for i in range(4)]
    for th in h_threads:
        th.start()

    # Fast 10 Hz dual-path push to saturate slow client's TCP window & notification budget.
    con.send_cmd("PUSH_START 100")
    time.sleep(1.0)
    kdf_threads = [threading.Thread(target=kdf_login_worker, args=(i,)) for i in range(2)]
    for th in kdf_threads:
        th.start()
    for th in kdf_threads:
        th.join()

    # Stop server push first so probing slow's finite kernel RX buffer cannot relieve
    # backpressure during the burst.
    time.sleep(0.5)
    con.send_cmd("PUSH_STOP")
    time.sleep(0.2)

    slow_closed = False
    slow_detail = "still_open"
    slow.sock.settimeout(0.5)
    for _ in range(512):
        try:
            op, data = slow.recv_frame(timeout=0.5)
            if op == 0x8:
                slow_closed = True
                slow_detail = "ws_close"
                break
            if op == 0x1 and b"subscription.terminated" in data:
                slow_closed = True
                slow_detail = "terminated"
                break
        except (TimeoutError, socket.timeout):
            break
        except (EOFError, OSError):
            slow_closed = True
            slow_detail = "tcp_closed"
            break

    # If the server closed slow while peer's TCP window was 0, lwIP FIN_WAIT_1 persist
    # backoff may delay FIN. Sending a WS Ping elicits an immediate TCP RST/EOF if closed,
    # or a WS Pong (0xA) if the server wrongly kept the slow connection alive.
    if not slow_closed:
        try:
            slow.send_ping(b"probe")
            for _ in range(16):
                op, data = slow.recv_frame(timeout=3.0)
                if op == 0x8:
                    slow_closed = True
                    slow_detail = "ws_close"
                    break
                if op == 0x1 and b"subscription.terminated" in data:
                    slow_closed = True
                    slow_detail = "terminated"
                    break
                if op == 0xA:
                    slow_closed = False
                    slow_detail = "still_alive_pong"
                    break
        except (TimeoutError, socket.timeout):
            slow_closed = False
            slow_detail = "still_open_timeout"
        except (EOFError, OSError):
            slow_closed = True
            slow_detail = "tcp_closed_after_probe"
    stop_evt.set()
    slow.close()
    for w in healthy:
        w.close()
    for th in h_threads:
        th.join(timeout=5.0)

    # Fresh reconnect check using one of the newly issued login cookies.
    reconnect_ok = False
    new_cookies = [r["cookie"] for r in login_results if r.get("cookie")]
    if new_cookies:
        try:
            w_new = StressWsClient(ip, hostname, ca_path, new_cookies[0], timeout=10.0)
            w_new.subscribe_two_paths("td-reconn")
            w_new.close()
            reconnect_ok = True
        except Exception:
            reconnect_ok = False

    # Clean up cookie strings before saving JSON.
    sanitized_logins = [{k: v for k, v in r.items() if k != "cookie"} for r in login_results]
    out = {
        "slow_client_isolated": slow_closed,
        "slow_detail": slow_detail,
        "healthy_msgs": healthy_msgs,
        "healthy_drops": healthy_drops,
        "kdf_logins": sanitized_logins,
        "reconnect_ok": reconnect_ok,
    }
    print(f"  {out}")
    return out


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="/dev/ttyACM0")
    ap.add_argument("--hostname", default="esp-cockpit-e2e.local")
    ap.add_argument("--ca-cert", default="main/certs/ca_cert.pem")
    ap.add_argument("--duration-sec", type=int, default=1800)
    ap.add_argument("--config-name", default="config_b_eth")
    ap.add_argument("--password", default="Stress-Pass!2026#A")
    ap.add_argument("--test-d-only", action="store_true")
    ap.add_argument("--test-d-rounds", type=int, default=1)
    ap.add_argument("--settle-sec", type=int, default=10)
    ap.add_argument("--reset-on-start", action="store_true")
    ap.add_argument("--save-serial", default=None)
    ap.add_argument("--save-json", default=None)
    args = ap.parse_args()

    con = SerialConsole(args.port)
    summary: dict[str, Any] = {
        "config": args.config_name,
        "duration_sec": args.duration_sec,
        "test_d_only": args.test_d_only,
        "test_d_rounds": args.test_d_rounds,
        "settle_sec": args.settle_sec,
    }
    try:
        if args.reset_on_start:
            print(f"[STRESS] Resetting board to capture clean boot banner...")
            con.ser.dtr = False
            con.ser.rts = True
            time.sleep(0.15)
            con.ser.rts = False
            time.sleep(1.5)
        print(f"[STRESS] Waiting for device READY ({args.config_name})...")
        base = None
        for _ in range(30):
            try:
                p = con.ping(timeout=2.0)
                if p["ip"] != "0.0.0.0" and p["state"] == 4:
                    base = p
                    break
            except Exception:
                time.sleep(0.5)
        assert base is not None, "Device did not reach STATE_READY (4) with IP"
        ip = base["ip"]
        summary["baseline_heap"] = base
        print(f"  READY: {base}")

        auth_client = KeepAliveHttpsClient(ip, args.hostname, args.ca_cert, timeout=45.0)
        if base["admin"] == 0:
            m = con.mark()
            con.send_cmd("INIT_OPEN")
            con.wait_for(r"\[E2E-CMD\] INIT_OPEN err=0x0", since=m, timeout=5.0)
            st, hdrs, res = auth_client.rpc("esp_cockpit.auth.initialize", {"password": args.password}, "init-1", keep_alive=False)
        else:
            st, hdrs, res = auth_client.rpc("esp_cockpit.auth.login", {"password": args.password}, "login-1", keep_alive=False)
        assert st == 200 and res and "result" in res, f"Auth failed: st={st} res={res}"
        cookie = parse_cookie(hdrs["set-cookie"])
        csrf = res["result"]["csrfToken"]

        st, _, caps_res = auth_client.rpc("esp_cockpit.capabilities.get", None, "caps-1", cookie=cookie, csrf=csrf, keep_alive=False)
        assert st == 200 and caps_res and "result" in caps_res, f"capabilities failed: {st} {caps_res}"
        summary["limits"] = caps_res["result"]["limits"]
        auth_client.close()

        if args.test_d_only:
            ok_a = True
            ok_b = True
            ok_c = True
            post_c_heap = con.ping()
        else:
            summary["test_a_tls_burst"] = run_test_a_tls_burst(ip, args.hostname, args.ca_cert, cookie, csrf)
            summary["test_b_http_burst"] = run_test_b_http_burst(ip, args.hostname, args.ca_cert, cookie, csrf)
            summary["test_c_sustained"] = run_test_c_sustained(con, ip, args.hostname, args.ca_cert, cookie, csrf, args.duration_sec)
            post_c_heap = summary["test_c_sustained"]["post_heap"]
            ok_a = summary["test_a_tls_burst"]["ok"] == 5 and summary["test_a_tls_burst"]["fail"] == 0
            ok_b = (
                summary["test_b_http_burst"]["fail"] == 0
                and summary["test_b_http_burst"]["ok"] == 50
                and summary["test_b_http_burst"]["http_503"] == 0
            )
            ok_c = (
                summary["test_c_sustained"]["http_fail"] == 0
                and sum(summary["test_c_sustained"]["ws_drops_per_client"]) == 0
                and summary["test_c_sustained"]["ws_seq_errors"] == 0
                and summary["test_c_sustained"]["ws_msgs_total"] > 0
            )

        settle_offsets = sorted({0, 2, 5, max(0, args.settle_sec)})
        test_d_runs: list[dict[str, Any]] = []
        active_cookie = cookie
        for r_idx in range(1, max(1, args.test_d_rounds) + 1):
            # Re-login if we need a fresh session cookie after earlier rounds rotated sessions.
            if r_idx > 1:
                c_rel = KeepAliveHttpsClient(ip, args.hostname, args.ca_cert, timeout=45.0)
                st_r, hdrs_r, res_r = c_rel.rpc("esp_cockpit.auth.login", {"password": args.password}, f"td-rel-{r_idx}", keep_alive=False)
                c_rel.close()
                if st_r == 200 and res_r and "result" in res_r:
                    active_cookie = parse_cookie(hdrs_r["set-cookie"])
            print(f"[TEST D] Round {r_idx}/{max(1, args.test_d_rounds)}")
            td = run_test_d_backpressure_and_kdf(con, ip, args.hostname, args.ca_cert, active_cookie, args.password)
            settle_samples: list[dict[str, Any]] = []
            t_end = time.monotonic()
            for off in settle_offsets:
                wait = (t_end + off) - time.monotonic()
                if wait > 0:
                    time.sleep(wait)
                hp = con.ping()
                settle_samples.append({
                    "offset_s": off,
                    "free_int": hp["free_int"],
                    "free_psram": hp["free_psram"],
                    "min_int": hp["min_int"],
                    "min_psram": hp["min_psram"],
                })
                print(f"  [TEST D r{r_idx} +{off}s] free_int={hp['free_int']} min_int={hp['min_int']} free_psram={hp['free_psram']}")
            td["settle_samples"] = settle_samples
            td["settled_heap"] = settle_samples[-1]
            test_d_runs.append(td)

        summary["test_d_backpressure_kdf"] = test_d_runs[0]
        if len(test_d_runs) > 1:
            summary["test_d_rounds_detail"] = test_d_runs

        final_heap = con.ping()
        summary["final_heap"] = final_heap
        summary["fatal_serial_errors"] = con.fatal_count()
        with con.lock:
            ctrl_full_count = sum(1 for ln in con.lines if "ctrl socket queue full" in ln)
        summary["ctrl_queue_full_count"] = ctrl_full_count
        print(f"[FINAL HEAP] {final_heap} | fatal_serial_errors={summary['fatal_serial_errors']} | ctrl_queue_full={ctrl_full_count}")

        ok_d = all(
            td["slow_client_isolated"]
            and all(r["ok"] for r in td["kdf_logins"])
            and sum(td["healthy_drops"]) == 0
            and td["reconnect_ok"]
            for td in test_d_runs
        )
        ok_fatal = summary["fatal_serial_errors"] == 0
        ok_ctrl = (ctrl_full_count == 0)

        # Allow <= 4096 B internal SRAM delta for bounded NVS HashListBlock audit ring growth.
        heap_tol = 4096
        ok_heap = (
            final_heap["free_int"] >= post_c_heap["free_int"] - heap_tol
            and abs(final_heap["free_psram"] - post_c_heap["free_psram"]) <= heap_tol
        )
        if not args.test_d_only:
            ok_heap = ok_heap and (post_c_heap["free_int"] >= base["free_int"] - heap_tol)
        if len(test_d_runs) > 1:
            r1_int = test_d_runs[0]["settled_heap"]["free_int"]
            rn_int = test_d_runs[-1]["settled_heap"]["free_int"]
            ok_heap = ok_heap and (rn_int >= r1_int - heap_tol)

        summary["verdict"] = {
            "test_a_ok": ok_a,
            "test_b_ok": ok_b,
            "test_c_ok": ok_c,
            "test_d_ok": ok_d,
            "no_fatal_serial": ok_fatal,
            "no_ctrl_queue_full": ok_ctrl,
            "heap_no_leak_ok": ok_heap,
            "overall_pass": ok_a and ok_b and ok_c and ok_d and ok_fatal and ok_ctrl and ok_heap,
        }
        print(f"\n=== VERDICT: {summary['verdict']} ===")

        if args.save_json:
            with open(args.save_json, "w", encoding="utf-8") as f:
                json.dump(summary, f, indent=2)
        if args.save_serial:
            with con.lock:
                txt = "\n".join(con.lines) + "\n"
            with open(args.save_serial, "w", encoding="utf-8") as f:
                f.write(txt)
        return 0 if summary["verdict"]["overall_pass"] else 1
    finally:
        try:
            con.send_cmd("PUSH_STOP")
        except Exception:
            pass
        if args.save_serial:
            with con.lock:
                txt = "\n".join(con.lines) + "\n"
            with open(args.save_serial, "w", encoding="utf-8") as f:
                f.write(txt)
        con.close()


if __name__ == "__main__":
    sys.exit(main())
