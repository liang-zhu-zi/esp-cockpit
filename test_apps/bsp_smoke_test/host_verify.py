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


def check_recovery_host_binding(recovery_ip: str) -> None:
    """Verify SoftAP recovery HTTP server accepts exact Host and rejects spoofed Host."""
    print(f"=== Case 4 Recovery SoftAP HTTP check ({recovery_ip}) ===")
    def raw_get(host_hdr: str) -> str:
        with socket.create_connection((recovery_ip, 80), timeout=5) as sock:
            sock.sendall(
                f"GET / HTTP/1.1\r\nHost: {host_hdr}\r\nConnection: close\r\n\r\n".encode("ascii")
            )
            data = sock.recv(1024).decode("ascii", "replace")
            return data.split("\r\n", 1)[0]

    ok_line = raw_get(recovery_ip)
    bad_line = raw_get("evil.example")
    print(f"Host: {recovery_ip} -> {ok_line}")
    print(f"Host: evil.example -> {bad_line}")
    if " 200 " not in ok_line:
        raise RuntimeError(f"Expected 200 for valid Host, got: {ok_line}")
    if " 403 " not in bad_line:
        raise RuntimeError(f"Expected 403 for spoofed Host, got: {bad_line}")


def run_case3_sustained_ping_and_echo(ip: str, duration_s: int, echo_port: int = 7000) -> dict:
    """Run sustained high-rate ping and TCP echo verification in parallel."""
    print(f"=== Case 3 sustained Ping + TCP echo ({duration_s}s, port={echo_port}) ===")
    ping_out: list[str] = []
    ping_rc = [1]

    def run_ping() -> None:
        p = subprocess.run(
            ["ping", "-i", "0.2", "-w", str(duration_s), ip],
            text=True,
            capture_output=True,
        )
        ping_rc[0] = p.returncode
        ping_out.append((p.stdout + "\n" + p.stderr).strip())

    pt = threading.Thread(target=run_ping, daemon=True)
    pt.start()

    frames = 0
    total_bytes = 0
    echo_errors = 0
    t_start = time.monotonic()
    deadline = t_start + duration_s
    payload = os.urandom(1024)
    try:
        with socket.create_connection((ip, echo_port), timeout=10) as sock:
            sock.settimeout(10.0)
            sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            seq = 0
            while time.monotonic() < deadline:
                seq_hdr = struct.pack("!I", seq)
                msg = seq_hdr + payload[4:]
                sock.sendall(msg)
                recvd = bytearray()
                while len(recvd) < len(msg):
                    chunk = sock.recv(len(msg) - len(recvd))
                    if not chunk:
                        raise ConnectionError("TCP echo EOF")
                    recvd.extend(chunk)
                if bytes(recvd) != msg:
                    echo_errors += 1
                    raise RuntimeError(f"TCP echo mismatch at frame {seq}")
                frames += 1
                total_bytes += len(msg)
                seq += 1
                time.sleep(0.05)
    except Exception as exc:
        echo_errors += 1
        print(f"TCP echo ERROR: {exc}")

    elapsed = time.monotonic() - t_start
    pt.join(timeout=duration_s + 10)
    ping_summary = "\n".join(ping_out[-1].splitlines()[-4:]) if ping_out else "no ping output"
    print(ping_summary)
    print(
        f"TCP echo result: duration={elapsed:.1f}s frames={frames} "
        f"bytes={total_bytes} throughput_kbps={total_bytes * 8 / max(elapsed, 0.001) / 1000:.1f} "
        f"errors={echo_errors}"
    )
    loss_ok = " 0% packet loss" in (ping_out[-1] if ping_out else "")
    return {
        "ping_rc": ping_rc[0],
        "loss_zero": loss_ok,
        "frames": frames,
        "bytes": total_bytes,
        "echo_errors": echo_errors,
    }


def check_eth_port80_refused(ip: str) -> None:
    print(f"=== Case 4 Ethernet port-80 isolation check ({ip}:80) ===")
    try:
        with socket.create_connection((ip, 80), timeout=3):
            raise RuntimeError(f"SECURITY FAIL: {ip}:80 unexpectedly accepted connection!")
    except ConnectionRefusedError as exc:
        print(f"PASS: {ip}:80 refused ({exc})")


def run_lru_stress(ip: str, count: int) -> None:
    """Open > max_open_sockets concurrent short HTTPS requests while WSS runs."""
    print(f"=== Case 6 LRU stress ({count} concurrent HTTPS requests) ===")
    ok = 0
    fail = 0
    with concurrent.futures.ThreadPoolExecutor(max_workers=count) as ex:
        futs = [ex.submit(fetch_async_once, ip) for _ in range(count)]
        for f in futs:
            try:
                status, _, _ = f.result()
                if status == 200:
                    ok += 1
                else:
                    fail += 1
            except Exception as exc:
                fail += 1
                print(f"LRU stress req error: {exc}")
    print(f"LRU stress result: ok={ok} fail={fail}")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--ip", required=True, help="Board Ethernet/Wi-Fi IP")
    parser.add_argument("--ping-count", type=int, default=20)
    parser.add_argument("--ws-duration", type=int, default=25)
    parser.add_argument("--http-bursts", type=int, default=10)
    parser.add_argument(
        "--lru-stress",
        type=int,
        default=0,
        help="Optional concurrent short HTTPS requests (> max_open_sockets=12) during WSS",
    )
    parser.add_argument(
        "--recovery-ip",
        default="",
        help="Optional SoftAP recovery IP (e.g. 192.168.4.1) to check Host 200/403",
    )
    parser.add_argument(
        "--tcp-loopback-duration",
        type=int,
        default=0,
        help="Optional duration (seconds) for sustained Case 3 Ping + TCP echo loopback",
    )
    parser.add_argument(
        "--check-eth-port80-refused",
        action="store_true",
        help="Only verify <ip>:80 refuses TCP connections and exit",
    )
    args = parser.parse_args()

    if args.check_eth_port80_refused:
        check_eth_port80_refused(args.ip)
        return

    if args.recovery_ip:
        check_recovery_host_binding(args.recovery_ip)
        return

    if args.tcp_loopback_duration > 0:
        c3 = run_case3_sustained_ping_and_echo(args.ip, args.tcp_loopback_duration)
        if not c3["loss_zero"] or c3["echo_errors"] > 0 or c3["frames"] == 0:
            raise SystemExit(1)
    else:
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

    if args.lru_stress > 0:
        run_lru_stress(args.ip, args.lru_stress)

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
