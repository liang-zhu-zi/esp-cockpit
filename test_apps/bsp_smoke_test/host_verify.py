#!/usr/bin/env python3
"""Host-side verifier for BSP Smoke Test Case 3 (Ping) and Case 6 (5+5 WSS + Async HTTPS)."""

import argparse
import base64
import concurrent.futures
import json
import os
import socket
import ssl
import struct
import subprocess
import threading
import time
import urllib.request


def make_ssl_ctx() -> ssl.SSLContext:
    ctx = ssl.create_default_context()
    ctx.check_hostname = False
    ctx.verify_mode = ssl.CERT_NONE
    return ctx


def fetch_stats(ip: str) -> dict:
    req = urllib.request.Request(f"https://{ip}/stats")
    with urllib.request.urlopen(req, context=make_ssl_ctx(), timeout=5) as resp:
        return json.loads(resp.read().decode("utf-8"))


def fetch_async_once(ip: str) -> tuple[int, float, str]:
    t0 = time.monotonic()
    req = urllib.request.Request(f"https://{ip}/async", headers={"Connection": "close"})
    with urllib.request.urlopen(req, context=make_ssl_ctx(), timeout=10) as resp:
        body = resp.read().decode("utf-8")
        return resp.status, (time.monotonic() - t0) * 1000.0, body


def recv_exact(sock: ssl.SSLSocket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise ConnectionError("EOF from WebSocket server")
        buf.extend(chunk)
    return bytes(buf)


def ws_worker(ip: str, idx: int, stop_event: threading.Event, result: dict) -> None:
    key = base64.b64encode(os.urandom(16)).decode("ascii")
    ctx = make_ssl_ctx()
    raw = socket.create_connection((ip, 443), timeout=10)
    tls = ctx.wrap_socket(raw, server_hostname=ip)
    tls.settimeout(5.0)
    req = (
        f"GET /ws HTTP/1.1\r\n"
        f"Host: {ip}\r\n"
        f"Upgrade: websocket\r\n"
        f"Connection: Upgrade\r\n"
        f"Sec-WebSocket-Key: {key}\r\n"
        f"Sec-WebSocket-Version: 13\r\n\r\n"
    ).encode("ascii")
    tls.sendall(req)

    hdr = bytearray()
    while b"\r\n\r\n" not in hdr:
        chunk = tls.recv(1024)
        if not chunk:
            raise ConnectionError("Handshake EOF")
        hdr.extend(chunk)
    first_line = hdr.split(b"\r\n", 1)[0].decode("ascii", "replace")
    if "101" not in first_line:
        raise RuntimeError(f"WS[{idx}] bad handshake: {first_line}")

    msgs = 0
    try:
        while not stop_event.is_set():
            try:
                b0, b1 = recv_exact(tls, 2)
            except socket.timeout:
                continue
            opcode = b0 & 0x0F
            length = b1 & 0x7F
            if length == 126:
                length = struct.unpack("!H", recv_exact(tls, 2))[0]
            elif length == 127:
                length = struct.unpack("!Q", recv_exact(tls, 8))[0]
            payload = recv_exact(tls, length) if length > 0 else b""
            if opcode == 0x8:
                raise ConnectionError(f"WS[{idx}] server closed connection")
            if opcode == 0x1:
                msgs += 1
    finally:
        result[idx] = msgs
        try:
            tls.close()
        except OSError:
            pass


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--ip", required=True, help="Board Ethernet IP")
    parser.add_argument("--ping-count", type=int, default=20)
    parser.add_argument("--ws-duration", type=int, default=25)
    parser.add_argument("--http-bursts", type=int, default=10)
    args = parser.parse_args()

    print(f"=== Case 3 Ping check ({args.ping_count} packets) ===")
    p = subprocess.run(["ping", "-c", str(args.ping_count), "-i", "0.2", args.ip], text=True, capture_output=True)
    print(p.stdout.strip())
    if p.returncode != 0:
        print(p.stderr.strip())

    print("=== Case 6 Stats BEFORE ===")
    stats_before = fetch_stats(args.ip)
    print(json.dumps(stats_before))

    print("=== Case 6: 5x TLS handshake burst ===")
    t0 = time.monotonic()
    with concurrent.futures.ThreadPoolExecutor(max_workers=5) as ex:
        futs = [ex.submit(fetch_async_once, args.ip) for _ in range(5)]
        res = [f.result() for f in futs]
    print(f"5x concurrent HTTPS+TLS burst finished in {(time.monotonic() - t0)*1000:.1f} ms: "
          f"statuses={[r[0] for r in res]}")

    print(f"=== Case 6: 5x persistent WSS ({args.ws_duration}s) + {args.http_bursts}x 5-way async HTTP bursts ===")
    stop_event = threading.Event()
    ws_counts: dict[int, int] = {}
    ws_errors: list[str] = []

    def run_ws(i: int) -> None:
        try:
            ws_worker(args.ip, i, stop_event, ws_counts)
        except Exception as exc:
            ws_errors.append(f"WS[{i}]: {exc}")

    threads = [threading.Thread(target=run_ws, args=(i,), daemon=True) for i in range(5)]
    for t in threads:
        t.start()

    time.sleep(2.0)
    ok_total = 0
    fail_total = 0
    latencies: list[float] = []
    start = time.monotonic()
    for burst in range(1, args.http_bursts + 1):
        with concurrent.futures.ThreadPoolExecutor(max_workers=5) as ex:
            futs = [ex.submit(fetch_async_once, args.ip) for _ in range(5)]
            for f in futs:
                try:
                    status, ms, _ = f.result()
                    if status == 200:
                        ok_total += 1
                        latencies.append(ms)
                    else:
                        fail_total += 1
                except Exception as exc:
                    fail_total += 1
                    print(f"Burst {burst} HTTP error: {exc}")
        time.sleep(1.0)

    rem = args.ws_duration - (time.monotonic() - start)
    if rem > 0:
        time.sleep(rem)
    stop_event.set()
    for t in threads:
        t.join(timeout=5)

    stats_after = fetch_stats(args.ip)
    print("=== Case 6 RESULTS ===")
    print(f"WSS messages per client: {ws_counts}")
    print(f"WSS errors: {ws_errors}")
    print(f"Async HTTP bursts: ok={ok_total} fail={fail_total} "
          f"avg_ms={sum(latencies)/len(latencies):.1f} max_ms={max(latencies):.1f}" if latencies else f"Async HTTP ok={ok_total} fail={fail_total}")
    print("Stats AFTER:", json.dumps(stats_after))

    if ws_errors or fail_total > 0 or len(ws_counts) != 5 or any(v == 0 for v in ws_counts.values()):
        raise SystemExit(1)


if __name__ == "__main__":
    main()
