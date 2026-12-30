#!/usr/bin/env python3
"""Reproducible live-board 30-minute idle session timeout (WSS Close 4401) verifier."""

import argparse
import re
import socket
import struct
import sys
import threading
import time

import serial

import e2e_verify as ev


def main() -> int:
    ap = argparse.ArgumentParser(description="Verify server WS keepalive + session.get do not renew idle timeout")
    ap.add_argument("--port", default="/dev/ttyACM0")
    ap.add_argument("--hostname", default="esp-cockpit-e2e.local")
    ap.add_argument("--ca-cert", default="main/certs/ca_cert.pem")
    ap.add_argument("--password", default="Idle-Test-Pass!2026#9")
    ap.add_argument("--duration-sec", type=int, default=1860)
    ap.add_argument("--poll-interval-sec", type=int, default=300)
    ap.add_argument("--reset-on-start", action="store_true")
    ap.add_argument("--save-serial", default=None)
    args = ap.parse_args()

    con = ev.SerialConsole(args.port)
    try:
        if args.reset_on_start:
            con.ser.dtr = False
            con.ser.rts = True
            time.sleep(0.15)
            con.ser.rts = False
            time.sleep(1.5)

        ip = None
        admin = 0
        for _ in range(30):
            m = con.mark()
            try:
                con.send_cmd("PING")
                line = con.wait_for(r"\[E2E-CMD\] PONG ip=([0-9.]+) state=(\d+) admin=(\d+)", since=m, timeout=2.0)
                mt = re.search(r"ip=([0-9.]+) state=(\d+) admin=(\d+)", line)
                if mt and mt.group(1) != "0.0.0.0" and int(mt.group(2)) == 4:
                    ip = mt.group(1)
                    admin = int(mt.group(3))
                    break
            except (serial.SerialTimeoutException, TimeoutError):
                time.sleep(0.5)
        assert ip is not None, "Device did not reach STATE_READY (4)"
        print(f"[IDLE] Device READY ip={ip} admin={admin}")

        if admin == 0:
            m = con.mark()
            con.send_cmd("INIT_OPEN")
            con.wait_for(r"\[E2E-CMD\] INIT_OPEN err=0x0", since=m, timeout=5.0)
            st, hdrs, res = ev.rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.auth.initialize",
                                        {"password": args.password}, "idle-init")
        else:
            st, hdrs, res = ev.rpc_call(ip, args.hostname, args.ca_cert, "esp_cockpit.auth.login",
                                        {"password": args.password}, "idle-login")
        assert st == 200 and "result" in res, f"Auth failed: {st} {res}"
        cookie = ev.parse_cookie(hdrs["set-cookie"])
        csrf = res["result"]["csrfToken"]

        ws = ev.MinimalWSClient(ip, args.hostname, args.ca_cert, f"https://{args.hostname}", cookie=cookie)
        assert ws.handshake_status == 101, f"WS upgrade failed: {ws.handshake_status}"

        state: dict[str, object] = {"pongs": 0, "close_code": None, "close_t": None, "err": None}
        stop_evt = threading.Event()
        t0 = time.monotonic()

        def _ws_reader():
            try:
                ws.sock.settimeout(5.0)
                while not stop_evt.is_set():
                    try:
                        b0, b1 = ws._read_exact(2)
                    except socket.timeout:
                        continue
                    opcode = b0 & 0x0F
                    masked = (b1 & 0x80) != 0
                    ln = b1 & 0x7F
                    if ln == 126:
                        ln = struct.unpack("!H", ws._read_exact(2))[0]
                    elif ln == 127:
                        ln = struct.unpack("!Q", ws._read_exact(8))[0]
                    mask = ws._read_exact(4) if masked else b""
                    data = ws._read_exact(ln)
                    if masked:
                        data = bytes(data[i] ^ mask[i % 4] for i in range(ln))
                    if opcode == 0x9:
                        ws.send_pong(data)
                        state["pongs"] = int(state["pongs"]) + 1  # type: ignore[arg-type]
                    elif opcode == 0x8:
                        code = struct.unpack("!H", data[:2])[0] if len(data) >= 2 else 1005
                        state["close_code"] = code
                        state["close_t"] = time.monotonic() - t0
                        return
            except Exception as exc:
                state["err"] = exc

        reader = threading.Thread(target=_ws_reader, daemon=True)
        reader.start()

        deadline = t0 + args.duration_sec
        next_poll = t0 + args.poll_interval_sec
        polls = 0
        while time.monotonic() < deadline and state["close_code"] is None and state["err"] is None:
            now = time.monotonic()
            if now >= next_poll and now - t0 < 1750:
                st_p, _, res_p = ev.rpc_call(ip, args.hostname, args.ca_cert,
                                             "esp_cockpit.auth.session.get", None,
                                             f"idle-poll-{polls}", cookie=cookie, csrf=csrf)
                assert st_p == 200 and res_p.get("result", {}).get("authenticated") is True, (
                    f"Unexpected session.get result at t={now - t0:.1f}s: {st_p} {res_p}"
                )
                polls += 1
                print(f"[IDLE] t={now - t0:.1f}s poll={polls} pongs={state['pongs']} status=200")
                next_poll += args.poll_interval_sec
            time.sleep(0.5)

        stop_evt.set()
        reader.join(timeout=6.0)
        ws.close()

        print(f"[IDLE] Result: close_code={state['close_code']} close_t={state['close_t']} pongs={state['pongs']} polls={polls} err={state['err']}")
        assert state["close_code"] == 4401, f"Expected WSS Close 4401, got {state}"

        st_after, _, _ = ev.rpc_call(ip, args.hostname, args.ca_cert,
                                     "esp_cockpit.auth.session.get", None,
                                     "idle-after", cookie=cookie, csrf=csrf)
        assert st_after == 401, f"Expected HTTP 401 after idle expiry, got {st_after}"
        print("[IDLE] PASS: post-expiry auth.session.get returned HTTP 401")
        return 0
    finally:
        if args.save_serial:
            with con.lock:
                with open(args.save_serial, "w", encoding="utf-8") as f:
                    f.write("\n".join(con.lines) + "\n")
        con.close()


if __name__ == "__main__":
    sys.exit(main())
