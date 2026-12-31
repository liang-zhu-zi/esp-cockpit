import AxeBuilder from '@axe-core/playwright';
import { expect, test, type Page } from '@playwright/test';
import { execFileSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import tls from 'node:tls';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const REPO_ROOT = path.resolve(__dirname, '../..');
const CA_CERT_PATH = path.join(REPO_ROOT, 'test_apps/cockpit_e2e_test/main/certs/ca_cert.pem');
const CA_KEY_PATH = path.join(REPO_ROOT, 'test_apps/cockpit_e2e_test/certs_host/ca_key.pem');
const IDF_PYTHON =
  process.env.IDF_PYTHON ||
  (process.env.IDF_PYTHON_ENV_PATH
    ? path.join(process.env.IDF_PYTHON_ENV_PATH, 'bin/python')
    : 'python3');
const SERIAL_PORT = process.env.COCKPIT_SERIAL || '/dev/ttyACM0';
const COCKPIT_HOST = process.env.COCKPIT_HOST || 'esp-cockpit-e2e.local';
const COCKPIT_IP = process.env.COCKPIT_IP || '';
const COCKPIT_URL = process.env.COCKPIT_URL || `https://${COCKPIT_HOST}`;
const INIT_PASSWORD = process.env.COCKPIT_PASSWORD || 'E2E-Playwright!2026#A';

interface AuthStatus {
  initialized: boolean;
  initializationAvailable: boolean;
}

function sendSerialCmd(cmd: string, waitRegex: string): string {
  const py = `
import re, serial, sys, time
s = serial.Serial(${JSON.stringify(SERIAL_PORT)}, 115200, timeout=0.1, write_timeout=2.0)
try:
    s.reset_input_buffer()
    s.write(("\\n" + ${JSON.stringify(cmd)} + "\\n").encode("ascii"))
    s.flush()
    rx = re.compile(${JSON.stringify(waitRegex)})
    buf = b""
    deadline = time.monotonic() + 10.0
    while time.monotonic() < deadline:
        chunk = s.read(4096)
        if chunk:
            buf += chunk
            while b"\\n" in buf:
                line, buf = buf.split(b"\\n", 1)
                txt = line.decode("utf-8", errors="replace").rstrip("\\r")
                if rx.search(txt):
                    print(txt)
                    sys.exit(0)
        else:
            time.sleep(0.05)
    raise TimeoutError("Timed out waiting for " + ${JSON.stringify(waitRegex)})
finally:
    s.close()
`;
  return execFileSync(IDF_PYTHON, ['-c', py], { encoding: 'utf8', timeout: 15_000 }).trim();
}

function verifyTlsCertWithCa(): Promise<{ serialNumber: string; subjectCN?: string }> {
  const ca = fs.readFileSync(CA_CERT_PATH);
  return new Promise((resolve, reject) => {
    const socket = tls.connect(
      {
        host: COCKPIT_IP || COCKPIT_HOST,
        port: 443,
        servername: COCKPIT_HOST,
        ca,
        rejectUnauthorized: true,
        timeout: 8000,
      },
      () => {
        if (!socket.authorized) {
          const err = socket.authorizationError;
          socket.destroy();
          reject(new Error(`TLS not authorized: ${String(err)}`));
          return;
        }
        const cert = socket.getPeerCertificate();
        socket.end();
        resolve({
          serialNumber: cert.serialNumber,
          subjectCN: cert.subject?.CN,
        });
      },
    );
    socket.on('error', reject);
  });
}

async function queryAuthStatus(): Promise<AuthStatus> {
  const py = `
import json, socket, ssl
ctx = ssl.create_default_context(cafile=${JSON.stringify(CA_CERT_PATH)})
body = json.dumps({"jsonrpc":"2.0","id":"st","method":"esp_cockpit.auth.status"}).encode()
req = (
    "POST /rpc HTTP/1.1\\r\\n"
    f"Host: {${JSON.stringify(COCKPIT_HOST)}}\\r\\n"
    f"Origin: https://{${JSON.stringify(COCKPIT_HOST)}}\\r\\n"
    "Content-Type: application/json\\r\\n"
    f"Content-Length: {len(body)}\\r\\n"
    "Connection: close\\r\\n\\r\\n"
).encode() + body
raw = socket.create_connection((${JSON.stringify(COCKPIT_IP || COCKPIT_HOST)}, 443), timeout=10)
with ctx.wrap_socket(raw, server_hostname=${JSON.stringify(COCKPIT_HOST)}) as ts:
    ts.sendall(req)
    data = b""
    while b"\\r\\n\\r\\n" not in data:
        c = ts.recv(4096)
        if not c: break
        data += c
    head, _, rest = data.partition(b"\\r\\n\\r\\n")
    cl = 0
    for ln in head.decode("latin1").split("\\r\\n")[1:]:
        if ln.lower().startswith("content-length:"):
            cl = int(ln.split(":", 1)[1].strip())
    while len(rest) < cl:
        c = ts.recv(4096)
        if not c: break
        rest += c
    print(json.dumps(json.loads(rest[:cl].decode())["result"]))
`;
  const out = execFileSync(IDF_PYTHON, ['-c', py], { encoding: 'utf8', timeout: 15_000 }).trim();
  return JSON.parse(out) as AuthStatus;
}

function signCsrWithHostCa(csrPem: string, serialNum: number): string {
  const py = `
import sys
sys.path.insert(0, ${JSON.stringify(path.join(REPO_ROOT, 'test_apps/cockpit_e2e_test'))})
import e2e_verify as ev
print(ev.sign_csr_with_ca(sys.stdin.read(), ${JSON.stringify(CA_CERT_PATH)}, ${JSON.stringify(CA_KEY_PATH)}, ${serialNum}, ${JSON.stringify(COCKPIT_HOST)}))
`;
  return execFileSync(IDF_PYTHON, ['-c', py], {
    input: csrPem,
    encoding: 'utf8',
    timeout: 15_000,
  }).trim();
}

async function attachGuards(page: Page) {
  const cspViolations: string[] = [];
  const consoleErrors: string[] = [];
  const pageErrors: string[] = [];
  const externalRequests: string[] = [];
  let allow401 = true;

  await page.addInitScript(() => {
    (window as unknown as { __cspViolations: string[] }).__cspViolations = [];
    document.addEventListener('securitypolicyviolation', (ev) => {
      (window as unknown as { __cspViolations: string[] }).__cspViolations.push(
        `${ev.violatedDirective}: ${ev.blockedURI || ev.sample || '(inline)'}`,
      );
    });
  });

  page.on('console', (msg) => {
    if (msg.type() === 'error') {
      const text = msg.text();
      if (allow401 && text.includes('status of 401')) {
        return;
      }
      consoleErrors.push(text);
    }
  });
  page.on('pageerror', (err) => {
    pageErrors.push(err.message);
  });
  page.on('request', (req) => {
    const url = req.url();
    if (
      !url.startsWith(COCKPIT_URL) &&
      !url.startsWith('wss://' + COCKPIT_HOST) &&
      !url.startsWith('data:') &&
      !url.startsWith('blob:')
    ) {
      externalRequests.push(url);
    }
  });

  return {
    setAllow401(allowed: boolean) {
      allow401 = allowed;
    },
    async assertClean() {
      const domCsp = await page.evaluate(
        () => (window as unknown as { __cspViolations?: string[] }).__cspViolations ?? [],
      );
      cspViolations.push(...domCsp);
      expect(cspViolations, `CSP violations: ${cspViolations.join('; ')}`).toEqual([]);
      expect(pageErrors, `Page errors: ${pageErrors.join('; ')}`).toEqual([]);
      expect(externalRequests, `External requests: ${externalRequests.join('; ')}`).toEqual([]);
      expect(consoleErrors, `Console errors: ${consoleErrors.join('; ')}`).toEqual([]);
    },
  };
}

async function assertWcag22AA(page: Page, contextLabel: string) {
  const results = await new AxeBuilder({ page })
    .withTags(['wcag2a', 'wcag2aa', 'wcag21a', 'wcag21aa', 'wcag22aa'])
    .analyze();
  if (results.violations.length > 0) {
    console.log(
      `[AXE:${contextLabel}] Violations:`,
      JSON.stringify(
        results.violations.map((v) => ({
          id: v.id,
          impact: v.impact,
          help: v.help,
          nodes: v.nodes.map((n) => n.target),
        })),
        null,
        2,
      ),
    );
  }
  expect(results.violations, `WCAG 2.2 AA violations on ${contextLabel}`).toEqual([]);
}

test('TLS, strict CSP (200/304), offline i18n, zero Web Storage, and WCAG 2.2 AA on initial view', async ({
  page,
}) => {
  const tlsInfo = await verifyTlsCertWithCa();
  expect(tlsInfo.subjectCN).toBe(COCKPIT_HOST);

  const guards = await attachGuards(page);

  const rootResponses: { status: number; headers: Record<string, string> }[] = [];
  page.on('response', (resp) => {
    const u = new URL(resp.url());
    if (u.pathname === '/') {
      rootResponses.push({ status: resp.status(), headers: resp.headers() });
    }
  });

  await page.goto('/');
  await expect(page.locator('h1')).toHaveText('ESP-Cockpit');

  const first = rootResponses[0];
  expect(first).toBeDefined();
  expect(first.status).toBe(200);
  expect(first.headers['content-encoding']).toBe('gzip');
  expect(first.headers['etag']).toBeTruthy();
  const csp200 = first.headers['content-security-policy'] ?? '';
  expect(csp200).toContain("script-src 'sha256-");
  expect(csp200).toContain("style-src 'sha256-");
  expect(csp200).toContain("base-uri 'none'");
  expect(csp200).not.toContain("'unsafe-inline'");

  // Wait until auth view settles past loading state.
  await expect(page.locator('.auth-card h2')).toBeVisible();

  // Verify 304 Not Modified still carries full CSP header.
  await page.reload();
  await expect(page.locator('.auth-card h2')).toBeVisible();
  const reloadResp = rootResponses.find((r, i) => i > 0 && (r.status === 304 || r.status === 200));
  expect(reloadResp).toBeDefined();
  const cspReload = reloadResp!.headers['content-security-policy'] ?? '';
  expect(cspReload).toBe(csp200);

  // Also explicitly verify conditional If-None-Match returns 304 with identical CSP.
  const condResp = await page.request.get('/', {
    headers: { 'If-None-Match': first.headers['etag'] },
  });
  expect(condResp.status()).toBe(304);
  expect(condResp.headers()['content-security-policy']).toBe(csp200);

  // Zero Web Storage usage.
  const storageCounts = await page.evaluate(() => ({
    local: window.localStorage.length,
    session: window.sessionStorage.length,
  }));
  expect(storageCounts).toEqual({ local: 0, session: 0 });

  // Offline i18n toggle (en <-> zh) with zero extra requests.
  const langSelect = page.locator('footer select');
  await langSelect.selectOption('zh');
  await expect(page.locator('.brand-sub')).toHaveText('设备本地管理控制台');
  await langSelect.selectOption('en');
  await expect(page.locator('.brand-sub')).toHaveText('Local Device Management Console');

  await assertWcag22AA(page, 'initial-auth-view');
  await guards.assertClean();
});

test('Authenticated L3 flow: init/login, schema controls, -32003 dual-column merge, async op, security panel, WCAG 2.2 AA', async ({
  page,
}) => {
  test.setTimeout(180_000);
  const hasSerial = fs.existsSync(SERIAL_PORT);
  const auth = await queryAuthStatus();

  if (!auth.initialized && !auth.initializationAvailable && !hasSerial) {
    test.skip(
      true,
      `Board is uninitialized with window closed and ${SERIAL_PORT} is not connected for INIT_OPEN.`,
    );
    return;
  }
  if (auth.initialized && !process.env.COCKPIT_PASSWORD) {
    test.skip(true, 'Board is already initialized; set COCKPIT_PASSWORD to run login flow.');
    return;
  }

  const guards = await attachGuards(page);

  if (!auth.initialized && !auth.initializationAvailable && hasSerial) {
    sendSerialCmd('INIT_OPEN', '\\[E2E-CMD\\] INIT_OPEN err=0x0');
  }

  await page.goto('/');

  if (!auth.initialized) {
    await expect(page.locator('#init-form-title')).toBeVisible();
    await expect(page.locator('#init-pw')).toHaveAttribute('autocomplete', 'new-password');

    // 12-char weak password must bypass client length check and hit device ECWP (-32602).
    const weakRespPromise = page.waitForResponse(
      (r) => r.url().endsWith('/rpc') && (r.request().postData() || '').includes('auth.initialize'),
    );
    await page.fill('#init-pw', 'password1234');
    await page.fill('#init-pw-confirm', 'password1234');
    await page.locator('button[type="submit"]').click();
    const weakResp = await weakRespPromise;
    expect(weakResp.status()).toBe(200);
    const weakJson = await weakResp.json();
    expect(weakJson.error?.code).toBe(-32602);
    await expect(page.locator('#init-error')).toBeVisible();

    // Valid strong password initialization (PBKDF2 100k ~7-10 s on hardware).
    await page.fill('#init-pw', INIT_PASSWORD);
    await page.fill('#init-pw-confirm', INIT_PASSWORD);
    await page.locator('button[type="submit"]').click();
  } else {
    await expect(page.locator('#login-title')).toBeVisible();
    await expect(page.locator('#login-pw')).toHaveAttribute('autocomplete', 'current-password');
    await page.fill('#login-pw', INIT_PASSWORD);
    await page.locator('button[type="submit"]').click();
  }

  // Wait for authenticated workspace & WSS live badge; forbid unexpected 401s from now on.
  await expect(page.getByRole('heading', { name: 'Demo', level: 2 })).toBeVisible({ timeout: 60_000 });
  await expect(page.getByRole('button', { name: /Controller/ })).toHaveAttribute('aria-expanded', 'true');
  await expect(page.getByRole('button', { name: /Channel 1/ })).toHaveAttribute('aria-expanded', 'true');
  guards.setAllow401(false);
  await expect(page.locator('.topbar-actions .badge', { hasText: 'WSS' })).toBeVisible();

  // Check authenticated Chinese locale rendering and WCAG 2.2 AA, then switch back to English.
  await page.locator('#app-lang-select').selectOption('zh');
  await expect(page.getByRole('button', { name: '安全与证书' })).toBeVisible();
  await assertWcag22AA(page, 'authenticated-zh');
  await page.locator('#app-lang-select').selectOption('en');
  await expect(page.getByRole('button', { name: 'Security' })).toBeVisible();

  // Verify F5 reload preserves session via auth.session.get.
  await page.reload();
  await expect(page.getByRole('heading', { name: 'Demo', level: 2 })).toBeVisible({ timeout: 45_000 });
  await expect(page.getByText('Live sync active')).toBeVisible();

  // Verify write-only secret input is blank and displays UTF-8 byte counter.
  const secretInput = page.locator('#attr-0-demo-secret');
  await expect(secretInput).toHaveValue('');
  await expect(page.getByText(/0 \/ 64 UTF-8 bytes/)).toBeVisible();

  // Verify sync command invocation (double_val 21 -> 42).
  await page.locator('#cmd-0-demo-double_val-x').fill('21');
  await page.getByRole('button', { name: 'Run' }).first().click();
  await expect(page.getByText('Result: 42')).toBeVisible();

  // Verify async command invocation (double_val 77 -> OperationBar + inline status -> 154).
  await page.locator('#cmd-0-demo-double_val-x').fill('77');
  await page.getByRole('button', { name: 'Run' }).first().click();
  await expect(page.locator('.ops-bar')).toBeVisible();
  await expect(page.locator('.ops-bar')).toContainText('154', { timeout: 15_000 });
  await expect(page.locator('.cmd-op-status')).toContainText('154', { timeout: 15_000 });
  await assertWcag22AA(page, 'cluster-view-with-async-op');

  // Verify real -32003 version conflict dual-column merge UI.
  const spNum = page.locator('#attr-0-demo-setpoint');
  const initialUiVal = Number(await spNum.inputValue());
  const draftVal = initialUiVal === 88 ? 66 : 88;
  await spNum.fill(String(draftVal));
  if (hasSerial) {
    sendSerialCmd('ATTR_BUMP', '\\[E2E-CMD\\] ATTR_BUMP');
    await expect(page.getByText(/Updated on device in background/)).toBeVisible();
  } else {
    // Bump setpoint out-of-band using the active HttpOnly cookie via page.request.
    const sessResp = await page.request.post('/rpc', {
      headers: { Origin: COCKPIT_URL, 'Content-Type': 'application/json' },
      data: { jsonrpc: '2.0', id: 'oob-sess', method: 'esp_cockpit.auth.session.get' },
    });
    expect(sessResp.status()).toBe(200);
    const csrf = (await sessResp.json()).result.csrfToken as string;
    const rdResp = await page.request.post('/rpc', {
      headers: { Origin: COCKPIT_URL, 'Content-Type': 'application/json', 'X-CSRF-Token': csrf },
      data: {
        jsonrpc: '2.0',
        id: 'oob-rd',
        method: 'esp_cockpit.read',
        params: { items: [{ path: { endpointId: '0', clusterId: 'demo', attributeId: 'setpoint' } }] },
      },
    });
    expect(rdResp.status()).toBe(200);
    const curItem = (await rdResp.json()).result.items[0];
    const bumpedVal = (Number(curItem.value) + 1) % 101;
    const wrResp = await page.request.post('/rpc', {
      headers: { Origin: COCKPIT_URL, 'Content-Type': 'application/json', 'X-CSRF-Token': csrf },
      data: {
        jsonrpc: '2.0',
        id: 'oob-wr',
        method: 'esp_cockpit.write',
        params: {
          items: [
            {
              path: { endpointId: '0', clusterId: 'demo', attributeId: 'setpoint' },
              value: bumpedVal,
              expectedVersion: curItem.version,
            },
          ],
        },
      },
    });
    expect(wrResp.status()).toBe(200);
    expect((await wrResp.json()).result.items[0].status).toBe('ok');
  }
  await page.getByRole('button', { name: 'Save Changes' }).click();
  await expect(page.locator('.conflict-panel')).toBeVisible();
  await assertWcag22AA(page, 'cluster-view-with-conflict');

  await page.getByRole('button', { name: 'Keep Draft & Prepare Overwrite' }).click();
  await page.getByRole('button', { name: 'Save Changes' }).click();
  await expect(page.locator('.conflict-panel')).toBeHidden();
  await expect(page.locator('.save-notice')).toContainText(/1 saved, 0 failed/);

  // Verify second endpoint/cluster ("ch1", "io") renders all 6 new data types and passes WCAG 2.2 AA.
  await page.getByRole('button', { name: /Extended I\/O/ }).click();
  await expect(page.getByRole('heading', { name: 'Extended I/O', level: 2 })).toBeVisible();
  await expect(page.locator('#attr-ch1-io-counter')).toHaveValue(/^-?\d+$/);
  await expect(page.locator('#attr-ch1-io-energy_wh')).toHaveValue(/^\d+$/);
  await expect(page.locator('#attr-ch1-io-calib_blob')).toHaveValue(/^[0-9A-Fa-f]{2}(\s+[0-9A-Fa-f]{2})*$/);
  await expect(page.locator('fieldset legend', { hasText: /Fault Mask/ })).toBeVisible();
  await expect(page.locator('fieldset legend', { hasText: /Schedule/ })).toBeVisible();
  await expect(page.locator('fieldset legend', { hasText: /Levels/ })).toBeVisible();
  await assertWcag22AA(page, 'extended-io-11-types');

  // Interactive editing across int64, bitmap, raw (Base64<->Hex), struct, and array.
  const counterBefore = BigInt(await page.locator('#attr-ch1-io-counter').inputValue());
  await page.getByRole('button', { name: 'Increase Counter' }).click();
  await expect(page.locator('#attr-ch1-io-counter')).toHaveValue((counterBefore + 1000n).toString());

  await page.getByRole('checkbox', { name: /Over Volt/ }).click();

  await page.getByRole('button', { name: 'Base64' }).click();
  const calibInput = page.locator('#attr-ch1-io-calib_blob');
  const nextRawB64 = (await calibInput.inputValue()).trim() === 'AAECAw==' ? 'BAUGBw==' : 'AAECAw==';
  const nextRawHex = nextRawB64 === 'AAECAw==' ? '00 01 02 03' : '04 05 06 07';
  await calibInput.fill(nextRawB64);
  await page.getByRole('button', { name: 'Hex' }).click();
  await expect(calibInput).toHaveValue(nextRawHex);

  const hourInput = page.locator('#attr-ch1-io-schedule-hour');
  const nextHour = (await hourInput.inputValue()) === '15' ? '16' : '15';
  await hourInput.fill(nextHour);

  const lvl0Input = page.locator('#attr-ch1-io-levels-0');
  const nextLvl0 = (await lvl0Input.inputValue()) === '42' ? '43' : '42';
  await lvl0Input.fill(nextLvl0);

  await page.getByRole('button', { name: 'Save Changes' }).click();
  await expect(page.locator('.save-notice')).toContainText(/5 saved, 0 failed/);
  await assertWcag22AA(page, 'extended-io-after-save');

  await page.getByRole('button', { name: 'Refresh' }).click();
  await expect(page.locator('#attr-ch1-io-calib_blob')).toHaveValue(nextRawHex);
  await expect(page.locator('#attr-ch1-io-schedule-hour')).toHaveValue(nextHour);
  await expect(page.locator('#attr-ch1-io-levels-0')).toHaveValue(nextLvl0);
  await expect(page.locator('#attr-ch1-io-counter')).toHaveValue((counterBefore + 1000n).toString());

  // Verify Security panel (cert info, audit log, password change autocomplete).
  await page.getByRole('button', { name: 'Security' }).click();
  await expect(page.locator('#sec-cert-title')).toBeVisible();
  // Subject CN and SAN DNS both display the device hostname.
  await expect(page.getByText(COCKPIT_HOST)).toHaveCount(2);
  await expect(page.locator('#sec-cur-pw')).toHaveAttribute('autocomplete', 'current-password');
  await expect(page.locator('#sec-new-pw')).toHaveAttribute('autocomplete', 'new-password');
  await assertWcag22AA(page, 'security-panel');

  // Generate CSR via UI, sign with host test CA if available, and verify sec.importOk message.
  await page.getByRole('button', { name: 'Generate CSR' }).click();
  await expect(page.locator('#csr-output')).toHaveValue(/-----BEGIN CERTIFICATE REQUEST-----/, {
    timeout: 20_000,
  });
  if (fs.existsSync(CA_KEY_PATH)) {
    const csrPem = await page.locator('#csr-output').inputValue();
    const signedPem = signCsrWithHostCa(csrPem, 3);
    await page.locator('#cert-import-pem').fill(signedPem);
    await page.getByRole('button', { name: 'Import Certificate' }).click();
    await expect(
      page.getByText('Certificate imported. Device reloaded TLS while keeping your session.'),
    ).toBeVisible({ timeout: 20_000 });
  }

  // Change password via UI (redirects to login view) -> re-login -> Sign Out -> reload stays logged out.
  const rotatedPw = 'E2E-Playwright!2026#B';
  await page.locator('#sec-cur-pw').fill(INIT_PASSWORD);
  await page.locator('#sec-new-pw').fill(rotatedPw);
  await page.locator('#sec-conf-pw').fill(rotatedPw);
  await page.getByRole('button', { name: 'Change Password' }).click();
  await expect(page.locator('#login-title')).toBeVisible({ timeout: 60_000 });

  await page.locator('#login-pw').fill(rotatedPw);
  await page.locator('button[type="submit"]').click();
  await expect(page.getByRole('heading', { name: 'Demo', level: 2 })).toBeVisible({ timeout: 60_000 });

  await page.getByRole('button', { name: 'Sign Out' }).click();
  await expect(page.locator('#login-title')).toBeVisible({ timeout: 15_000 });
  // Allow the intentional post-logout unauthenticated session.get 401 probe on reload.
  guards.setAllow401(true);
  await page.reload();
  await expect(page.locator('#login-title')).toBeVisible({ timeout: 15_000 });

  await guards.assertClean();
});
