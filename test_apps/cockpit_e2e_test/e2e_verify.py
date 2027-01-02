#!/usr/bin/env python3
"""Real-board E2E verifier for test_apps/cockpit_e2e_test on ESP32-S31.

Uses only stdlib + pyserial + cryptography (available in ESP-IDF v6.1.1 venv).
"""

import argparse
import base64
import datetime
import gzip
import hashlib
import json
import os
import re
import socket
import ssl
import struct
import sys
import threading
import time
import urllib.parse

import serial
from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID


class SerialConsole:
    def __init__(self, port: str, baud: int = 115200):
        self.ser = serial.Serial(port, baud, timeout=0.1, write_timeout=2.0)
        self.lines: list[str] = []
        self.lock = threading.Lock()
        self.stop_evt = threading.Event()
        self.thread = threading.Thread(target=self._reader, daemon=True)
        self.thread.start()

    def _reader(self):
        buf = b""
        while not self.stop_evt.is_set():
            data = self.ser.read(4096)
            if not data:
                continue
            buf += data
            while b"\n" in buf:
                raw, buf = buf.split(b"\n", 1)
                line = raw.decode("utf-8", errors="replace").rstrip("\r")
                with self.lock:
                    self.lines.append(line)

    def mark(self) -> int:
        with self.lock:
            return len(self.lines)

    def send_cmd(self, cmd: str):
        self.ser.write((cmd + "\n").encode("ascii"))
        self.ser.flush()

    def wait_for(self, pattern: str, since: int = 0, timeout: float = 15.0) -> str:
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

    def close(self):
        self.stop_evt.set()
        self.thread.join(timeout=1.0)
        self.ser.close()


def make_ssl_ctx(ca_path: str) -> ssl.SSLContext:
    ctx = ssl.create_default_context(ssl.Purpose.SERVER_AUTH, cafile=ca_path)
    ctx.check_hostname = True
    return ctx


def fetch_peer_cert_info(ip: str, hostname: str, ca_path: str, timeout: float = 5.0) -> tuple[int, str]:
    ctx = make_ssl_ctx(ca_path)
    with socket.create_connection((ip, 443), timeout=timeout) as raw_sock:
        with ctx.wrap_socket(raw_sock, server_hostname=hostname) as tls_sock:
            cert_der = tls_sock.getpeercert(binary_form=True)
            assert cert_der is not None, "Missing peer certificate DER"
            serial_num = x509.load_der_x509_certificate(cert_der).serial_number
            fp_hex = hashlib.sha256(cert_der).hexdigest()
            return serial_num, fp_hex


def raw_https_request(
    ip: str,
    hostname: str,
    ca_path: str,
    method: str,
    path: str,
    headers: dict[str, str] | None = None,
    body: bytes = b"",
    timeout: float = 15.0,
) -> tuple[int, dict[str, str], bytes, int | None]:
    ctx = make_ssl_ctx(ca_path)
    raw_sock = socket.create_connection((ip, 443), timeout=timeout)
    try:
        with ctx.wrap_socket(raw_sock, server_hostname=hostname) as tls_sock:
            tls_sock.settimeout(timeout)
            cert_der = tls_sock.getpeercert(binary_form=True)
            serial_num = x509.load_der_x509_certificate(cert_der).serial_number if cert_der else None
            hdrs = {
                "Host": hostname,
                "Connection": "close",
            }
            if headers:
                hdrs.update(headers)
            if body and "Content-Length" not in hdrs:
                hdrs["Content-Length"] = str(len(body))
            req_lines = [f"{method} {path} HTTP/1.1"]
            for k, v in hdrs.items():
                req_lines.append(f"{k}: {v}")
            req_bytes = ("\r\n".join(req_lines) + "\r\n\r\n").encode("latin1") + body
            tls_sock.sendall(req_bytes)

            resp = bytearray()
            head_end = -1
            while head_end < 0:
                chunk = tls_sock.recv(8192)
                if not chunk:
                    break
                resp.extend(chunk)
                head_end = resp.find(b"\r\n\r\n")
            if head_end < 0:
                raise EOFError("Incomplete HTTP response headers")
            head = bytes(resp[:head_end])
            body_buf = bytearray(resp[head_end + 4:])
            lines = head.decode("latin1").split("\r\n")
            status = int(lines[0].split(" ", 2)[1])
            resp_hdrs: dict[str, str] = {}
            for ln in lines[1:]:
                if ":" in ln:
                    k, v = ln.split(":", 1)
                    kl = k.strip().lower()
                    if kl in resp_hdrs:
                        resp_hdrs[kl] += ", " + v.strip()
                    else:
                        resp_hdrs[kl] = v.strip()

            te = resp_hdrs.get("transfer-encoding", "").lower()
            if status in (204, 304) or method == "HEAD":
                resp_body = b""
            elif te == "chunked":
                out = bytearray()
                while True:
                    end = body_buf.find(b"\r\n")
                    while end < 0:
                        chunk = tls_sock.recv(8192)
                        if not chunk:
                            raise EOFError("Incomplete chunk header")
                        body_buf.extend(chunk)
                        end = body_buf.find(b"\r\n")
                    sz = int(bytes(body_buf[:end]).split(b";", 1)[0], 16)
                    del body_buf[:end + 2]
                    if sz == 0:
                        while len(body_buf) < 2:
                            chunk = tls_sock.recv(128)
                            if not chunk:
                                break
                            body_buf.extend(chunk)
                        break
                    while len(body_buf) < sz + 2:
                        chunk = tls_sock.recv(8192)
                        if not chunk:
                            raise EOFError("Incomplete chunk payload")
                        body_buf.extend(chunk)
                    out.extend(body_buf[:sz])
                    del body_buf[:sz + 2]
                resp_body = bytes(out)
            elif "content-length" in resp_hdrs:
                cl = int(resp_hdrs["content-length"])
                while len(body_buf) < cl:
                    chunk = tls_sock.recv(8192)
                    if not chunk:
                        break
                    body_buf.extend(chunk)
                resp_body = bytes(body_buf[:cl])
            else:
                while True:
                    chunk = tls_sock.recv(8192)
                    if not chunk:
                        break
                    body_buf.extend(chunk)
                resp_body = bytes(body_buf)
    finally:
        raw_sock.close()

    return status, resp_hdrs, resp_body, serial_num


class MinimalWSClient:
    def __init__(self, ip: str, hostname: str, ca_path: str, origin: str, cookie: str | None = None, timeout: float = 10.0):
        self.ctx = make_ssl_ctx(ca_path)
        self.raw_sock = socket.create_connection((ip, 443), timeout=timeout)
        self.sock = self.ctx.wrap_socket(self.raw_sock, server_hostname=hostname)
        self.sock.settimeout(timeout)
        self.rx_buf = bytearray()
        ws_key = base64.b64encode(os.urandom(16)).decode("ascii")
        lines = [
            "GET /rpc/ws HTTP/1.1",
            f"Host: {hostname}",
            f"Origin: {origin}",
            "Upgrade: websocket",
            "Connection: Upgrade",
            f"Sec-WebSocket-Key: {ws_key}",
            "Sec-WebSocket-Version: 13",
        ]
        if cookie:
            lines.append(f"Cookie: {cookie}")
        self.sock.sendall(("\r\n".join(lines) + "\r\n\r\n").encode("latin1"))
        while b"\r\n\r\n" not in self.rx_buf:
            chunk = self.sock.recv(4096)
            if not chunk:
                break
            self.rx_buf.extend(chunk)
        idx = self.rx_buf.find(b"\r\n\r\n")
        if idx < 0:
            self.handshake_status = 0
            return
        head = bytes(self.rx_buf[:idx]).decode("latin1")
        del self.rx_buf[:idx + 4]
        self.handshake_status = int(head.split("\r\n", 1)[0].split(" ", 2)[1])

    def _read_exact(self, n: int) -> bytes:
        while len(self.rx_buf) < n:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise EOFError("TLS socket closed")
            self.rx_buf.extend(chunk)
        out = bytes(self.rx_buf[:n])
        del self.rx_buf[:n]
        return out

    def send_raw_frame(self, opcode: int, payload: bytes, fin: bool = True):
        mask = os.urandom(4)
        b0 = (0x80 if fin else 0x00) | (opcode & 0x0F)
        hdr = bytearray([b0])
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

    def send_text(self, text: str):
        self.send_raw_frame(0x1, text.encode("utf-8"), fin=True)

    def send_ping(self, payload: bytes = b""):
        self.send_raw_frame(0x9, payload, fin=True)

    def send_pong(self, payload: bytes = b""):
        self.send_raw_frame(0xA, payload, fin=True)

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

    def recv_json(self, timeout: float = 10.0) -> dict:
        opcode, data = self.recv_frame(timeout=timeout)
        if opcode != 0x1:
            raise AssertionError(f"Expected text frame, got opcode={opcode} data={data!r}")
        return json.loads(data.decode("utf-8"))

    def wait_close(self, timeout: float = 10.0) -> int:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            rem = max(0.1, deadline - time.monotonic())
            opcode, data = self.recv_frame(timeout=rem)
            if opcode == 0x8:
                if len(data) >= 2:
                    return struct.unpack("!H", data[:2])[0]
                return 1005
        raise TimeoutError("Did not receive WebSocket Close frame")

    def close(self):
        try:
            self.sock.close()
        except Exception:
            pass


def sign_csr_with_ca(csr_pem: str, ca_cert_path: str, ca_key_path: str, serial_num: int, hostname: str) -> str:
    csr = x509.load_pem_x509_csr(csr_pem.encode("utf-8"))
    with open(ca_cert_path, "rb") as f:
        ca_cert = x509.load_pem_x509_certificate(f.read())
    with open(ca_key_path, "rb") as f:
        ca_key = serialization.load_pem_private_key(f.read(), password=None)
    now = datetime.datetime.now(datetime.timezone.utc)
    builder = (
        x509.CertificateBuilder()
        .subject_name(x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, hostname)]))
        .issuer_name(ca_cert.subject)
        .public_key(csr.public_key())
        .serial_number(serial_num)
        .not_valid_before(now - datetime.timedelta(minutes=5))
        .not_valid_after(now + datetime.timedelta(days=365))
        .add_extension(x509.BasicConstraints(ca=False, path_length=None), critical=True)
        .add_extension(
            x509.KeyUsage(
                digital_signature=True, content_commitment=False, key_encipherment=False,
                data_encipherment=False, key_agreement=False, key_cert_sign=False,
                crl_sign=False, encipher_only=False, decipher_only=False,
            ),
            critical=True,
        )
        .add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.SERVER_AUTH]), critical=False)
        .add_extension(x509.SubjectAlternativeName([x509.DNSName(hostname)]), critical=False)
        .add_extension(x509.SubjectKeyIdentifier.from_public_key(csr.public_key()), critical=False)
        .add_extension(x509.AuthorityKeyIdentifier.from_issuer_public_key(ca_key.public_key()), critical=False)
    )
    cert = builder.sign(ca_key, hashes.SHA256())
    return cert.public_bytes(serialization.Encoding.PEM).decode("utf-8")


def rpc_call(
    ip: str,
    hostname: str,
    ca_path: str,
    method: str,
    params: dict | None,
    req_id: str,
    cookie: str | None = None,
    csrf: str | None = None,
    origin: str | None = None,
    content_type: str = "application/json",
    timeout: float = 45.0,
) -> tuple[int, dict[str, str], dict | None]:
    hdrs = {
        "Origin": origin if origin is not None else f"https://{hostname}",
        "Content-Type": content_type,
    }
    if cookie:
        hdrs["Cookie"] = cookie
    if csrf:
        hdrs["X-CSRF-Token"] = csrf
    payload_obj: dict = {"jsonrpc": "2.0", "id": req_id, "method": method}
    if params is not None:
        payload_obj["params"] = params
    body = json.dumps(payload_obj).encode("utf-8")
    status, resp_hdrs, resp_body, _ = raw_https_request(ip, hostname, ca_path, "POST", "/rpc", hdrs, body, timeout=timeout)
    parsed = json.loads(resp_body.decode("utf-8")) if resp_body else None
    return status, resp_hdrs, parsed


def parse_cookie(set_cookie: str) -> str:
    return set_cookie.split(";", 1)[0].strip()


def tcp_open(ip: str, port: int, timeout: float = 2.0) -> bool:
    try:
        with socket.create_connection((ip, port), timeout=timeout):
            return True
    except OSError:
        return False


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="/dev/ttyACM0")
    ap.add_argument("--hostname", default="esp-cockpit-e2e.local")
    ap.add_argument("--ca-cert", default="main/certs/ca_cert.pem")
    ap.add_argument("--ca-key", default="certs_host/ca_key.pem")
    ap.add_argument("--allow-mdns-fallback", action="store_true")
    ap.add_argument("--reset-on-start", action="store_true")
    ap.add_argument("--save-serial", default=None)
    args = ap.parse_args()

    con = SerialConsole(args.port)
    try:
        if args.reset_on_start:
            print("[E2E] Resetting board to capture clean boot banner...")
            con.ser.dtr = False
            con.ser.rts = True
            time.sleep(0.15)
            con.ser.rts = False
            time.sleep(1.5)
        print("[E2E] Waiting for device READY via serial PING...")
        ip = None
        for _ in range(30):
            m = con.mark()
            try:
                con.send_cmd("PING")
            except serial.SerialTimeoutException:
                time.sleep(0.5)
                continue
            try:
                line = con.wait_for(r"\[E2E-CMD\] PONG ip=([0-9.]+) state=(\d+)", since=m, timeout=2.0)
                mt = re.search(r"ip=([0-9.]+) state=(\d+) admin=(\d+) init_win=(\d+) rec_win=(\d+) free_int=(\d+) free_psram=(\d+)", line)
                if mt and mt.group(1) != "0.0.0.0" and int(mt.group(2)) == 4:
                    ip = mt.group(1)
                    print(f"[E2E] Device READY: {line}")
                    break
            except TimeoutError:
                pass
        assert ip is not None, "Device did not reach STATE_READY (4) with IP"

        # Flow 1: GET / gzip + ETag + CSP + 304 + mDNS
        print("[FLOW 1] GET / gzip + ETag + CSP + 304 + mDNS")
        try:
            mdns_ip = socket.gethostbyname(args.hostname)
            print(f"  mDNS resolved {args.hostname} -> {mdns_ip}")
            assert mdns_ip == ip, f"mDNS resolved {args.hostname} -> {mdns_ip}, expected {ip}"
        except OSError as e:
            if not args.allow_mdns_fallback:
                raise AssertionError(f"mDNS resolution failed for {args.hostname}: {e}") from e
            print(f"  mDNS resolve warning: {e} (continuing via {ip})")
        st, hdrs, body, ser1 = raw_https_request(ip, args.hostname, args.ca_cert, "GET", "/", {"Accept-Encoding": "gzip"})
        assert st == 200, f"GET / expected 200, got {st}"
        assert hdrs.get("content-encoding") == "gzip", f"Missing gzip encoding: {hdrs}"
        assert "content-security-policy" in hdrs, f"Missing CSP header: {hdrs}"
        assert "base-uri 'none'" in hdrs["content-security-policy"], f"Truncated/invalid CSP: {hdrs['content-security-policy']}"
        etag = hdrs.get("etag", "")
        assert etag, f"Missing ETag header: {hdrs}"
        html = gzip.decompress(body).decode("utf-8", errors="replace")
        assert "<html" in html.lower() or "<!doctype html" in html.lower(), "Decompressed body not HTML"
        st304, _, body304, _ = raw_https_request(ip, args.hostname, args.ca_cert, "GET", "/", {"If-None-Match": etag})
        assert st304 == 304 and len(body304) == 0, f"Expected 304 empty, got {st304} len={len(body304)}"
        # Verify weak TLS 1.2 cipher suites are rejected.
        weak_rejected = False
        try:
            wctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
            wctx.maximum_version = ssl.TLSVersion.TLSv1_2
            wctx.set_ciphers("AES128-SHA")
            wctx.load_verify_locations(args.ca_cert)
            with socket.create_connection((ip, 443), timeout=5.0) as wsock:
                with wctx.wrap_socket(wsock, server_hostname=args.hostname):
                    pass
        except ssl.SSLError:
            weak_rejected = True
        assert weak_rejected, "Weak TLS cipher AES128-SHA MUST be rejected"
        print(f"  PASS (cert serial={ser1}, gzip_len={len(body)}, html_len={len(html)}, etag={etag}, weak_cipher=rejected)")

        # Flow 2: Origin 403, unauth POST /rpc 401, unauth /rpc/ws rejected
        print("[FLOW 2] Origin 403, unauth POST /rpc 401, unauth /rpc/ws")
        st_bad_orig, _, _ = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.auth.status", None, "f2-1", origin="https://evil.example")
        assert st_bad_orig == 403, f"Bad Origin expected 403, got {st_bad_orig}"
        st_unauth, _, _ = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.read", {"items": [{"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "setpoint"}}]}, "f2-2")
        assert st_unauth == 401, f"Unauth read expected 401, got {st_unauth}"
        ws_bad = MinimalWSClient(ip, args.hostname, args.ca_cert, f"https://{args.hostname}")
        ws_bad_st = ws_bad.handshake_status
        ws_bad.close()
        assert ws_bad_st in (401, 403), f"Unauth WS expected 401/403, got {ws_bad_st}"
        print(f"  PASS (bad_orig={st_bad_orig}, unauth_rpc={st_unauth}, unauth_ws={ws_bad_st})")

        # Flow 3: auth.status -> INIT_OPEN -> weak pw -32602 -> strong pw PBKDF2 100k
        print("[FLOW 3] auth.status -> INIT_OPEN -> weak pw -32602 -> admin init")
        st, _, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.auth.status", None, "f3-1")
        assert st == 200 and res["result"]["initialized"] is False, f"Expected uninitialized, got {st} {res}"
        m = con.mark()
        con.send_cmd("INIT_OPEN")
        con.wait_for(r"\[E2E-CMD\] INIT_OPEN err=0x0", since=m, timeout=5.0)
        con.wait_for(r"\[E2E-EVT\] init_window_opened", since=m, timeout=5.0)
        st, _, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.auth.status", None, "f3-2")
        assert st == 200 and res["result"]["initializationAvailable"] is True, f"Init window not open: {res}"
        st, _, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.auth.initialize", {"password": "password123"}, "f3-3")
        assert st == 200 and res.get("error", {}).get("code") == -32602, f"Weak pw expected -32602, got {st} {res}"
        pw1 = "E2E-Strong-Pass!2026#A"
        t0 = time.monotonic()
        st, hdrs, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.auth.initialize", {"password": pw1}, "f3-4")
        dt_ms = (time.monotonic() - t0) * 1000.0
        assert st == 200 and "result" in res, f"Admin init failed: {st} {res}"
        cookie = parse_cookie(hdrs["set-cookie"])
        csrf = res["result"]["csrfToken"]
        assert cookie.startswith("esp_cockpit_session=") and csrf, f"Missing cookie/csrf: {hdrs} {res}"
        print(f"  PASS (PBKDF2 init took {dt_ms:.1f} ms)")

        # Flow 4: capabilities, schema, read (write-only omits value), write (CSRF 403, -32003, OK), invoke sync+async, custom method, audit
        print("[FLOW 4] capabilities/schema/read/write/invoke/op/custom/audit")
        st, _, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.capabilities.get", None, "f4-1", cookie=cookie, csrf=csrf)
        assert st == 200 and "e2e_demo" in json.dumps(res["result"]), f"capabilities mismatch: {res}"
        caps_res = res["result"]
        limits = caps_res.get("limits", {})
        for lk in ("maxRawBytes", "maxStructFields", "maxArrayItems", "maxValueArenaBytes"):
            assert lk in limits and int(limits[lk]) > 0, f"missing limit {lk}: {limits}"
        clusters_by_key = {(c.get("endpointId"), c.get("clusterId")): c for c in caps_res.get("clusters", [])}
        assert ("0", "demo") in clusters_by_key, f"missing ('0', 'demo') in clusters: {caps_res.get('clusters')}"
        assert clusters_by_key[("0", "demo")].get("endpointLabel") == "Controller"
        assert clusters_by_key[("0", "demo")].get("clusterLabel") == "Demo"
        assert ("ch1", "io") in clusters_by_key, f"missing ('ch1', 'io') in clusters: {caps_res.get('clusters')}"
        st, _, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.schema.list", {"endpointId": "0", "clusterId": "demo", "limit": 10}, "f4-2", cookie=cookie, csrf=csrf)
        assert st == 200 and res["result"].get("endpointId") == "0" and res["result"].get("clusterId") == "demo", f"schema.list mismatch: {res}"

        st, _, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.read",
                               {"items": [{"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "secret"}}]},
                               "f4-3", cookie=cookie, csrf=csrf)
        it_sec = res["result"]["items"][0]
        assert st == 200 and it_sec["status"] == "ok" and "value" not in it_sec, f"Write-only leaked value: {res}"
        st, _, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.read",
                               {"items": [{"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "setpoint"}}]},
                               "f4-4", cookie=cookie, csrf=csrf)
        it_sp = res["result"]["items"][0]
        assert st == 200 and it_sp["status"] == "ok" and it_sp["value"] == 50, f"Initial setpoint mismatch: {res}"
        ver = it_sp["version"]

        st_nocsrf, _, _ = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.write",
                                   {"items": [{"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "setpoint"}, "value": 55, "expectedVersion": ver}]},
                                   "f4-5", cookie=cookie, csrf=None)
        assert st_nocsrf == 403, f"Missing CSRF expected 403, got {st_nocsrf}"

        st, _, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.write",
                               {"items": [{"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "setpoint"}, "value": 55, "expectedVersion": "wrong"}]},
                               "f4-6", cookie=cookie, csrf=csrf)
        assert st == 200 and res["result"]["items"][0]["error"]["code"] == -32003, f"Version conflict expected -32003, got {st} {res}"

        st, _, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.write",
                               {"items": [{"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "setpoint"}, "value": 55, "expectedVersion": ver}]},
                               "f4-7", cookie=cookie, csrf=csrf)
        assert st == 200 and res["result"]["items"][0]["status"] == "ok", f"Write failed: {st} {res}"

        # Extended 11-type data model round-trip on ('ch1', 'io').
        io_paths = [
            {"path": {"endpointId": "ch1", "clusterId": "io", "attributeId": aid}}
            for aid in ("counter", "energy_wh", "fault_mask", "calib_blob", "schedule", "levels")
        ]
        st, _, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.read",
                               {"items": io_paths}, "f4-io-rd", cookie=cookie, csrf=csrf)
        assert st == 200, f"ch1/io read failed: {st} {res}"
        io_items = {it["path"]["attributeId"]: it for it in res["result"]["items"]}
        assert all(it.get("status") == "ok" for it in io_items.values()), f"ch1/io read item error: {res}"
        assert io_items["counter"]["value"] == "-1000"
        assert io_items["energy_wh"]["value"] == "420"
        assert io_items["fault_mask"]["value"] == "0x1"
        assert io_items["calib_blob"]["value"] == "3q2+7w=="
        assert io_items["schedule"]["value"] == {"hour": 8, "enabled": True}
        assert io_items["levels"]["value"] == [20, 50, 80]

        st, _, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.write",
                               {"items": [
                                   {"path": {"endpointId": "ch1", "clusterId": "io", "attributeId": "counter"}, "value": "2000", "expectedVersion": io_items["counter"]["version"]},
                                   {"path": {"endpointId": "ch1", "clusterId": "io", "attributeId": "energy_wh"}, "value": "500", "expectedVersion": io_items["energy_wh"]["version"]},
                                   {"path": {"endpointId": "ch1", "clusterId": "io", "attributeId": "fault_mask"}, "value": "0x5", "expectedVersion": io_items["fault_mask"]["version"]},
                                   {"path": {"endpointId": "ch1", "clusterId": "io", "attributeId": "calib_blob"}, "value": "AQIDBA==", "expectedVersion": io_items["calib_blob"]["version"]},
                                   {"path": {"endpointId": "ch1", "clusterId": "io", "attributeId": "schedule"}, "value": {"hour": 14, "enabled": False}, "expectedVersion": io_items["schedule"]["version"]},
                                   {"path": {"endpointId": "ch1", "clusterId": "io", "attributeId": "levels"}, "value": [10, 90], "expectedVersion": io_items["levels"]["version"]},
                               ]}, "f4-io-wr", cookie=cookie, csrf=csrf)
        assert st == 200 and all(it.get("status") == "ok" for it in res["result"]["items"]), f"ch1/io write failed: {st} {res}"

        st, _, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.read",
                               {"items": io_paths}, "f4-io-rd2", cookie=cookie, csrf=csrf)
        assert st == 200, f"ch1/io verify read failed: {st} {res}"
        io_items2 = {it["path"]["attributeId"]: it for it in res["result"]["items"]}
        assert io_items2["counter"]["value"] == "2000"
        assert io_items2["energy_wh"]["value"] == "500"
        assert io_items2["fault_mask"]["value"] == "0x5"
        assert io_items2["calib_blob"]["value"] == "AQIDBA=="
        assert io_items2["schedule"]["value"] == {"hour": 14, "enabled": False}
        assert io_items2["levels"]["value"] == [10, 90]

        st, _, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.invoke",
                               {"endpointId": "0", "clusterId": "demo", "commandId": "double_val", "arguments": {"x": 21}},
                               "f4-8", cookie=cookie, csrf=csrf)
        assert st == 200 and res["result"]["status"] == "completed" and res["result"]["result"] == 42, f"Sync invoke mismatch: {res}"

        st, _, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.invoke",
                               {"endpointId": "0", "clusterId": "demo", "commandId": "double_val", "arguments": {"x": 77}},
                               "f4-9", cookie=cookie, csrf=csrf)
        assert st == 200 and res["result"]["status"] == "accepted", f"Async invoke expected accepted: {res}"
        op_id = res["result"]["operationId"]
        op_done = None
        for _ in range(25):
            st, _, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.operation.get",
                                   {"operationId": op_id}, "f4-10", cookie=cookie, csrf=csrf)
            if res["result"]["state"] == "succeeded":
                op_done = res["result"]
                break
            time.sleep(0.08)
        assert op_done is not None and op_done["result"] == 154, f"Async op failed: {op_done}"

        st, _, res = rpc_call(ip, args.hostname, args.ca_cert, "com.acme.e2e.ping", {"msg": "hi"}, "f4-11", cookie=cookie, csrf=csrf)
        assert st == 200 and res["result"]["status"] == "completed" and res["result"]["result"] == "pong", f"Custom method mismatch: {res}"

        # Verify maxRequestBytes overflow (>8192 B) returns HTTP 413.
        oversized_pad = "x" * 9000
        st_413, _, _, _ = raw_https_request(
            ip, args.hostname, args.ca_cert, "POST", "/rpc",
            {
                "Origin": f"https://{args.hostname}",
                "Content-Type": "application/json",
                "Cookie": cookie,
                "X-CSRF-Token": csrf,
            },
            body=json.dumps({
                "jsonrpc": "2.0", "id": "f4-413", "method": "esp_cockpit.capabilities.get",
                "params": {"pad": oversized_pad},
            }).encode("utf-8"),
        )
        assert st_413 == 413, f"Oversized POST /rpc expected 413, got {st_413}"

        st, _, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.audit.list", {"limit": 10}, "f4-12", cookie=cookie, csrf=csrf)
        assert st == 200 and len(res["result"]["items"]) >= 1, f"audit.list empty: {res}"
        seqs = [int(ev["recordSeq"]) for ev in res["result"]["items"]]
        assert seqs == sorted(seqs), f"Audit seq not ascending: {seqs}"

        # Wave 1 regression: strict Cookie parsing rejects prefix-spoofed and duplicate cookies.
        sid_tok = cookie.split("=", 1)[1]
        st_pref, _, _ = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.auth.session.get", None, "f4-ck1",
                                 cookie=f"evil_esp_cockpit_session={sid_tok}", csrf=csrf)
        assert st_pref == 401, f"Prefix-spoofed cookie expected 401, got {st_pref}"
        st_dup, _, _ = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.auth.session.get", None, "f4-ck2",
                                cookie=f"{cookie}; {cookie}", csrf=csrf)
        assert st_dup == 401, f"Duplicate session cookie expected 401, got {st_dup}"
        print(f"  PASS (sync=42, async=154, custom=pong, audit_seqs={seqs}, http_413=ok, strict_cookie=401/401)")

        # Flow 5: WSS subscribe + ATTR_BUMP -> subscription.report sequence: "1" + PING/PONG + fragmented TEXT
        print("[FLOW 5] WSS subscribe + ATTR_BUMP + PING/PONG payload + fragmented TEXT")
        ws = MinimalWSClient(ip, args.hostname, args.ca_cert, f"https://{args.hostname}", cookie=cookie)
        assert ws.handshake_status == 101, f"WS upgrade failed: {ws.handshake_status}"
        ws.send_text(json.dumps({
            "jsonrpc": "2.0", "id": "ws-sub", "method": "esp_cockpit.subscribe",
            "params": {"items": [{"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "setpoint"}}]}
        }))
        sub_ack = ws.recv_json()
        assert "result" in sub_ack, f"subscribe failed: {sub_ack}"
        m = con.mark()
        con.send_cmd("ATTR_BUMP")
        con.wait_for(r"\[E2E-CMD\] ATTR_BUMP", since=m, timeout=5.0)
        notif = ws.recv_json(timeout=5.0)
        assert notif.get("method") == "esp_cockpit.subscription.report", f"Unexpected notif: {notif}"
        upd0 = notif["params"]["updates"][0]
        assert upd0["sequence"] == "1", f"Expected sequence '1', got {notif}"

        # Wave 1 regression: client WS PING with non-empty payload must echo exact payload without stream desync.
        ping_payload = b"wave3-ping-payload"
        ws.send_ping(ping_payload)
        pong_op, pong_data = ws.recv_frame(timeout=5.0)
        assert pong_op == 0xA and pong_data == ping_payload, f"Expected PONG {ping_payload!r}, got op={pong_op} data={pong_data!r}"

        # Verify stream remained synced after PING/PONG using a fragmented TEXT frame (fin=0 TEXT + fin=1 CONT).
        frag_msg = json.dumps({
            "jsonrpc": "2.0", "id": "ws-frag", "method": "esp_cockpit.read",
            "params": {"items": [{"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "setpoint"}}]}
        }).encode("utf-8")
        mid = len(frag_msg) // 2
        ws.send_raw_frame(0x1, frag_msg[:mid], fin=False)
        ws.send_raw_frame(0x0, frag_msg[mid:], fin=True)
        frag_resp = ws.recv_json(timeout=5.0)
        assert frag_resp.get("id") == "ws-frag" and "result" in frag_resp, f"Fragmented TEXT read failed: {frag_resp}"

        # Verify esp_cockpit.unsubscribe stops further subscription.report notifications.
        sub_id = sub_ack["result"]["subscriptionId"]
        ws.send_text(json.dumps({
            "jsonrpc": "2.0", "id": "ws-unsub", "method": "esp_cockpit.unsubscribe",
            "params": {"subscriptionId": sub_id},
        }))
        unsub_resp = ws.recv_json(timeout=5.0)
        assert unsub_resp.get("id") == "ws-unsub" and unsub_resp.get("result", {}).get("removed") is True, (
            f"unsubscribe failed: {unsub_resp}"
        )
        m_u = con.mark()
        con.send_cmd("ATTR_BUMP")
        con.wait_for(r"\[E2E-CMD\] ATTR_BUMP", since=m_u, timeout=5.0)
        got_post_unsub = False
        try:
            op_u, data_u = ws.recv_frame(timeout=1.0)
            if op_u == 0x1 and b"subscription.report" in data_u:
                got_post_unsub = True
        except TimeoutError:
            pass
        assert not got_post_unsub, "Received subscription.report after unsubscribe!"

        # Composite & new-type WSS push verification on ('ch1', 'io').
        io_sub_names = ("counter", "fault_mask", "calib_blob", "schedule", "levels")
        ws.send_text(json.dumps({
            "jsonrpc": "2.0", "id": "ws-io-sub", "method": "esp_cockpit.subscribe",
            "params": {"items": [
                {"path": {"endpointId": "ch1", "clusterId": "io", "attributeId": aid}}
                for aid in io_sub_names
            ]},
        }))
        io_sub_ack = ws.recv_json(timeout=5.0)
        assert "result" in io_sub_ack, f"ch1/io subscribe failed: {io_sub_ack}"
        assert all("error" not in it for it in io_sub_ack["result"]["items"]), f"ch1/io snapshot error: {io_sub_ack}"
        io_sub_id = io_sub_ack["result"]["subscriptionId"]
        m_io = con.mark()
        con.send_cmd("IO_BUMP")
        bump_io_ln = con.wait_for(r"\[E2E-CMD\] IO_BUMP counter=(-?\d+) fault=(0x[0-9a-f]+) hour=(\d+) lvl0=(\d+)", since=m_io, timeout=5.0)
        mio = re.search(r"counter=(-?\d+) fault=(0x[0-9a-f]+) hour=(\d+) lvl0=(\d+)", bump_io_ln)
        assert mio is not None
        exp_cnt, exp_fault, exp_hour, exp_lvl0 = mio.group(1), mio.group(2), int(mio.group(3)), int(mio.group(4))
        got_io: dict[str, dict[str, object]] = {}
        io_deadline = time.monotonic() + 5.0
        while len(got_io) < len(io_sub_names) and time.monotonic() < io_deadline:
            msg_io = ws.recv_json(timeout=max(0.2, io_deadline - time.monotonic()))
            if msg_io.get("method") != "esp_cockpit.subscription.report":
                continue
            for upd in msg_io.get("params", {}).get("updates", []):
                p = upd.get("path", {})
                if p.get("endpointId") == "ch1" and p.get("clusterId") == "io":
                    got_io[p.get("attributeId")] = upd
        assert set(got_io.keys()) == set(io_sub_names), f"Missing ch1/io WSS updates: {got_io}"
        assert all(str(got_io[k].get("sequence")) == "1" for k in io_sub_names), f"Expected seq '1': {got_io}"
        assert got_io["counter"]["value"] == exp_cnt, got_io["counter"]
        assert got_io["fault_mask"]["value"] == exp_fault, got_io["fault_mask"]
        assert isinstance(got_io["calib_blob"]["value"], str) and len(got_io["calib_blob"]["value"]) > 0, got_io["calib_blob"]
        assert isinstance(got_io["schedule"]["value"], dict) and got_io["schedule"]["value"]["hour"] == exp_hour, got_io["schedule"]
        assert isinstance(got_io["levels"]["value"], list) and got_io["levels"]["value"][0] == exp_lvl0, got_io["levels"]
        ws.send_text(json.dumps({
            "jsonrpc": "2.0", "id": "ws-io-unsub", "method": "esp_cockpit.unsubscribe",
            "params": {"subscriptionId": io_sub_id},
        }))
        io_unsub_resp = ws.recv_json(timeout=5.0)
        assert io_unsub_resp.get("id") == "ws-io-unsub" and io_unsub_resp.get("result", {}).get("removed") is True, io_unsub_resp
        print(f"  PASS (sub_seq={upd0['sequence']}, val={upd0.get('value')}, ver={upd0.get('version')}, ping_pong=ok, frag_text=ok, unsub=ok, ch1_io_wss_push=5/5)")

        # Flow 6: CSR + bad import -32012 + good import -> WSS Close 1012 + cert rotated (serial+1, new fp) + RAM session preserved
        print("[FLOW 6] cert.csr.generate + cert.import reload (1012) + session preserved")
        _, fp1 = fetch_peer_cert_info(ip, args.hostname, args.ca_cert)
        next_serial = (ser1 + 1) if (isinstance(ser1, int) and ser1 >= 1) else 2
        st, _, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.cert.csr.generate", None, "f6-1", cookie=cookie, csrf=csrf)
        assert st == 200 and "BEGIN CERTIFICATE REQUEST" in res["result"]["csrPem"], f"CSR gen failed: {st} {res}"
        csr_pem = res["result"]["csrPem"]

        st, _, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.cert.import", {"certPem": "not-a-cert"}, "f6-2", cookie=cookie, csrf=csrf)
        assert st == 200 and res["error"]["code"] == -32012, f"Bad cert expected -32012, got {st} {res}"

        new_cert_pem = sign_csr_with_ca(csr_pem, args.ca_cert, args.ca_key, serial_num=next_serial, hostname=args.hostname)
        st, _, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.cert.import", {"certPem": new_cert_pem}, "f6-3", cookie=cookie, csrf=csrf)
        assert st == 200 and res["result"]["imported"] is True, f"Good cert import failed: {st} {res}"

        close_code = ws.wait_close(timeout=10.0)
        ws.close()
        assert close_code == 1012, f"Expected WSS Close 1012 on cert reload, got {close_code}"

        # Reconnect after TLS reload
        time.sleep(0.5)
        ser2 = None
        fp2 = None
        for _ in range(20):
            try:
                ser2, fp2 = fetch_peer_cert_info(ip, args.hostname, args.ca_cert, timeout=5.0)
                if ser2 == next_serial and fp2 != fp1:
                    break
            except Exception:
                time.sleep(0.25)
        assert ser2 == next_serial and fp2 != fp1, (
            f"Expected reloaded cert serial={next_serial} with new fingerprint, got ser={ser2} fp_changed={fp2 != fp1}"
        )
        st, _, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.auth.session.get", None, "f6-4", cookie=cookie, csrf=csrf)
        assert st == 200 and res["result"]["authenticated"] is True, f"RAM session lost across reload: {st} {res}"
        print(f"  PASS (ws_close={close_code}, cert_serial {ser1}->{ser2}, fp_rotated=True, session preserved)")

        # Flow 7: auth.password.change (wrong -32001, then valid) -> Max-Age=0, WSS 4401, old cookie 401 -> login -> logout
        print("[FLOW 7] auth.password.change + WSS 4401 + login + logout")
        st, _, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.auth.password.change",
                               {"currentPassword": "wrong-password-123", "newPassword": "E2E-New-Pass!2026#B"},
                               "f7-1", cookie=cookie, csrf=csrf)
        assert st == 200 and res["error"]["code"] == -32001, f"Wrong pw expected -32001, got {st} {res}"
        ws2 = MinimalWSClient(ip, args.hostname, args.ca_cert, f"https://{args.hostname}", cookie=cookie)
        assert ws2.handshake_status == 101, f"ws2 upgrade failed: {ws2.handshake_status}"
        ws2_res: dict[str, object] = {}

        def _wait_ws2_close():
            try:
                # Keep answering server PING frames during the ~11 s 2x PBKDF2 password change.
                ws2_res["code"] = ws2.wait_close(timeout=30.0)
            except Exception as exc:
                ws2_res["err"] = exc

        ws2_thr = threading.Thread(target=_wait_ws2_close, daemon=True)
        ws2_thr.start()
        pw2 = "E2E-New-Pass!2026#B"
        st, hdrs, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.auth.password.change",
                                 {"currentPassword": pw1, "newPassword": pw2},
                                 "f7-2", cookie=cookie, csrf=csrf)
        assert st == 200 and res["result"]["changed"] is True, f"pw change failed: {st} {res}"
        assert "Max-Age=0" in hdrs.get("set-cookie", ""), f"Expected Max-Age=0 clear cookie: {hdrs}"
        ws2_thr.join(timeout=15.0)
        ws2.close()
        if "err" in ws2_res:
            raise ws2_res["err"]  # type: ignore[misc]
        close2 = ws2_res.get("code")
        assert close2 == 4401, f"Expected WSS Close 4401 on pw change, got {close2}"
        st_old, _, _ = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.auth.session.get", None, "f7-3", cookie=cookie, csrf=csrf)
        assert st_old == 401, f"Old cookie expected 401, got {st_old}"

        esc_id = 'f7"esc\\id'
        st, hdrs, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.auth.login", {"password": pw2}, esc_id)
        assert st == 200 and res.get("id") == esc_id and "result" in res, f"login with new pw / escaped id failed: {st} {res}"
        cookie2 = parse_cookie(hdrs["set-cookie"])
        csrf2 = res["result"]["csrfToken"]
        # Verify audit.list cursor pagination (limit=1 -> nextStartSeq -> strictly ascending, no dupes).
        st_p1, _, p1 = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.audit.list", {"limit": 1}, "f7-ap1", cookie=cookie2, csrf=csrf2)
        assert st_p1 == 200 and len(p1["result"]["items"]) == 1, f"audit page 1 failed: {st_p1} {p1}"
        next_seq = p1["result"].get("nextStartSeq")
        assert next_seq, f"Expected nextStartSeq with >=2 audit records: {p1}"
        st_p2, _, p2 = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.audit.list", {"limit": 1, "startSeq": next_seq}, "f7-ap2", cookie=cookie2, csrf=csrf2)
        assert st_p2 == 200 and len(p2["result"]["items"]) == 1, f"audit page 2 failed: {st_p2} {p2}"
        seq1 = int(p1["result"]["items"][0]["recordSeq"])
        seq2 = int(p2["result"]["items"][0]["recordSeq"])
        assert seq2 > seq1, f"audit pagination not strictly ascending: {seq1} -> {seq2}"

        st, hdrs, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.auth.logout", None, "f7-5", cookie=cookie2, csrf=csrf2)
        assert st == 200 and "Max-Age=0" in hdrs.get("set-cookie", ""), f"logout failed: {st} {hdrs} {res}"
        st_out, _, _ = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.auth.session.get", None, "f7-6", cookie=cookie2, csrf=csrf2)
        assert st_out == 401, f"Logged-out cookie expected 401, got {st_out}"

        # Wave 1 regression: 4 consecutive failed logins trigger HTTP 429 cooldown (500 ms+), recovered after wait.
        for bad_i in range(3):
            stb, _, resb = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.auth.login",
                                    {"password": "wrong-rate-limit-check"}, f"f7-rl-{bad_i}")
            assert stb == 200 and resb.get("error", {}).get("code") == -32001, f"Bad login {bad_i} expected -32001, got {stb} {resb}"

        # Reuse one keep-alive TLS socket for f7-rl-3 and f7-rl-4 so the 5th request arrives
        # within a few ms instead of racing the 500 ms cooldown behind a ~500 ms TLS handshake.
        def _send_and_read_rpc(tls_sock: ssl.SSLSocket, req_id: str, keep_alive: bool) -> tuple[int, dict | None]:
            payload = json.dumps({
                "jsonrpc": "2.0",
                "id": req_id,
                "method": "esp_cockpit.auth.login",
                "params": {"password": "wrong-rate-limit-check"},
            }).encode("utf-8")
            conn_hdr = "keep-alive" if keep_alive else "close"
            req_raw = (
                f"POST /rpc HTTP/1.1\r\n"
                f"Host: {args.hostname}\r\n"
                f"Origin: https://{args.hostname}\r\n"
                f"Content-Type: application/json\r\n"
                f"Content-Length: {len(payload)}\r\n"
                f"Connection: {conn_hdr}\r\n\r\n"
            ).encode("latin1") + payload
            tls_sock.sendall(req_raw)
            buf = bytearray()
            head_end = -1
            while head_end < 0:
                chunk = tls_sock.recv(4096)
                if not chunk:
                    raise EOFError("Incomplete HTTP response headers")
                buf.extend(chunk)
                head_end = buf.find(b"\r\n\r\n")
            head = bytes(buf[:head_end]).decode("latin1")
            body_buf = bytearray(buf[head_end + 4:])
            lines = head.split("\r\n")
            status = int(lines[0].split(" ", 2)[1])
            cl = 0
            for ln in lines[1:]:
                if ":" in ln:
                    k, v = ln.split(":", 1)
                    if k.strip().lower() == "content-length":
                        cl = int(v.strip())
            while len(body_buf) < cl:
                chunk = tls_sock.recv(4096)
                if not chunk:
                    break
                body_buf.extend(chunk)
            body_bytes = bytes(body_buf[:cl]) if cl > 0 else bytes(body_buf)
            parsed = json.loads(body_bytes.decode("utf-8")) if body_bytes else None
            return status, parsed

        rl_ctx = make_ssl_ctx(args.ca_cert)
        rl_raw = socket.create_connection((ip, 443), timeout=15.0)
        with rl_ctx.wrap_socket(rl_raw, server_hostname=args.hostname) as rl_sock:
            rl_sock.settimeout(15.0)
            stb3, resb3 = _send_and_read_rpc(rl_sock, "f7-rl-3", keep_alive=True)
            assert stb3 == 200 and (resb3 or {}).get("error", {}).get("code") == -32001, (
                f"Bad login 3 expected -32001, got {stb3} {resb3}"
            )
            st_rl, _ = _send_and_read_rpc(rl_sock, "f7-rl-4", keep_alive=False)
            assert st_rl == 429, f"5th login inside cooldown expected HTTP 429, got {st_rl}"
        time.sleep(1.0)

        # Verify maxSessions (8) LRU eviction revokes oldest session and closes its WSS with 4401.
        st_l0, hdrs_l0, res_l0 = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.auth.login", {"password": pw2}, "f7-lru-0")
        assert st_l0 == 200 and "result" in res_l0, f"LRU session 0 login failed: {st_l0} {res_l0}"
        cookie_l0 = parse_cookie(hdrs_l0["set-cookie"])
        csrf_l0 = res_l0["result"]["csrfToken"]
        ws_l0 = MinimalWSClient(ip, args.hostname, args.ca_cert, f"https://{args.hostname}", cookie=cookie_l0)
        assert ws_l0.handshake_status == 101, f"LRU ws_l0 upgrade failed: {ws_l0.handshake_status}"
        l0_res: dict[str, object] = {}

        def _wait_l0_close():
            try:
                l0_res["code"] = ws_l0.wait_close(timeout=90.0)
            except Exception as exc:
                l0_res["err"] = exc

        l0_thr = threading.Thread(target=_wait_l0_close, daemon=True)
        l0_thr.start()
        for l_i in range(1, 9):
            st_li, _, res_li = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.auth.login", {"password": pw2}, f"f7-lru-{l_i}")
            assert st_li == 200 and "result" in res_li, f"LRU session {l_i} login failed: {st_li} {res_li}"
        l0_thr.join(timeout=10.0)
        ws_l0.close()
        if "err" in l0_res:
            raise l0_res["err"]  # type: ignore[misc]
        assert l0_res.get("code") == 4401, f"Expected WSS 4401 on LRU eviction, got {l0_res.get('code')}"
        st_ev, _, _ = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.auth.session.get", None, "f7-lru-chk", cookie=cookie_l0, csrf=csrf_l0)
        assert st_ev == 401, f"Evicted LRU session expected HTTP 401, got {st_ev}"
        print(f"  PASS (ws_close={close2}, audit_page={seq1}->{seq2}, escaped_id=ok, login+logout+rate_limit_429=ok, lru_evict=4401)")

        # Flow 8: FACTORY_RESET -> WSS 4401, initialized: false, cert serial #2 preserved
        print("[FLOW 8] FACTORY_RESET -> WSS 4401, uninitialized, cert serial #2 preserved")
        st, hdrs, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.auth.login", {"password": pw2}, "f8-1")
        assert st == 200 and "result" in res, f"login before reset failed: {st} {res}"
        cookie3 = parse_cookie(hdrs["set-cookie"])
        ws3 = MinimalWSClient(ip, args.hostname, args.ca_cert, f"https://{args.hostname}", cookie=cookie3)
        assert ws3.handshake_status == 101
        m = con.mark()
        con.send_cmd("FACTORY_RESET")
        con.wait_for(r"\[E2E-CMD\] FACTORY_RESET err=0x0", since=m, timeout=10.0)
        close3 = ws3.wait_close(timeout=5.0)
        ws3.close()
        assert close3 == 4401, f"Expected WSS 4401 on factory reset, got {close3}"
        st, _, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.auth.status", None, "f8-2")
        assert st == 200 and res["result"]["initialized"] is False, f"Expected uninitialized after reset: {res}"
        _, _, _, ser_after_reset = raw_https_request(ip, args.hostname, args.ca_cert, "GET", "/", {"Accept-Encoding": "gzip"})
        assert ser_after_reset == 2, f"Cert serial lost after factory reset: {ser_after_reset}"
        print(f"  PASS (ws_close={close3}, cert_serial={ser_after_reset})")

        # Flow 9: RECOVERY_OPEN -> ETH :80 refused & :443 closed -> RECOVERY_PROBE -> HTTPS resumes READY
        print("[FLOW 9] RECOVERY_OPEN -> ETH isolation -> RECOVERY_PROBE -> HTTPS resumes")
        m = con.mark()
        con.send_cmd("RECOVERY_OPEN")
        con.wait_for(r"\[E2E-CMD\] RECOVERY_OPEN err=0x0", since=m, timeout=10.0)
        con.wait_for(r"\[E2E-EVT\] state \d+ -> 2", since=m, timeout=10.0)
        time.sleep(0.5)
        assert not tcp_open(ip, 80, timeout=1.5), f"ETH port 80 unexpectedly open during recovery!"
        assert not tcp_open(ip, 443, timeout=1.5), f"ETH port 443 unexpectedly open during recovery!"
        m2 = con.mark()
        con.send_cmd("RECOVERY_PROBE")
        probe_line = con.wait_for(r"\[E2E-REC-PROBE\].*ALL=(PASS|FAIL)", since=m2, timeout=15.0)
        print(f"  {probe_line}")
        assert "ALL=PASS" in probe_line, f"Recovery probe failed: {probe_line}"
        con.wait_for(r"\[E2E-EVT\] state 3 -> 4", since=m2, timeout=30.0)
        m3 = con.mark()
        con.send_cmd("PING")
        pong_line = con.wait_for(r"\[E2E-CMD\] PONG ip=([0-9.]+) state=4", since=m3, timeout=5.0)
        mt = re.search(r"ip=([0-9.]+) state=4", pong_line)
        if mt and mt.group(1) != "0.0.0.0":
            ip = mt.group(1)
        time.sleep(0.5)
        st, _, _, ser_resumed = raw_https_request(ip, args.hostname, args.ca_cert, "GET", "/", {"Accept-Encoding": "gzip"})
        assert st == 200 and ser_resumed == 2, f"HTTPS resume failed: st={st} ser={ser_resumed}"
        print(f"  PASS (primary isolated, recovery probes passed, HTTPS resumed ip={ip} serial={ser_resumed})")

        print("\n=== ALL 9 E2E FLOWS PASSED ===")
        if args.save_serial:
            with con.lock:
                text = "\n".join(con.lines) + "\n"
            with open(args.save_serial, "w", encoding="utf-8") as f:
                f.write(text)
        return 0
    finally:
        if args.save_serial:
            with con.lock:
                text = "\n".join(con.lines) + "\n"
            with open(args.save_serial, "w", encoding="utf-8") as f:
                f.write(text)
        con.close()


if __name__ == "__main__":
    sys.exit(main())
