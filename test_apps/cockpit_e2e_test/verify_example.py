#!/usr/bin/env python3
"""Real-board verifier for examples/basic_external_network (P0-2).

Checks: GET / (200 + strict CSP), INIT_OPEN -> auth.initialize, read/write,
stale-version write conflict (-32003), hard reboot, auth.login, and NVS persistence.
"""

import argparse
import gzip
import json
import re
import socket
import ssl
import sys
import threading
import time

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
                with self.lock:
                    self.lines.append(raw.decode("utf-8", errors="replace").rstrip("\r"))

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
                    ln = self.lines[idx]
                    idx += 1
                    if rx.search(ln):
                        return ln
            time.sleep(0.05)
        raise TimeoutError(f"Timeout waiting for /{pattern}/ after {timeout}s")

    def ping(self) -> dict:
        m = self.mark()
        self.send_cmd("PING")
        ln = self.wait_for(r"\[EX-CMD\] PONG ip=([0-9.]+) state=(\d+) admin=(\d+) init_win=(\d+)", since=m, timeout=3.0)
        mt = re.search(r"ip=([0-9.]+) state=(\d+) admin=(\d+) init_win=(\d+)", ln)
        assert mt is not None
        return {"ip": mt.group(1), "state": int(mt.group(2)), "admin": int(mt.group(3)), "init_win": int(mt.group(4))}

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


def wait_ready(con: SerialConsole, timeout: float = 35.0) -> dict:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            p = con.ping()
            if p["ip"] != "0.0.0.0" and p["state"] == 4:
                return p
        except Exception:
            time.sleep(0.5)
    raise RuntimeError("Example did not reach STATE_READY (4) with IP")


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


def http_req(ip: str, hostname: str, ca_path: str, method: str, path: str, body: bytes | None = None,
             cookie: str | None = None, csrf: str | None = None) -> tuple[int, dict[str, str], bytes]:
    ctx = ssl.create_default_context(ssl.Purpose.SERVER_AUTH, cafile=ca_path)
    ctx.check_hostname = True
    raw = socket.create_connection((ip, 443), timeout=45.0)
    with ctx.wrap_socket(raw, server_hostname=hostname) as s:
        s.settimeout(45.0)
        hdrs = [
            f"{method} {path} HTTP/1.1",
            f"Host: {hostname}",
            f"Origin: https://{hostname}",
            "Connection: close",
        ]
        if body is not None:
            hdrs.append("Content-Type: application/json")
            hdrs.append(f"Content-Length: {len(body)}")
        if cookie:
            hdrs.append(f"Cookie: {cookie}")
        if csrf:
            hdrs.append(f"X-CSRF-Token: {csrf}")
        payload = ("\r\n".join(hdrs) + "\r\n\r\n").encode("latin1") + (body or b"")
        s.sendall(payload)
        buf = bytearray()
        end = _recv_until(s, buf, b"\r\n\r\n")
        head_raw = bytes(buf[:end])
        del buf[:end + 4]
        lines = head_raw.decode("latin1").split("\r\n")
        status = int(lines[0].split(" ", 2)[1])
        rh: dict[str, str] = {}
        for ln in lines[1:]:
            if ":" in ln:
                k, v = ln.split(":", 1)
                rh[k.strip().lower()] = v.strip()
        if rh.get("transfer-encoding", "").lower() == "chunked":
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
            rbody = bytes(out)
        elif "content-length" in rh:
            rbody = _recv_exact(s, buf, int(rh["content-length"]))
        else:
            rbody = bytes(buf)
    if rh.get("content-encoding", "").lower() == "gzip":
        rbody = gzip.decompress(rbody)
    return status, rh, rbody


def rpc(ip, hostname, ca_path, method, params, req_id, cookie=None, csrf=None):
    obj = {"jsonrpc": "2.0", "id": req_id, "method": method}
    if params is not None:
        obj["params"] = params
    st, rh, rbody = http_req(ip, hostname, ca_path, "POST", "/rpc", json.dumps(obj).encode("utf-8"), cookie, csrf)
    return st, rh, json.loads(rbody.decode("utf-8"))


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="/dev/ttyACM0")
    ap.add_argument("--hostname", default="esp-demo.local")
    ap.add_argument("--ca-cert", default="../../examples/basic_external_network/main/certs/demo_ca.pem")
    ap.add_argument("--password", default="Demo-Pass!2026#9")
    ap.add_argument("--label", default="config_b_eth")
    ap.add_argument("--reset-on-start", action="store_true")
    ap.add_argument("--save-serial", default=None)
    args = ap.parse_args()

    con = SerialConsole(args.port)
    try:
        if args.reset_on_start:
            print(f"[EX {args.label}] Resetting board to capture clean boot banner...")
            con.hard_reset()
            time.sleep(1.5)
        p = wait_ready(con)
        ip = p["ip"]
        print(f"[EX {args.label}] READY: {p}")

        st, rh, _ = http_req(ip, args.hostname, args.ca_cert, "GET", "/")
        assert st == 200 and "content-security-policy" in rh and "base-uri 'none'" in rh["content-security-policy"]
        print(f"[PASS] GET / 200 CSP ok")

        m = con.mark()
        con.send_cmd("INIT_OPEN")
        con.wait_for(r"\[EX-CMD\] INIT_OPEN err=0x0", since=m, timeout=5.0)
        st, rh, res = rpc(ip, args.hostname, args.ca_cert, "esp_cockpit.auth.initialize", {"password": args.password}, "i1")
        assert st == 200 and "result" in res, (st, res)
        cookie = rh["set-cookie"].split(";", 1)[0].strip()
        csrf = res["result"]["csrfToken"]
        print("[PASS] auth.initialize 200")

        read_p = {"items": [{"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "enabled"}},
                            {"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "setpoint"}}]}
        st, _, r1 = rpc(ip, args.hostname, args.ca_cert, "esp_cockpit.read", read_p, "r1", cookie, csrf)
        assert st == 200 and "result" in r1
        items = {it["path"]["attributeId"]: it for it in r1["result"]["items"]}
        en_ver = items["enabled"]["version"]
        sp_ver = items["setpoint"]["version"]
        print(f"[PASS] read initial enabled={items['enabled']['value']}({en_ver}) setpoint={items['setpoint']['value']}({sp_ver})")

        write_p = {"items": [
            {"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "enabled"}, "expectedVersion": en_ver, "value": True},
            {"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "setpoint"}, "expectedVersion": sp_ver, "value": 77},
        ]}
        st, _, w1 = rpc(ip, args.hostname, args.ca_cert, "esp_cockpit.write", write_p, "w1", cookie, csrf)
        assert st == 200 and all(it.get("status") == "ok" for it in w1["result"]["items"]), w1
        print("[PASS] write enabled=true setpoint=77")

        # Stale-version write MUST return -32003 conflict.
        st, _, w2 = rpc(ip, args.hostname, args.ca_cert, "esp_cockpit.write", write_p, "w2", cookie, csrf)
        assert st == 200 and all(it.get("error", {}).get("code") == -32003 for it in w2["result"]["items"]), w2
        print("[PASS] stale-version write returned -32003 conflict")

        # Verify capabilities, clusters, commands, and custom methods.
        st, _, caps_resp = rpc(ip, args.hostname, args.ca_cert, "esp_cockpit.capabilities.get", None, "c1", cookie, csrf)
        assert st == 200 and "result" in caps_resp, (st, caps_resp)
        caps_res = caps_resp["result"]
        cl_keys = {(c["endpointId"], c["clusterId"]) for c in caps_res["clusters"]}
        assert {("0", "demo"), ("ch1", "io")}.issubset(cl_keys), cl_keys
        for cap in ("demo.all_data_types", "demo.async_operations", "demo.nvs_persistence"):
            assert cap in caps_res.get("capabilities", []), caps_res.get("capabilities")
        for mname in ("com.example.esp_cockpit_demo.ping", "com.example.esp_cockpit_demo.get_summary"):
            assert mname in caps_res.get("methods", []), caps_res.get("methods")
        print("[PASS] capabilities.get exposes 2 clusters, 3 capabilities, 2 custom methods")

        # Verify write-only api_token omits value and uptime_sec is decimal string.
        demo_rd = {"items": [
            {"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "temperature"}},
            {"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "mode"}},
            {"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "device_name"}},
            {"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "api_token"}},
            {"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "uptime_sec"}},
        ]}
        st, _, dr = rpc(ip, args.hostname, args.ca_cert, "esp_cockpit.read", demo_rd, "dr1", cookie, csrf)
        assert st == 200 and "result" in dr, (st, dr)
        dmap = {it["path"]["attributeId"]: it for it in dr["result"]["items"]}
        assert "value" not in dmap["api_token"], dmap["api_token"]
        assert isinstance(dmap["uptime_sec"]["value"], str) and dmap["uptime_sec"]["value"].isdigit(), dmap["uptime_sec"]
        print("[PASS] 0/demo extended attrs (double/enum/string/write-only/uint64) ok")

        # Verify ch1/io all new types (int64, uint64, bitmap, raw, struct, array<int>, array<struct>).
        io_rd = {"items": [
            {"path": {"endpointId": "ch1", "clusterId": "io", "attributeId": aid}}
            for aid in ("pulse_counter", "energy_wh", "alarm_mask", "calib_blob", "schedule", "pwm_curve", "presets")
        ]}
        st, _, ior = rpc(ip, args.hostname, args.ca_cert, "esp_cockpit.read", io_rd, "ior1", cookie, csrf)
        assert st == 200 and "result" in ior, (st, ior)
        imap = {it["path"]["attributeId"]: it for it in ior["result"]["items"]}
        assert imap["pulse_counter"]["value"] == "-5000", imap["pulse_counter"]
        assert imap["energy_wh"]["value"] == "1250", imap["energy_wh"]
        assert imap["alarm_mask"]["value"] == "0x3", imap["alarm_mask"]
        assert imap["calib_blob"]["value"] == "3q2+7w==", imap["calib_blob"]
        assert imap["schedule"]["value"] == {"hour": 8, "minute": 30, "enabled": True, "note": "Morning"}, imap["schedule"]
        assert imap["pwm_curve"]["value"] == [10, 35, 70, 100], imap["pwm_curve"]
        assert len(imap["presets"]["value"]) == 3 and imap["presets"]["value"][1]["name"] == "Comfort", imap["presets"]
        print("[PASS] ch1/io initial read (all composite & 64-bit/bitmap/raw types) ok")

        io_wr = {"items": [
            {"path": {"endpointId": "ch1", "clusterId": "io", "attributeId": "pulse_counter"}, "expectedVersion": imap["pulse_counter"]["version"], "value": "3000"},
            {"path": {"endpointId": "ch1", "clusterId": "io", "attributeId": "alarm_mask"}, "expectedVersion": imap["alarm_mask"]["version"], "value": "0x9"},
            {"path": {"endpointId": "ch1", "clusterId": "io", "attributeId": "schedule"}, "expectedVersion": imap["schedule"]["version"], "value": {"hour": 19, "minute": 45, "enabled": False}},
            {"path": {"endpointId": "ch1", "clusterId": "io", "attributeId": "pwm_curve"}, "expectedVersion": imap["pwm_curve"]["version"], "value": [0, 50, 100]},
        ]}
        st, _, iow = rpc(ip, args.hostname, args.ca_cert, "esp_cockpit.write", io_wr, "iow1", cookie, csrf)
        assert st == 200 and all(it.get("status") == "ok" for it in iow["result"]["items"]), iow
        print("[PASS] ch1/io write (int64, bitmap, struct w/ omitted optional, array) ok")

        # Cluster sync command: ch1/io.apply_calib (raw arg -> int32 byte length).
        st, _, cmd1 = rpc(ip, args.hostname, args.ca_cert, "esp_cockpit.invoke",
                          {"endpointId": "ch1", "clusterId": "io", "commandId": "apply_calib", "arguments": {"payload": "AQIDBA=="}},
                          "cmd1", cookie, csrf)
        assert st == 200 and cmd1["result"]["status"] == "completed" and cmd1["result"]["result"] == 4, cmd1
        print("[PASS] ch1/io command apply_calib returned 4")

        # Cluster async command: 0/demo.self_test with progress polling.
        st, _, cmd2 = rpc(ip, args.hostname, args.ca_cert, "esp_cockpit.invoke",
                          {"endpointId": "0", "clusterId": "demo", "commandId": "self_test", "arguments": {"steps": 2}},
                          "cmd2", cookie, csrf)
        assert st == 200 and cmd2["result"]["status"] == "accepted", cmd2
        op_id = cmd2["result"]["operationId"]
        op_res = None
        for _ in range(30):
            st, _, opq = rpc(ip, args.hostname, args.ca_cert, "esp_cockpit.operation.get",
                             {"operationId": op_id}, "opq", cookie, csrf)
            if opq.get("result", {}).get("state") == "succeeded":
                op_res = opq["result"]
                break
            time.sleep(0.15)
        assert op_res is not None and op_res["result"] == "Self-test passed (2/2)", op_res
        print("[PASS] 0/demo async command self_test completed: Self-test passed (2/2)")

        # Custom app methods: ping, get_summary (struct result), and simulated app error 1001.
        st, _, mp = rpc(ip, args.hostname, args.ca_cert, "com.example.esp_cockpit_demo.ping",
                        {"message": "hello"}, "mp1", cookie, csrf)
        assert st == 200 and mp["result"]["status"] == "completed" and mp["result"]["result"] == "pong: hello", mp
        st, _, ms = rpc(ip, args.hostname, args.ca_cert, "com.example.esp_cockpit_demo.get_summary",
                        {}, "ms1", cookie, csrf)
        assert st == 200 and ms["result"]["status"] == "completed" and ms["result"]["result"]["setpoint"] == 77, ms
        st, _, me = rpc(ip, args.hostname, args.ca_cert, "com.example.esp_cockpit_demo.get_summary",
                        {"simulate_error": True}, "me1", cookie, csrf)
        assert st == 200 and me.get("error", {}).get("code") == 1001, me
        print("[PASS] custom methods ping, get_summary (struct), and app error 1001 ok")

        # Reboot and confirm app NVS persisted enabled=true, setpoint=77.
        print("[EX] Hard resetting board to verify NVS persistence...")
        con.hard_reset()
        time.sleep(2.0)
        p2 = wait_ready(con)
        ip = p2["ip"]
        assert p2["admin"] == 1
        st, rh, res = rpc(ip, args.hostname, args.ca_cert, "esp_cockpit.auth.login", {"password": args.password}, "l1")
        assert st == 200 and "result" in res, (st, res)
        cookie = rh["set-cookie"].split(";", 1)[0].strip()
        csrf = res["result"]["csrfToken"]
        st, _, r2 = rpc(ip, args.hostname, args.ca_cert, "esp_cockpit.read", read_p, "r2", cookie, csrf)
        items2 = {it["path"]["attributeId"]: it for it in r2["result"]["items"]}
        assert items2["enabled"]["value"] is True and items2["setpoint"]["value"] == 77, items2
        print(f"[PASS] Persisted across reboot: enabled={items2['enabled']['value']} setpoint={items2['setpoint']['value']}")

        print(f"\n=== EXAMPLE {args.label} VERIFICATION PASSED ===")
        return 0
    finally:
        if args.save_serial:
            with con.lock:
                open(args.save_serial, "w", encoding="utf-8").write("\n".join(con.lines) + "\n")
        con.close()


if __name__ == "__main__":
    sys.exit(main())
