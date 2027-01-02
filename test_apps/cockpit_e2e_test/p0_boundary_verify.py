#!/usr/bin/env python3
"""P0-1 real-board boundary verifier for ESP-Cockpit on ESP32-S31.

Verifies:
  1. Embedded WebUI baseline (HTTP 200, ETag, CSP)
  2. Flash FS WebUI install: bad ECDSA signature rejected, valid signed v2 accepted
     (live GET / serves v2 with new ETag and strict 'none' CSP), v1 downgrade rejected
  3. Reboot startup fallback when /spiffs/webui.gz contains an invalid signature
  4. Trusted UTC live cert expiry:
     - untrusted clock past notAfter does NOT lock HTTPS
     - trusted clock within warning window sets expiry_warning=1 and keeps HTTPS open
     - trusted clock past notAfter emits CERT_EXPIRED, locks HTTPS (port 443 closed)
     - clearing trusted_utc unlocks HTTPS and restores GET / 200
"""

import argparse
import datetime
import gzip
import re
import socket
import ssl
import sys
import threading
import time

from cryptography import x509
import serial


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
            try:
                data = self.ser.read(4096)
            except serial.SerialException:
                break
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
        self.ser.write(("\n" + cmd + "\n").encode("ascii"))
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

    def ping(self, timeout: float = 3.0) -> dict:
        m = self.mark()
        self.send_cmd("PING")
        line = self.wait_for(r"\[E2E-CMD\] PONG ip=([0-9.]+) state=(\d+)", since=m, timeout=timeout)
        mt = re.search(r"ip=([0-9.]+) state=(\d+)", line)
        assert mt is not None
        return {"ip": mt.group(1), "state": int(mt.group(2))}

    def hard_reset(self):
        self.ser.dtr = False
        self.ser.rts = True
        time.sleep(0.15)
        self.ser.rts = False
        time.sleep(0.15)

    def close(self):
        self.stop_evt.set()
        self.thread.join(timeout=1.0)
        self.ser.close()


def wait_ready(con: SerialConsole, timeout: float = 30.0) -> str:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            p = con.ping(timeout=2.0)
            if p["ip"] != "0.0.0.0" and p["state"] == 4:
                return p["ip"]
        except Exception:
            time.sleep(0.5)
    raise RuntimeError("Device did not reach STATE_READY (4) with IP")


def _recv_until(sock: ssl.SSLSocket, buf: bytearray, marker: bytes) -> int:
    while True:
        idx = buf.find(marker)
        if idx >= 0:
            return idx
        chunk = sock.recv(8192)
        if not chunk:
            raise EOFError("TLS socket closed")
        buf.extend(chunk)


def _recv_exact(sock: ssl.SSLSocket, buf: bytearray, n: int) -> bytes:
    while len(buf) < n:
        chunk = sock.recv(8192)
        if not chunk:
            raise EOFError("TLS socket closed")
        buf.extend(chunk)
    out = bytes(buf[:n])
    del buf[:n]
    return out


def https_get_root(ip: str, hostname: str, ca_path: str, timeout: float = 5.0) -> tuple[int, dict[str, str], bytes]:
    ctx = ssl.create_default_context(ssl.Purpose.SERVER_AUTH, cafile=ca_path)
    ctx.check_hostname = True
    raw = socket.create_connection((ip, 443), timeout=timeout)
    with ctx.wrap_socket(raw, server_hostname=hostname) as s:
        s.settimeout(timeout)
        s.sendall((f"GET / HTTP/1.1\r\nHost: {hostname}\r\nConnection: close\r\n\r\n").encode("latin1"))
        buf = bytearray()
        end = _recv_until(s, buf, b"\r\n\r\n")
        head_raw = bytes(buf[:end])
        del buf[:end + 4]
        lines = head_raw.decode("latin1").split("\r\n")
        status = int(lines[0].split(" ", 2)[1])
        hdrs = {}
        for ln in lines[1:]:
            if ":" in ln:
                k, v = ln.split(":", 1)
                hdrs[k.strip().lower()] = v.strip()
        if hdrs.get("transfer-encoding", "").lower() == "chunked":
            out = bytearray()
            while True:
                e = _recv_until(s, buf, b"\r\n")
                sz = int(bytes(buf[:e]).split(b";", 1)[0], 16)
                del buf[:e + 2]
                if sz == 0:
                    _recv_exact(s, buf, 2)
                    break
                out.extend(_recv_exact(s, buf, sz))
                _recv_exact(s, buf, 2)
            body = bytes(out)
        elif "content-length" in hdrs:
            body = _recv_exact(s, buf, int(hdrs["content-length"]))
        else:
            body = bytes(buf)
            while True:
                try:
                    chunk = s.recv(8192)
                except socket.timeout:
                    break
                if not chunk:
                    break
                body += chunk
    if hdrs.get("content-encoding", "").lower() == "gzip":
        body = gzip.decompress(body)
    return status, hdrs, body


def port_443_closed(ip: str, timeout: float = 2.0) -> bool:
    try:
        with socket.create_connection((ip, 443), timeout=timeout):
            return False
    except OSError:
        return True


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="/dev/ttyACM0")
    ap.add_argument("--hostname", default="esp-cockpit-e2e.local")
    ap.add_argument("--ca-cert", default="main/certs/ca_cert.pem")
    ap.add_argument("--dev-cert", default=None, help="Optional leaf cert PEM; defaults to live peer cert")
    ap.add_argument("--save-serial", default=None)
    args = ap.parse_args()

    con = SerialConsole(args.port)
    try:
        # Ensure clean SPIFFS before starting.
        ip = wait_ready(con)
        if args.dev_cert is not None:
            cert = x509.load_pem_x509_certificate(open(args.dev_cert, "rb").read())
        else:
            ctx = ssl.create_default_context(ssl.Purpose.SERVER_AUTH, cafile=args.ca_cert)
            ctx.check_hostname = True
            with socket.create_connection((ip, 443), timeout=5.0) as raw_sock:
                with ctx.wrap_socket(raw_sock, server_hostname=args.hostname) as tls_sock:
                    der = tls_sock.getpeercert(binary_form=True)
                    assert der is not None, "Missing live peer certificate"
                    cert = x509.load_der_x509_certificate(der)
        not_after_unix = int(cert.not_valid_after_utc.timestamp())
        print(f"[P0-1] Device cert notAfterUnix={not_after_unix} ({cert.not_valid_after_utc.isoformat()})")
        m = con.mark()
        con.send_cmd("WEBUI_CLEAR_FS")
        con.wait_for(r"\[E2E-CMD\] WEBUI_CLEAR_FS ok=1", since=m, timeout=5.0)
        print(f"[P0-1] Rebooting cleanly onto embedded WebUI (ip={ip})...")
        con.hard_reset()
        time.sleep(2.0)
        ip = wait_ready(con)

        # 1. Baseline embedded WebUI.
        st, hdrs, body = https_get_root(ip, args.hostname, args.ca_cert)
        assert st == 200 and "content-security-policy" in hdrs and "etag" in hdrs
        emb_etag = hdrs["etag"]
        print(f"[PASS] 1. Embedded GET / 200 etag={emb_etag} len={len(body)}")

        # 2. Flash FS WebUI install tests.
        m = con.mark()
        con.send_cmd("WEBUI_TEST")
        line = con.wait_for(
            r"\[E2E-CMD\] WEBUI_TEST badsig=(0x[0-9a-f]+) valid=(0x[0-9a-f]+) downgrade=(0x[0-9a-f]+)",
            since=m,
            timeout=15.0,
        )
        mt = re.search(r"badsig=(0x[0-9a-f]+) valid=(0x[0-9a-f]+) downgrade=(0x[0-9a-f]+)", line)
        assert mt is not None
        err_bad, err_ok, err_down = int(mt.group(1), 16), int(mt.group(2), 16), int(mt.group(3), 16)
        print(f"[P0-1] WEBUI_TEST badsig=0x{err_bad:x} valid=0x{err_ok:x} downgrade=0x{err_down:x}")
        assert err_bad != 0, "Bad signature MUST fail"
        assert err_ok == 0, "Valid signed v2 MUST succeed"
        assert err_down == 0x10A, f"Downgrade MUST return ESP_ERR_INVALID_VERSION (0x10a), got 0x{err_down:x}"

        st2, hdrs2, body2 = https_get_root(ip, args.hostname, args.ca_cert)
        assert st2 == 200 and hdrs2["etag"] != emb_etag
        assert b"Updated Flash WebUI v2" in body2
        assert "script-src 'none'" in hdrs2["content-security-policy"]
        print(f"[PASS] 2. Flash FS v2 served live etag={hdrs2['etag']} csp={hdrs2['content-security-policy']}")

        # 3. Startup fallback on corrupt/bad-sig /spiffs/webui.gz.
        m = con.mark()
        con.send_cmd("WEBUI_CORRUPT_FS")
        con.wait_for(r"\[E2E-CMD\] WEBUI_CORRUPT_FS ok=1", since=m, timeout=5.0)
        con.hard_reset()
        time.sleep(2.0)
        ip = wait_ready(con)
        st3, hdrs3, body3 = https_get_root(ip, args.hostname, args.ca_cert)
        assert st3 == 200 and hdrs3["etag"] == emb_etag
        print(f"[PASS] 3. Corrupt FS safely fell back to embedded WebUI etag={hdrs3['etag']}")

        m = con.mark()
        con.send_cmd("WEBUI_CLEAR_FS")
        con.wait_for(r"\[E2E-CMD\] WEBUI_CLEAR_FS ok=1", since=m, timeout=5.0)

        # 4a. Untrusted clock past notAfter does NOT lock HTTPS.
        m = con.mark()
        con.send_cmd(f"TIME_SET {not_after_unix + 3600} 0")
        line = con.wait_for(r"\[E2E-CMD\] TIME_SET utc=\d+ trusted=0 locked=(\d+) expired=(\d+) warning=(\d+)", since=m, timeout=5.0)
        assert "locked=0 expired=0" in line, line
        time.sleep(0.5)
        st4a, _, _ = https_get_root(ip, args.hostname, args.ca_cert)
        assert st4a == 200
        print(f"[PASS] 4a. Untrusted clock past notAfter stays unlocked: {line}")

        # 4b. Trusted clock inside 30-day warning window sets warning=1, keeps HTTPS open.
        m = con.mark()
        con.send_cmd(f"TIME_SET {not_after_unix - 86400} 1")
        line = con.wait_for(r"\[E2E-CMD\] TIME_SET utc=\d+ trusted=1 locked=(\d+) expired=(\d+) warning=(\d+)", since=m, timeout=5.0)
        assert "locked=0 expired=0 warning=1" in line, line
        time.sleep(0.5)
        st4b, _, _ = https_get_root(ip, args.hostname, args.ca_cert)
        assert st4b == 200
        print(f"[PASS] 4b. Trusted clock within warning window: {line}")

        # 4c. Trusted clock past notAfter emits CERT_EXPIRED and closes port 443.
        m = con.mark()
        con.send_cmd(f"TIME_SET {not_after_unix + 3600} 1")
        line = con.wait_for(r"\[E2E-CMD\] TIME_SET utc=\d+ trusted=1 locked=(\d+) expired=(\d+) warning=(\d+)", since=m, timeout=5.0)
        assert "locked=1 expired=1" in line, line
        con.wait_for(r"\[E2E-EVT\] CERT_EXPIRED", since=m, timeout=5.0)
        closed = False
        for _ in range(20):
            if port_443_closed(ip):
                closed = True
                break
            time.sleep(0.25)
        assert closed, "Port 443 MUST be closed when cert is expired under trusted UTC"
        print(f"[PASS] 4c. Trusted expired cert emitted CERT_EXPIRED and closed port 443: {line}")

        # 4d. Clearing trusted_utc unlocks HTTPS and restores port 443.
        m = con.mark()
        con.send_cmd(f"TIME_SET {not_after_unix + 3600} 0")
        line = con.wait_for(r"\[E2E-CMD\] TIME_SET utc=\d+ trusted=0 locked=(\d+) expired=(\d+) warning=(\d+)", since=m, timeout=5.0)
        assert "locked=0 expired=0" in line, line
        recovered = False
        for _ in range(20):
            try:
                st4d, _, _ = https_get_root(ip, args.hostname, args.ca_cert)
                if st4d == 200:
                    recovered = True
                    break
            except Exception:
                time.sleep(0.25)
        assert recovered, "Port 443 MUST recover after clearing trusted_utc"
        print(f"[PASS] 4d. Clearing trusted_utc restored HTTPS GET / 200: {line}")

        # 4e. Trusted clock before notBefore (2000-01-01 UTC) locks HTTPS and emits CERT_EXPIRED.
        m = con.mark()
        con.send_cmd("TIME_SET 946684800 1")
        line = con.wait_for(r"\[E2E-CMD\] TIME_SET utc=\d+ trusted=1 locked=(\d+) expired=(\d+) warning=(\d+)", since=m, timeout=5.0)
        assert "locked=1 expired=1" in line, line
        con.wait_for(r"\[E2E-EVT\] CERT_EXPIRED", since=m, timeout=5.0)
        closed_nbf = False
        for _ in range(20):
            if port_443_closed(ip):
                closed_nbf = True
                break
            time.sleep(0.25)
        assert closed_nbf, "Port 443 MUST be closed when now < notBefore under trusted UTC"
        print(f"[PASS] 4e. Trusted clock before notBefore locked HTTPS and closed port 443: {line}")

        # Restore wall clock to sane current UTC (untrusted) and confirm HTTPS resumes.
        m = con.mark()
        con.send_cmd(f"TIME_SET {int(datetime.datetime.now(datetime.timezone.utc).timestamp())} 0")
        line = con.wait_for(r"\[E2E-CMD\] TIME_SET utc=\d+ trusted=0 locked=(\d+) expired=(\d+) warning=(\d+)", since=m, timeout=5.0)
        assert "locked=0 expired=0" in line, line
        recovered_nbf = False
        for _ in range(20):
            try:
                st4e, _, _ = https_get_root(ip, args.hostname, args.ca_cert)
                if st4e == 200:
                    recovered_nbf = True
                    break
            except Exception:
                time.sleep(0.25)
        assert recovered_nbf, "Port 443 MUST recover after clearing trusted_utc from notBefore lock"
        print(f"[PASS] 4f. Restored untrusted UTC and HTTPS GET / 200: {line}")
        print("\n=== ALL P0-1 BOUNDARY CHECKS PASSED ===")
        return 0
    finally:
        if args.save_serial:
            with con.lock:
                open(args.save_serial, "w", encoding="utf-8").write("\n".join(con.lines) + "\n")
        con.close()


if __name__ == "__main__":
    sys.exit(main())
