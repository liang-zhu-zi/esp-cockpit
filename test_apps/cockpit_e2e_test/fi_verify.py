#!/usr/bin/env python3
"""Real-board white-box fault injection verifier (FI-01..FI-05) for ESP-Cockpit.

Requires test_apps/cockpit_e2e_test built with CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION=y
(build in a scratch directory; never commit FI enabled in sdkconfig.defaults).
"""

import argparse
import json
import re
import socket
import sys
import time

from e2e_verify import (
    MinimalWSClient,
    SerialConsole,
    parse_cookie,
    raw_https_request,
    rpc_call,
    sign_csr_with_ca,
)


def wait_ready(con: SerialConsole, since: int = 0, timeout: float = 40.0) -> tuple[str, int]:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        m = max(since, con.mark())
        try:
            con.send_cmd("PING")
            ln = con.wait_for(
                r"\[E2E-CMD\] PONG ip=([0-9.]+) state=(\d+) admin=(\d+)",
                since=m,
                timeout=2.0,
            )
            mt = re.search(r"ip=([0-9.]+) state=(\d+) admin=(\d+)", ln)
            if mt and mt.group(1) != "0.0.0.0" and int(mt.group(2)) == 4:
                return mt.group(1), int(mt.group(3))
        except Exception:
            time.sleep(0.5)
    raise RuntimeError("Board did not reach STATE_READY (4) with IP")


def get_fi_status(con: SerialConsole) -> dict[str, int]:
    m = con.mark()
    con.send_cmd("FI_STATUS")
    ln = con.wait_for(
        r"\[E2E-CMD\] FI_STATUS h1=(\d+) h2=(\d+) h3=(\d+) h4=(\d+) h5=(\d+) refresh_fault=(\d+) refresh_reason=(\d+) refresh_err=(0x[0-9a-f]+)",
        since=m,
        timeout=5.0,
    )
    mt = re.search(
        r"h1=(\d+) h2=(\d+) h3=(\d+) h4=(\d+) h5=(\d+) refresh_fault=(\d+) refresh_reason=(\d+) refresh_err=(0x[0-9a-f]+)",
        ln,
    )
    assert mt is not None
    return {
        "h1": int(mt.group(1)),
        "h2": int(mt.group(2)),
        "h3": int(mt.group(3)),
        "h4": int(mt.group(4)),
        "h5": int(mt.group(5)),
        "refresh_fault": int(mt.group(6)),
        "refresh_reason": int(mt.group(7)),
        "refresh_err": int(mt.group(8), 16),
    }


def fi_reset(con: SerialConsole):
    m = con.mark()
    con.send_cmd("FI_RESET")
    con.wait_for(r"\[E2E-CMD\] FI_RESET ok", since=m, timeout=5.0)


def fi_arm(con: SerialConsole, hook: int, sub_op: int, skip: int, one_shot: int, mode: int = 0):
    m = con.mark()
    con.send_cmd(f"FI_ARM {hook} {sub_op} {skip} {one_shot} {mode}")
    con.wait_for(rf"\[E2E-CMD\] FI_ARM hook={hook} sub={sub_op} skip={skip} one_shot={one_shot} mode={mode}", since=m, timeout=5.0)


def ensure_session(con: SerialConsole, ip: str, hostname: str, ca_cert: str, password: str, admin: int) -> tuple[str, str]:
    if admin == 0:
        m = con.mark()
        con.send_cmd("INIT_OPEN")
        con.wait_for(r"\[E2E-CMD\] INIT_OPEN err=0x0", since=m, timeout=5.0)
        st, hdrs, res = rpc_call(ip, hostname, ca_cert, "esp_cockpit.auth.initialize", {"password": password}, "fi-init")
        assert st == 200 and res and "result" in res, f"init failed: {st} {res}"
        return parse_cookie(hdrs["set-cookie"]), res["result"]["csrfToken"]
    st, hdrs, res = rpc_call(ip, hostname, ca_cert, "esp_cockpit.auth.login", {"password": password}, "fi-login")
    if st != 200 or not res or "result" not in res:
        m = con.mark()
        con.send_cmd("FACTORY_RESET")
        con.wait_for(r"\[E2E-CMD\] FACTORY_RESET err=0x0", since=m, timeout=10.0)
        m = con.mark()
        con.send_cmd("INIT_OPEN")
        con.wait_for(r"\[E2E-CMD\] INIT_OPEN err=0x0", since=m, timeout=5.0)
        st, hdrs, res = rpc_call(ip, hostname, ca_cert, "esp_cockpit.auth.initialize", {"password": password}, "fi-reinit")
    assert st == 200 and res and "result" in res, f"auth failed: {st} {res}"
    return parse_cookie(hdrs["set-cookie"]), res["result"]["csrfToken"]


def login(ip: str, hostname: str, ca_cert: str, password: str, req_id: str) -> tuple[str, str]:
    for _ in range(10):
        try:
            st, hdrs, res = rpc_call(ip, hostname, ca_cert, "esp_cockpit.auth.login", {"password": password}, req_id)
            if st == 200 and res and "result" in res:
                return parse_cookie(hdrs["set-cookie"]), res["result"]["csrfToken"]
            if st == 429:
                time.sleep(1.0)
                continue
            raise RuntimeError(f"login failed: {st} {res}")
        except (OSError, EOFError):
            time.sleep(0.5)
    raise RuntimeError("login retry exhausted")


def get_cert_serial(ip: str, hostname: str, ca_cert: str) -> int:
    for _ in range(20):
        try:
            st, _, _, ser = raw_https_request(ip, hostname, ca_cert, "GET", "/", {"Accept-Encoding": "gzip"}, timeout=5.0)
            if st == 200 and ser is not None:
                return ser
        except Exception:
            time.sleep(0.3)
    raise RuntimeError("Failed to read TLS certificate serial")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="/dev/ttyACM0")
    ap.add_argument("--hostname", default="esp-cockpit-e2e.local")
    ap.add_argument("--ca-cert", default="main/certs/ca_cert.pem")
    ap.add_argument("--ca-key", default="certs_host/ca_key.pem")
    ap.add_argument("--password", default="FI-Test-Pass!2026#9")
    ap.add_argument("--save-serial", default=None)
    args = ap.parse_args()

    con = SerialConsole(args.port)
    try:
        # Capture boot banner from hard reset if caller wants clean App version line.
        print("[FI] Resetting board to capture clean boot banner...")
        con.ser.dtr = False
        con.ser.rts = True
        time.sleep(0.15)
        con.ser.rts = False
        time.sleep(1.5)

        ip, admin = wait_ready(con)
        print(f"[FI] Device READY ip={ip} admin={admin}")
        # Confirm FI commands exist in this firmware.
        fs0 = get_fi_status(con)
        print(f"[FI] Initial FI_STATUS: {fs0}")
        fi_reset(con)

        cookie, csrf = ensure_session(con, ip, args.hostname, args.ca_cert, args.password, admin)

        # ---- FI-01: Subscription snapshot race ----
        print("[FI-01] SUB_SNAPSHOT_RACE")
        fi_reset(con)
        fi_arm(con, hook=1, sub_op=0, skip=0, one_shot=1, mode=1)
        m = con.mark()
        ws1 = MinimalWSClient(ip, args.hostname, args.ca_cert, f"https://{args.hostname}", cookie=cookie)
        assert ws1.handshake_status == 101
        ws1.send_text(json.dumps({
            "jsonrpc": "2.0", "id": "fi01-sub", "method": "esp_cockpit.subscribe",
            "params": {"items": [{"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "setpoint"}}]}
        }))
        sub_ack = ws1.recv_json(timeout=5.0)
        assert "result" in sub_ack, f"FI-01 subscribe failed: {sub_ack}"
        mut_ln = con.wait_for(r"\[E2E-FI\] FI01_MUTATED setpoint=(\d+) ver=(s\d+)", since=m, timeout=5.0)
        mt = re.search(r"setpoint=(\d+) ver=(s\d+)", mut_ln)
        assert mt is not None
        expected_val, expected_ver = int(mt.group(1)), mt.group(2)
        notif = ws1.recv_json(timeout=5.0)
        assert notif.get("method") == "esp_cockpit.subscription.report", f"FI-01 missing immediate report: {notif}"
        upd = notif["params"]["updates"][0]
        assert upd["value"] == expected_val and upd["version"] == expected_ver, f"FI-01 mismatch: expected {expected_val}/{expected_ver}, got {upd}"
        fs1 = get_fi_status(con)
        assert fs1["h1"] >= 1, f"FI-01 hit count did not increment: {fs1}"
        ws1.close()
        print(f"  PASS (val={upd['value']}, ver={upd['version']}, seq={upd['sequence']}, h1={fs1['h1']})")

        # ---- FI-02: Provisional subscription budget exhausted ----
        print("[FI-02] SUB_BUDGET_EXHAUSTED")
        fi_reset(con)
        fi_arm(con, hook=2, sub_op=0, skip=0, one_shot=1, mode=0)
        ws2 = MinimalWSClient(ip, args.hostname, args.ca_cert, f"https://{args.hostname}", cookie=cookie)
        assert ws2.handshake_status == 101
        ws2.send_text(json.dumps({
            "jsonrpc": "2.0", "id": "fi02-sub", "method": "esp_cockpit.subscribe",
            "params": {"items": [{"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "setpoint"}}]}
        }))
        op2, data2 = ws2.recv_frame(timeout=5.0)
        saw_terminated = False
        outcome = ""
        if op2 == 0x1:
            txt = data2.decode("utf-8", errors="replace")
            if "subscription.terminated" in txt:
                saw_terminated = True
            obj = json.loads(txt)
            assert obj.get("error", {}).get("code") == -32005, f"FI-02 expected -32005, got {obj}"
            outcome = "error -32005"
        elif op2 == 0x8:
            outcome = "ws_close"
        else:
            raise AssertionError(f"FI-02 unexpected frame op={op2} data={data2!r}")
        assert not saw_terminated, "FI-02 MUST NOT send subscription.terminated"
        fs2 = get_fi_status(con)
        assert fs2["h2"] >= 1, f"FI-02 hit count did not increment: {fs2}"
        # Disarm and bump attribute; verify NO ghost subscription.report arrives.
        fi_reset(con)
        ghost = False
        if op2 == 0x1:
            m = con.mark()
            con.send_cmd("ATTR_BUMP")
            con.wait_for(r"\[E2E-CMD\] ATTR_BUMP", since=m, timeout=5.0)
            try:
                gop, gdata = ws2.recv_frame(timeout=1.5)
                if gop == 0x1 and b"subscription.report" in gdata:
                    ghost = True
            except socket.timeout:
                pass
        assert not ghost, "FI-02 left a ghost subscription!"
        ws2.close()
        print(f"  PASS ({outcome}, terminated=0, ghost=0, h2={fs2['h2']})")

        # ---- FI-03: Refresh wakeup signal failure + STOP/START recovery ----
        print("[FI-03] REFRESH_SIGNAL_FAILED + stop/start recovery")
        fi_reset(con)
        ws3 = MinimalWSClient(ip, args.hostname, args.ca_cert, f"https://{args.hostname}", cookie=cookie)
        assert ws3.handshake_status == 101
        ws3.send_text(json.dumps({
            "jsonrpc": "2.0", "id": "fi03-sub", "method": "esp_cockpit.subscribe",
            "params": {"items": [{"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "setpoint"}}]}
        }))
        ack3 = ws3.recv_json(timeout=5.0)
        assert "result" in ack3
        fi_arm(con, hook=3, sub_op=0, skip=0, one_shot=1, mode=0)
        m = con.mark()
        con.send_cmd("ATTR_BUMP")
        bump_ln = con.wait_for(r"\[E2E-CMD\] ATTR_BUMP .* err=(0x[0-9a-f]+)", since=m, timeout=5.0)
        assert "err=0x0" not in bump_ln, f"FI-03 ATTR_BUMP expected failure, got {bump_ln}"
        # Existing WS should be disconnected by fault handler.
        ws3_disc = False
        try:
            op3, _ = ws3.recv_frame(timeout=5.0)
            ws3_disc = (op3 == 0x8)
        except (EOFError, OSError):
            ws3_disc = True
        ws3.close()
        assert ws3_disc, "FI-03 active WS was not disconnected"
        fs3 = get_fi_status(con)
        assert fs3["h3"] >= 1 and fs3["refresh_fault"] == 1, f"FI-03 expected faulted=1, got {fs3}"
        # Lifecycle must remain READY (state=4).
        ip, _ = wait_ready(con, timeout=10.0)
        # Subsequent subscribe must fail with -32010.
        ws3b = MinimalWSClient(ip, args.hostname, args.ca_cert, f"https://{args.hostname}", cookie=cookie)
        assert ws3b.handshake_status == 101
        ws3b.send_text(json.dumps({
            "jsonrpc": "2.0", "id": "fi03-sub2", "method": "esp_cockpit.subscribe",
            "params": {"items": [{"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "setpoint"}}]}
        }))
        resp3b = ws3b.recv_json(timeout=5.0)
        ws3b.close()
        assert resp3b.get("error", {}).get("code") == -32010, f"FI-03 expected -32010, got {resp3b}"
        # Stop/start must clear refresh fault and restore normal subscriptions.
        fi_reset(con)
        m = con.mark()
        con.send_cmd("STOP_START")
        ss_ln = con.wait_for(r"\[E2E-CMD\] STOP_START stop=0x0 start=0x0 net=0x0", since=m, timeout=20.0)
        ip, _ = wait_ready(con, since=m, timeout=20.0)
        fs3_rec = get_fi_status(con)
        assert fs3_rec["refresh_fault"] == 0, f"FI-03 refresh_fault not cleared after stop/start: {fs3_rec}"
        cookie, csrf = login(ip, args.hostname, args.ca_cert, args.password, "fi03-relogin")
        ws3c = MinimalWSClient(ip, args.hostname, args.ca_cert, f"https://{args.hostname}", cookie=cookie)
        assert ws3c.handshake_status == 101
        ws3c.send_text(json.dumps({
            "jsonrpc": "2.0", "id": "fi03-sub3", "method": "esp_cockpit.subscribe",
            "params": {"items": [{"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "setpoint"}}]}
        }))
        assert "result" in ws3c.recv_json(timeout=5.0)
        ws3c.close()
        print(f"  PASS (attr_bump_failed, ws_disc=1, sub_err=-32010, {ss_ln.strip()}, recovered=1)")

        # ---- FI-04: Write-only attribute value leak interception ----
        print("[FI-04] WRITE_ONLY_VALUE_LEAK")
        fi_reset(con)
        fi_arm(con, hook=4, sub_op=0, skip=0, one_shot=1, mode=0)
        st4, _, res4 = rpc_call(
            ip, args.hostname, args.ca_cert, "esp_cockpit.read",
            {"items": [{"path": {"endpointId": "0", "clusterId": "demo", "attributeId": "secret"}}]},
            "fi04-rd", cookie=cookie, csrf=csrf,
        )
        assert st4 == 200 and res4 is not None
        it4 = res4["result"]["items"][0]
        assert it4.get("error", {}).get("code") == -32000, f"FI-04 expected -32000, got {res4}"
        assert "value" not in it4, f"FI-04 leaked value: {res4}"
        fs4 = get_fi_status(con)
        assert fs4["h4"] >= 1, f"FI-04 hit count did not increment: {fs4}"
        print(f"  PASS (item_err=-32000, no_value_key=1, h4={fs4['h4']})")

        # ---- FI-05a: NVS power loss during CERT_PROMOTE step 1 (before cert_meta flip) ----
        print("[FI-05a] NVS_COMMIT_POWER_LOSS CERT_PROMOTE skip=0 (original cert preserved)")
        ser0 = get_cert_serial(ip, args.hostname, args.ca_cert)
        st, _, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.cert.csr.generate", None, "fi5a-csr", cookie=cookie, csrf=csrf)
        assert st == 200 and "csrPem" in res["result"]
        cert10 = sign_csr_with_ca(res["result"]["csrPem"], args.ca_cert, args.ca_key, serial_num=10, hostname=args.hostname)
        fi_reset(con)
        fi_arm(con, hook=5, sub_op=1, skip=0, one_shot=1, mode=1)
        m = con.mark()
        try:
            rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.cert.import", {"certPem": cert10}, "fi5a-imp", cookie=cookie, csrf=csrf, timeout=5.0)
        except Exception:
            pass
        con.wait_for(r"\[E2E-FI\] FI05_REBOOT sub_op=1", since=m, timeout=10.0)
        ip, admin = wait_ready(con, since=m, timeout=40.0)
        ser_5a = get_cert_serial(ip, args.hostname, args.ca_cert)
        assert ser_5a == ser0, f"FI-05a corrupted cert! expected serial={ser0}, got {ser_5a}"
        print(f"  PASS (rebooted mid-step1, cert serial preserved={ser_5a})")

        # ---- FI-05b: NVS power loss during CERT_PROMOTE step 2 (after cert_meta flip, stale pend_key) ----
        print("[FI-05b] NVS_COMMIT_POWER_LOSS CERT_PROMOTE skip=1 (new cert active & stale pend_key cleaned)")
        cookie, csrf = login(ip, args.hostname, args.ca_cert, args.password, "fi5b-lg")
        st, _, res = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.cert.csr.generate", None, "fi5b-csr", cookie=cookie, csrf=csrf)
        assert st == 200 and "csrPem" in res["result"]
        cert11 = sign_csr_with_ca(res["result"]["csrPem"], args.ca_cert, args.ca_key, serial_num=11, hostname=args.hostname)
        fi_reset(con)
        fi_arm(con, hook=5, sub_op=1, skip=1, one_shot=1, mode=1)
        m = con.mark()
        try:
            rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.cert.import", {"certPem": cert11}, "fi5b-imp", cookie=cookie, csrf=csrf, timeout=5.0)
        except Exception:
            pass
        con.wait_for(r"\[E2E-FI\] FI05_REBOOT sub_op=1", since=m, timeout=10.0)
        ip, admin = wait_ready(con, since=m, timeout=40.0)
        ser_5b = get_cert_serial(ip, args.hostname, args.ca_cert)
        assert ser_5b == 11, f"FI-05b expected promoted serial=11, got {ser_5b}"
        print(f"  PASS (rebooted mid-step2, promoted cert serial={ser_5b})")

        # ---- FI-05c: NVS power loss during AUDIT_WRITE ----
        print("[FI-05c] NVS_COMMIT_POWER_LOSS AUDIT_WRITE (audit ring uncorrupted & ascending)")
        cookie, csrf = login(ip, args.hostname, args.ca_cert, args.password, "fi5c-lg")
        fi_reset(con)
        fi_arm(con, hook=5, sub_op=2, skip=0, one_shot=1, mode=1)
        m = con.mark()
        try:
            rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.auth.logout", None, "fi5c-lo", cookie=cookie, csrf=csrf, timeout=5.0)
        except Exception:
            pass
        con.wait_for(r"\[E2E-FI\] FI05_REBOOT sub_op=2", since=m, timeout=10.0)
        ip, admin = wait_ready(con, since=m, timeout=40.0)
        cookie, csrf = login(ip, args.hostname, args.ca_cert, args.password, "fi5c-lg2")
        st, _, ares = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.audit.list", {"limit": 32}, "fi5c-aud", cookie=cookie, csrf=csrf)
        assert st == 200 and ares and len(ares["result"]["items"]) >= 1
        seqs = [int(ev["recordSeq"]) for ev in ares["result"]["items"]]
        assert seqs == sorted(seqs), f"FI-05c audit seq not ascending: {seqs}"
        print(f"  PASS (rebooted during audit write, {len(seqs)} records ascending: {seqs[0]}..{seqs[-1]})")

        # ---- FI-05d: NVS power loss during FACTORY_RESET ----
        print("[FI-05d] NVS_COMMIT_POWER_LOSS FACTORY_RESET (rst_pend self-heal, admin cleared, cert preserved)")
        fi_reset(con)
        fi_arm(con, hook=5, sub_op=3, skip=0, one_shot=1, mode=1)
        m = con.mark()
        con.send_cmd("FACTORY_RESET")
        con.wait_for(r"\[E2E-FI\] FI05_REBOOT sub_op=3", since=m, timeout=10.0)
        ip, admin = wait_ready(con, since=m, timeout=40.0)
        assert admin == 0, f"FI-05d expected admin=0 after rst_pend self-heal, got {admin}"
        st, _, sres = rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.auth.status", None, "fi5d-st")
        assert st == 200 and sres["result"]["initialized"] is False, f"FI-05d expected uninitialized: {sres}"
        ser_5d = get_cert_serial(ip, args.hostname, args.ca_cert)
        assert ser_5d == 11, f"FI-05d active cert lost! expected 11, got {ser_5d}"
        print(f"  PASS (rebooted mid-reset, admin=0, initialized=false, cert serial preserved={ser_5d})")

        print("\n=== ALL REAL-BOARD FI-01..FI-05 CHECKS PASSED ===")
        return 0
    finally:
        if args.save_serial:
            with con.lock:
                open(args.save_serial, "w", encoding="utf-8").write("\n".join(con.lines) + "\n")
        con.close()


if __name__ == "__main__":
    sys.exit(main())
