#!/usr/bin/env python3
"""Host-side verifier for BSP Smoke Test Gate 2 (Cases 3, 4, 6, 7)."""

import argparse
import base64
import concurrent.futures
import datetime
import json
import os
import socket
import ssl
import struct
import subprocess
import threading
import time
import urllib.request


def log(msg: str) -> None:
    ts = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    print(f"[{ts}] {msg}", flush=True)


def make_ssl_ctx(min_ver=None, max_ver=None, ciphers: str | None = None) -> ssl.SSLContext:
    ctx = ssl.create_default_context()
    ctx.check_hostname = False
    ctx.verify_mode = ssl.CERT_NONE
    if min_ver is not None:
        ctx.minimum_version = min_ver
    if max_ver is not None:
        ctx.maximum_version = max_ver
    if ciphers is not None:
        ctx.set_ciphers(ciphers)
    return ctx


def fetch_stats(ip: str) -> dict:
    req = urllib.request.Request(f"https://{ip}/stats", headers={"Connection": "close"})
    with urllib.request.urlopen(req, context=make_ssl_ctx(), timeout=5) as resp:
        return json.loads(resp.read().decode("utf-8"))


def fetch_async_once(ip: str) -> tuple[int, float, str]:
    t0 = time.monotonic()
    req = urllib.request.Request(f"https://{ip}/async", headers={"Connection": "close"})
    with urllib.request.urlopen(req, context=make_ssl_ctx(), timeout=15) as resp:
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


def send_ws_client_frame(sock: ssl.SSLSocket, opcode: int, payload: bytes = b"") -> None:
    mask = os.urandom(4)
    length = len(payload)
    header = bytearray([0x80 | (opcode & 0x0F)])
    if length < 126:
        header.append(0x80 | length)
    elif length < 65536:
        header.append(0x80 | 126)
        header.extend(struct.pack("!H", length))
    else:
        header.append(0x80 | 127)
        header.extend(struct.pack("!Q", length))
    header.extend(mask)
    masked = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
    sock.sendall(bytes(header) + masked)


def raw_ws_upgrade(ip: str, origin: str | None, cookie: str | None) -> tuple[str, ssl.SSLSocket]:
    key = base64.b64encode(os.urandom(16)).decode("ascii")
    ctx = make_ssl_ctx()
    raw = socket.create_connection((ip, 443), timeout=10)
    tls = ctx.wrap_socket(raw, server_hostname=ip)
    tls.settimeout(5.0)
    lines = [
        "GET /ws HTTP/1.1",
        f"Host: {ip}",
        "Upgrade: websocket",
        "Connection: Upgrade",
        f"Sec-WebSocket-Key: {key}",
        "Sec-WebSocket-Version: 13",
    ]
    if origin is not None:
        lines.append(f"Origin: {origin}")
    if cookie is not None:
        lines.append(f"Cookie: {cookie}")
    tls.sendall(("\r\n".join(lines) + "\r\n\r\n").encode("ascii"))

    hdr = bytearray()
    while b"\r\n\r\n" not in hdr:
        chunk = tls.recv(1024)
        if not chunk:
            break
        hdr.extend(chunk)
    first_line = hdr.split(b"\r\n", 1)[0].decode("ascii", "replace") if hdr else "EOF"
    return first_line, tls


def check_tls_and_ciphers(ip: str) -> None:
    log("=== Case 6 TLS 1.3 & Frozen Cipher Whitelist Check ===")
    # 1. Default negotiation must select TLSv1.3
    ctx_auto = make_ssl_ctx()
    with socket.create_connection((ip, 443), timeout=10) as raw:
        with ctx_auto.wrap_socket(raw, server_hostname=ip) as tls:
            ver13 = tls.version()
            cip13 = tls.cipher()
    log(f"TLS default negotiation: version={ver13} cipher={cip13}")
    if ver13 != "TLSv1.3":
        raise RuntimeError(f"Expected TLSv1.3 negotiation, got {ver13} ({cip13})")

    # 2. Forced TLSv1.2 must negotiate an ECDHE-ECDSA AEAD cipher
    ctx_12 = make_ssl_ctx(min_ver=ssl.TLSVersion.TLSv1_2, max_ver=ssl.TLSVersion.TLSv1_2)
    with socket.create_connection((ip, 443), timeout=10) as raw:
        with ctx_12.wrap_socket(raw, server_hostname=ip) as tls:
            ver12 = tls.version()
            cip12 = tls.cipher()
    log(f"TLS forced 1.2 negotiation: version={ver12} cipher={cip12}")
    if ver12 != "TLSv1.2" or not cip12 or "ECDHE-ECDSA" not in cip12[0]:
        raise RuntimeError(f"Expected TLSv1.2 ECDHE-ECDSA cipher, got {ver12} ({cip12})")

    # 3. Weak non-AEAD ciphers (both RSA and ECDSA) must be rejected by ciphersuites_list
    for bad_cipher in ("AES128-SHA:@SECLEVEL=0", "ECDHE-ECDSA-AES128-SHA:@SECLEVEL=0"):
        rejected = False
        try:
            ctx_bad = make_ssl_ctx(
                min_ver=ssl.TLSVersion.TLSv1_2,
                max_ver=ssl.TLSVersion.TLSv1_2,
                ciphers=bad_cipher,
            )
            with socket.create_connection((ip, 443), timeout=5) as raw:
                with ctx_bad.wrap_socket(raw, server_hostname=ip):
                    pass
        except (ssl.SSLError, OSError) as exc:
            rejected = True
            log(f"TLS weak cipher {bad_cipher} rejected as expected: {exc}")
        if not rejected:
            raise RuntimeError(f"SECURITY FAIL: server accepted weak cipher {bad_cipher}")


def check_ws_pre_handshake_and_ping(ip: str) -> None:
    log("=== Case 6 ws_pre_handshake_cb (403/401/101) + Ping/Pong Check ===")
    # Missing Origin -> 403
    line, s = raw_ws_upgrade(ip, origin=None, cookie="smoke_auth=1")
    s.close()
    log(f"WS no-Origin -> {line}")
    if " 403 " not in line:
        raise RuntimeError(f"Expected 403 for missing Origin, got {line}")

    # Valid Origin, missing Cookie -> 401
    line, s = raw_ws_upgrade(ip, origin=f"https://{ip}", cookie=None)
    s.close()
    log(f"WS no-Cookie -> {line}")
    if " 401 " not in line:
        raise RuntimeError(f"Expected 401 for missing Cookie, got {line}")

    # Valid Origin + Cookie -> 101 + Ping/Pong
    line, s = raw_ws_upgrade(ip, origin=f"https://{ip}", cookie="smoke_auth=1")
    log(f"WS valid-auth -> {line}")
    if " 101 " not in line:
        s.close()
        raise RuntimeError(f"Expected 101 for valid WS auth, got {line}")
    try:
        nonce = b"gate2ping"
        send_ws_client_frame(s, 0x9, nonce)
        got_pong = False
        deadline = time.monotonic() + 5.0
        while time.monotonic() < deadline and not got_pong:
            b0, b1 = recv_exact(s, 2)
            opcode = b0 & 0x0F
            length = b1 & 0x7F
            if length == 126:
                length = struct.unpack("!H", recv_exact(s, 2))[0]
            elif length == 127:
                length = struct.unpack("!Q", recv_exact(s, 8))[0]
            payload = recv_exact(s, length) if length > 0 else b""
            if opcode == 0xA and payload == nonce:
                got_pong = True
        if not got_pong:
            raise RuntimeError("Did not receive matching WS Pong frame")
        log("WS Ping/Pong echo: PASS")
        send_ws_client_frame(s, 0x8, b"\x03\xe8")
    finally:
        s.close()


def check_mdns_query(hostname: str, expected_ip: str) -> None:
    log(f"=== Case 7 mDNS A-record check ({hostname} -> {expected_ip}) ===")
    # Build minimal DNS query packet for A record (IN class, unicast response bit clear)
    txid = b"\x00\x00"
    flags = b"\x00\x00"
    counts = struct.pack("!HHHH", 1, 0, 0, 0)
    qname = b"".join(bytes([len(p)]) + p.encode("ascii") for p in hostname.strip(".").split(".")) + b"\x00"
    question = qname + struct.pack("!HH", 1, 1)
    pkt = txid + flags + counts + question

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind(("", 0))
    sock.settimeout(3.0)
    sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 255)
    found_ips: list[str] = []
    try:
        for _ in range(3):
            sock.sendto(pkt, ("224.0.0.251", 5353))
            deadline = time.monotonic() + 2.0
            while time.monotonic() < deadline:
                try:
                    data, addr = sock.recvfrom(2048)
                except socket.timeout:
                    break
                if len(data) < 12:
                    continue
                _, _, qdcount, ancount, nscount, arcount = struct.unpack("!HHHHHH", data[:12])
                if addr[0] == expected_ip and (ancount + arcount) > 0:
                    # Scan for raw 4-byte expected IPv4 address inside A record RDATA
                    raw_ip = socket.inet_aton(expected_ip)
                    if raw_ip in data:
                        found_ips.append(addr[0])
                        break
            if found_ips:
                break
    finally:
        sock.close()
    if expected_ip not in found_ips:
        raise RuntimeError(f"mDNS query for {hostname} did not return {expected_ip} (found={found_ips})")
    log(f"mDNS PASS: {hostname} resolved to {expected_ip}")


def ws_worker(ip: str, idx: int, stop_event: threading.Event, result: dict) -> None:
    line, tls = raw_ws_upgrade(ip, origin=f"https://{ip}", cookie="smoke_auth=1")
    if "101" not in line:
        tls.close()
        raise RuntimeError(f"WS[{idx}] bad handshake: {line}")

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
        try:
            send_ws_client_frame(tls, 0x8, b"\x03\xe8")
        except OSError:
            pass
    finally:
        result[idx] = msgs
        try:
            tls.close()
        except OSError:
            pass


def check_recovery_host_binding(recovery_ip: str) -> None:
    log(f"=== Case 4 Recovery SoftAP HTTP check ({recovery_ip}) ===")

    def raw_get(host_hdr: str) -> str:
        with socket.create_connection((recovery_ip, 80), timeout=5) as sock:
            sock.sendall(
                f"GET / HTTP/1.1\r\nHost: {host_hdr}\r\nConnection: close\r\n\r\n".encode("ascii")
            )
            data = sock.recv(1024).decode("ascii", "replace")
            return data.split("\r\n", 1)[0]

    ok_line = raw_get(recovery_ip)
    bad_line = raw_get("evil.example")
    log(f"Host: {recovery_ip} -> {ok_line}")
    log(f"Host: evil.example -> {bad_line}")
    if " 200 " not in ok_line:
        raise RuntimeError(f"Expected 200 for valid Host, got: {ok_line}")
    if " 403 " not in bad_line:
        raise RuntimeError(f"Expected 403 for spoofed Host, got: {bad_line}")


def run_case3_sustained_ping_and_echo(ip: str, duration_s: int, echo_port: int = 7000, sleep_s: float = 0.002) -> dict:
    log(f"=== Case 3 sustained Ping + TCP echo ({duration_s}s, port={echo_port}, sleep={sleep_s}s) ===")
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
                msg = struct.pack("!I", seq) + payload[4:]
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
                if sleep_s > 0:
                    time.sleep(sleep_s)
    except Exception as exc:
        echo_errors += 1
        log(f"TCP echo ERROR: {exc}")

    elapsed = time.monotonic() - t_start
    pt.join(timeout=duration_s + 10)
    ping_summary = "\n".join(ping_out[-1].splitlines()[-4:]) if ping_out else "no ping output"
    log(ping_summary)
    log(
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
    log(f"=== Case 4 Ethernet port-80 isolation check ({ip}:80) ===")
    try:
        with socket.create_connection((ip, 80), timeout=3):
            raise RuntimeError(f"SECURITY FAIL: {ip}:80 unexpectedly accepted connection!")
    except ConnectionRefusedError as exc:
        log(f"PASS: {ip}:80 refused ({exc})")


def run_lru_stress(ip: str, count: int) -> tuple[int, int]:
    log(f"=== Case 6 async burst stress ({count} concurrent /async requests) ===")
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
                log(f"Async stress req error: {exc}")
    log(f"Async stress result: ok={ok} fail={fail}")
    return ok, fail


def recv_http_response(sock: ssl.SSLSocket) -> bytes:
    """Read a complete HTTP/1.1 response (headers + full Content-Length body) so Keep-Alive framing stays clean."""
    buf = bytearray()
    while b"\r\n\r\n" not in buf:
        chunk = sock.recv(4096)
        if not chunk:
            break
        buf.extend(chunk)
    hdr_end = buf.find(b"\r\n\r\n")
    if hdr_end < 0:
        return bytes(buf)
    header_bytes = bytes(buf[:hdr_end])
    body_start = hdr_end + 4
    content_length = 0
    for line in header_bytes.split(b"\r\n")[1:]:
        if line.lower().startswith(b"content-length:"):
            content_length = int(line.split(b":", 1)[1].strip())
            break
    while len(buf) - body_start < content_length:
        chunk = sock.recv(4096)
        if not chunk:
            break
        buf.extend(chunk)
    return bytes(buf)


def run_keepalive_lru_saturation(ip: str, count: int) -> dict:
    """Hold > max_open_sockets Keep-Alive TLS sockets open while 5 WSS clients stay connected."""
    log(f"=== Case 6 TRUE Keep-Alive LRU saturation ({count} persistent HTTP keep-alive + 5 WSS) ===")
    sockets: list[ssl.SSLSocket] = []
    errors = 0
    ctx = make_ssl_ctx()
    lock = threading.Lock()

    def open_and_hold(i: int) -> None:
        nonlocal errors
        try:
            raw = socket.create_connection((ip, 443), timeout=10)
            tls = ctx.wrap_socket(raw, server_hostname=ip)
            tls.settimeout(5.0)
            req = f"GET /keepalive HTTP/1.1\r\nHost: {ip}\r\nConnection: keep-alive\r\n\r\n".encode("ascii")
            tls.sendall(req)
            resp = recv_http_response(tls)
            if b"200 OK" not in resp:
                raise RuntimeError(f"KA[{i}] unexpected response: {resp[:80]!r}")
            with lock:
                sockets.append(tls)
        except Exception as exc:
            with lock:
                errors += 1
            log(f"KA[{i}] error: {exc}")

    threads = [threading.Thread(target=open_and_hold, args=(i,)) for i in range(count)]
    for t in threads:
        t.start()
        time.sleep(0.05)
    for t in threads:
        t.join(timeout=15)

    time.sleep(2.0)
    evicted_by_server = 0
    alive_after = 0
    for tls in sockets:
        try:
            tls.settimeout(2.0)
            tls.sendall(f"GET /keepalive HTTP/1.1\r\nHost: {ip}\r\nConnection: keep-alive\r\n\r\n".encode("ascii"))
            resp = recv_http_response(tls)
            if b"200 OK" in resp:
                alive_after += 1
            else:
                evicted_by_server += 1
        except OSError:
            evicted_by_server += 1
        finally:
            try:
                tls.close()
            except OSError:
                pass

    res = {
        "opened_ok": len(sockets),
        "open_errors": errors,
        "alive_after": alive_after,
        "evicted_keepalive": evicted_by_server,
    }
    log(f"Keep-Alive LRU saturation result: {json.dumps(res)}")
    return res


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--ip", required=True, help="Board Ethernet/Wi-Fi IP")
    parser.add_argument("--ping-count", type=int, default=20)
    parser.add_argument("--ws-duration", type=int, default=25)
    parser.add_argument("--http-bursts", type=int, default=10)
    parser.add_argument("--lru-stress", type=int, default=0)
    parser.add_argument("--lru-keepalive", type=int, default=0)
    parser.add_argument("--recovery-ip", default="")
    parser.add_argument("--check-mdns", default="")
    parser.add_argument("--tcp-loopback-duration", type=int, default=0)
    parser.add_argument("--case4-concurrent", type=int, default=0)
    parser.add_argument("--check-eth-port80-refused", action="store_true")
    args = parser.parse_args()

    if args.check_eth_port80_refused:
        check_eth_port80_refused(args.ip)
        return

    if args.recovery_ip:
        check_recovery_host_binding(args.recovery_ip)
        return

    if args.case4_concurrent > 0:
        res = run_case3_sustained_ping_and_echo(args.ip, args.case4_concurrent, sleep_s=0.01)
        if not res["loss_zero"] or res["echo_errors"] > 0 or res["frames"] == 0:
            raise SystemExit(1)
        return

    if args.check_mdns:
        check_mdns_query(args.check_mdns, args.ip)

    if args.tcp_loopback_duration > 0:
        c3 = run_case3_sustained_ping_and_echo(args.ip, args.tcp_loopback_duration, sleep_s=0.002)
        if not c3["loss_zero"] or c3["echo_errors"] > 0 or c3["frames"] == 0:
            raise SystemExit(1)
    else:
        log(f"=== Case 3 Ping check ({args.ping_count} packets) ===")
        p = subprocess.run(["ping", "-c", str(args.ping_count), "-i", "0.2", args.ip], text=True, capture_output=True)
        log(p.stdout.strip())
        if p.returncode != 0:
            log(p.stderr.strip())

    check_tls_and_ciphers(args.ip)
    check_ws_pre_handshake_and_ping(args.ip)

    log("=== Case 6 Stats BEFORE ===")
    stats_before = fetch_stats(args.ip)
    log(json.dumps(stats_before))

    log("=== Case 6: 5x TLS handshake burst ===")
    t0 = time.monotonic()
    with concurrent.futures.ThreadPoolExecutor(max_workers=5) as ex:
        futs = [ex.submit(fetch_async_once, args.ip) for _ in range(5)]
        res = [f.result() for f in futs]
    log(f"5x concurrent HTTPS+TLS burst finished in {(time.monotonic() - t0)*1000:.1f} ms: "
        f"statuses={[r[0] for r in res]}")

    log(f"=== Case 6: 5x persistent WSS ({args.ws_duration}s) + {args.http_bursts}x 5-way async HTTP bursts ===")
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
                    log(f"Burst {burst} HTTP error: {exc}")
        time.sleep(1.0)

    ka_res = None
    if args.lru_keepalive > 0:
        ka_res = run_keepalive_lru_saturation(args.ip, args.lru_keepalive)

    stress_ok, stress_fail = 0, 0
    if args.lru_stress > 0:
        stress_ok, stress_fail = run_lru_stress(args.ip, args.lru_stress)

    rem = args.ws_duration - (time.monotonic() - start)
    if rem > 0:
        time.sleep(rem)
    stop_event.set()
    for t in threads:
        t.join(timeout=5)

    time.sleep(2.0)
    stats_after_r1 = fetch_stats(args.ip)
    log("=== Case 6 Round 1 RESULTS ===")
    log(f"WSS messages per client: {ws_counts}")
    log(f"WSS errors: {ws_errors}")
    if latencies:
        log(f"Async HTTP bursts: ok={ok_total} fail={fail_total} "
            f"avg_ms={sum(latencies)/len(latencies):.1f} max_ms={max(latencies):.1f}")
    log(f"Stats AFTER_R1: {json.dumps(stats_after_r1)}")

    # Round 2 PSRAM delta probe: distinguish 1-time lazy allocation from monotonic leak.
    r2_ok, r2_fail = run_lru_stress(args.ip, 5)
    time.sleep(2.0)
    stats_after_r2 = fetch_stats(args.ip)
    psram_delta_r1 = stats_after_r1["psram_free"] - stats_before["psram_free"]
    psram_delta_r2 = stats_after_r2["psram_free"] - stats_after_r1["psram_free"]
    log(f"Stats AFTER_R2: {json.dumps(stats_after_r2)}")
    log(f"PSRAM delta R1={psram_delta_r1:+d} B, R2={psram_delta_r2:+d} B")

    failed = False
    if ws_errors or fail_total > 0 or stress_fail > 0 or r2_fail > 0:
        failed = True
    if len(ws_counts) != 5 or any(v == 0 for v in ws_counts.values()):
        failed = True
    if stats_after_r2["async_fail"] != 0 or stats_after_r2["ws_evicted"] != 0:
        failed = True
    if ka_res is not None:
        if stats_after_r2["peak_open_sockets"] < 12 or ka_res["evicted_keepalive"] == 0:
            log(f"FAIL: Keep-Alive LRU saturation did not prove eviction (peak={stats_after_r2['peak_open_sockets']}, evicted={ka_res['evicted_keepalive']})")
            failed = True
    if failed:
        raise SystemExit(1)


if __name__ == "__main__":
    main()
