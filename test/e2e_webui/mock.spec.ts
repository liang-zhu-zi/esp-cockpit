import { createHash } from 'node:crypto';
import { readFileSync } from 'node:fs';
import { createServer, type IncomingMessage, type Server, type ServerResponse } from 'node:http';
import type { AddressInfo } from 'node:net';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import AxeBuilder from '@axe-core/playwright';
import { expect, test } from '@playwright/test';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const DIST_HTML_PATH = path.resolve(__dirname, '../../webui/dist/index.html');

function buildStrictCsp(html: string): string {
  const scriptMatch = html.match(/<script[^>]*>([\s\S]*?)<\/script>/i);
  const styleMatch = html.match(/<style[^>]*>([\s\S]*?)<\/style>/i);
  const sha = (s: string) => `'sha256-${createHash('sha256').update(s, 'utf8').digest('base64')}'`;
  const scriptSrc = scriptMatch ? sha(scriptMatch[1]) : "'none'";
  const styleSrc = styleMatch ? sha(styleMatch[1]) : "'none'";
  return [
    "default-src 'none'",
    `script-src ${scriptSrc}`,
    `style-src ${styleSrc}`,
    "connect-src 'self'",
    "img-src 'self' data:",
    "base-uri 'none'",
    "frame-ancestors 'none'",
    "form-action 'self'",
  ].join('; ');
}

interface MockServerState {
  loggedIn: boolean;
  failCapabilitiesOnce: boolean;
  conflictOnce: boolean;
  structVal: { hour: number; label: string | null };
  structVer: string;
  arrVal: (number | null)[];
  arrVer: string;
  rawVal: string;
  rawVer: string;
}

function startMockServer(initial?: Partial<MockServerState>) {
  const html = readFileSync(DIST_HTML_PATH, 'utf8');
  const csp = buildStrictCsp(html);
  const state: MockServerState = {
    loggedIn: false,
    failCapabilitiesOnce: false,
    conflictOnce: false,
    structVal: { hour: 8, label: 'morning' },
    structVer: 'v1',
    arrVal: [10, 20],
    arrVer: 'v1',
    rawVal: Buffer.from([0xde, 0xad, 0xbe, 0xef]).toString('base64'),
    rawVer: 'v1',
    ...initial,
  };

  const limits = {
    maxHttpConnections: 5,
    maxWebSocketConnections: 5,
    maxRequestBytes: 8192,
    maxResponseBytes: 8192,
    maxQueuedParameterBytes: 16384,
    maxIdBytes: 64,
    maxStringBytes: 128,
    maxRawBytes: 1024,
    maxErrorMessageBytes: 128,
    maxValueVersionBytes: 64,
    maxStructFields: 16,
    maxArrayItems: 16,
    maxValueArenaBytes: 4096,
    maxSchemaPageItems: 32,
    maxMultiPathItems: 16,
    maxQueuedRequests: 8,
    maxQueueWaitMs: 5000,
    maxSubscriptionsPerConnection: 8,
    maxSubscriptionsPerInstance: 32,
    maxSubscriptionPaths: 16,
    maxUpdatesPerSecondPerSubscription: 5,
    maxPendingNotificationBytesPerSubscription: 4096,
    maxPendingNotificationBytesPerConnection: 8192,
    maxPendingNotificationBytesPerInstance: 16384,
    maxOperations: 8,
    operationRetentionMs: 60000,
    maxOperationDurationMs: 60000,
    maxConcurrentPasswordVerifications: 2,
    maxQueuedPasswordVerifications: 4,
    maxLoginAttemptsPerMinute: 20,
    loginFailureWindowMs: 60000,
    maxLoginDelayMs: 5000,
    maxSessions: 5,
  };

  const schemaItems = [
    {
      kind: 'attribute',
      id: 'schedule',
      label: 'Schedule',
      type: 'struct',
      nullable: false,
      access: ['read', 'write'],
      fields: [
        { id: 'hour', label: 'Hour', required: true, type: 'integer', nullable: false, minimum: 0, maximum: 23 },
        { id: 'label', label: 'Tag', required: true, type: 'string', nullable: true, maxBytes: 32 },
      ],
    },
    {
      kind: 'attribute',
      id: 'levels',
      label: 'Levels',
      type: 'array',
      nullable: false,
      access: ['read', 'write'],
      minItems: 1,
      maxItems: 4,
      element: { type: 'integer', nullable: true, minimum: 0, maximum: 100 },
    },
    {
      kind: 'attribute',
      id: 'calib',
      label: 'Calibration',
      type: 'raw',
      nullable: false,
      access: ['read', 'write'],
      maxBytes: 64,
    },
    {
      kind: 'attribute',
      id: 'ro_blob',
      label: 'ReadOnlyBlob',
      type: 'raw',
      nullable: false,
      access: ['read'],
      maxBytes: 64,
    },
  ];

  const readJson = (req: IncomingMessage) =>
    new Promise<Record<string, unknown>>((resolve, reject) => {
      const chunks: unknown[] = [];
      req.on('data', (c: unknown) => chunks.push(c));
      req.on('end', () => {
        try {
          resolve(JSON.parse(Buffer.concat(chunks).toString('utf8')));
        } catch (err) {
          reject(err);
        }
      });
      req.on('error', reject);
    });

  const sendJson = (res: ServerResponse, status: number, body: unknown) => {
    res.writeHead(status, { 'Content-Type': 'application/json', 'Cache-Control': 'no-store' });
    res.end(JSON.stringify(body));
  };

  const server: Server = createServer(async (req, res) => {
    const url = req.url ?? '/';
    if (req.method === 'GET' && url === '/') {
      res.writeHead(200, {
        'Content-Type': 'text/html; charset=utf-8',
        'Content-Security-Policy': csp,
        'Cache-Control': 'no-store',
      });
      res.end(html);
      return;
    }
    if (req.method === 'POST' && url === '/rpc') {
      const body = await readJson(req);
      const id = String(body.id ?? '1');
      const method = String(body.method ?? '');
      const params = (body.params ?? {}) as Record<string, unknown>;

      if (method === 'esp_cockpit.auth.status') {
        sendJson(res, 200, { jsonrpc: '2.0', id, result: { initialized: true, initializationAvailable: false } });
        return;
      }
      if (method === 'esp_cockpit.auth.session.get') {
        if (!state.loggedIn) {
          sendJson(res, 401, {});
          return;
        }
        sendJson(res, 200, { jsonrpc: '2.0', id, result: { authenticated: true, csrfToken: 'a'.repeat(64) } });
        return;
      }
      if (method === 'esp_cockpit.auth.login') {
        state.loggedIn = true;
        sendJson(res, 200, { jsonrpc: '2.0', id, result: { authenticated: true, csrfToken: 'a'.repeat(64) } });
        return;
      }
      if (method === 'esp_cockpit.auth.logout') {
        state.loggedIn = false;
        sendJson(res, 200, { jsonrpc: '2.0', id, result: { loggedOut: true } });
        return;
      }
      if (method === 'esp_cockpit.capabilities.get') {
        if (state.failCapabilitiesOnce) {
          state.failCapabilitiesOnce = false;
          sendJson(res, 500, { error: 'simulated_failure' });
          return;
        }
        sendJson(res, 200, {
          jsonrpc: '2.0',
          id,
          result: {
            protocolVersion: { major: 1, minor: 0 },
            methods: ['esp_cockpit.capabilities.get', 'esp_cockpit.schema.list', 'esp_cockpit.read', 'esp_cockpit.write'],
            capabilities: [],
            clusters: [{ endpointId: '0', clusterId: 'io', endpointLabel: 'Main', clusterLabel: 'IO', schemaVersion: 1 }],
            limits,
          },
        });
        return;
      }
      if (method === 'esp_cockpit.schema.list') {
        sendJson(res, 200, {
          jsonrpc: '2.0',
          id,
          result: { endpointId: '0', clusterId: 'io', schemaVersion: 1, items: schemaItems, nextCursor: null },
        });
        return;
      }
      if (method === 'esp_cockpit.read') {
        const items = ((params.items as { path: { attributeId: string } }[]) ?? []).map((it) => {
          const aid = it.path.attributeId;
          if (aid === 'schedule') return { path: it.path, status: 'ok', value: state.structVal, version: state.structVer };
          if (aid === 'levels') return { path: it.path, status: 'ok', value: state.arrVal, version: state.arrVer };
          if (aid === 'calib') return { path: it.path, status: 'ok', value: state.rawVal, version: state.rawVer };
          return { path: it.path, status: 'ok', value: Buffer.from([1, 2, 3, 4]).toString('base64'), version: 'v1' };
        });
        sendJson(res, 200, { jsonrpc: '2.0', id, result: { items } });
        return;
      }
      if (method === 'esp_cockpit.write') {
        const reqItems = (params.items as { path: { attributeId: string }; value: unknown; expectedVersion: string }[]) ?? [];
        const out = reqItems.map((it) => {
          const aid = it.path.attributeId;
          if (aid === 'schedule' && state.conflictOnce) {
            state.conflictOnce = false;
            state.structVal = { hour: 9, label: 'morning' };
            state.structVer = 'v2';
            return { path: it.path, status: 'error', error: { code: -32003, message: 'version_conflict' } };
          }
          if (aid === 'schedule') {
            state.structVal = it.value as { hour: number; label: string | null };
            state.structVer = 'v3';
            return { path: it.path, status: 'ok', version: state.structVer };
          }
          if (aid === 'levels') {
            state.arrVal = it.value as (number | null)[];
            state.arrVer = 'v2';
            return { path: it.path, status: 'ok', version: state.arrVer };
          }
          return { path: it.path, status: 'ok', version: 'v2' };
        });
        sendJson(res, 200, { jsonrpc: '2.0', id, result: { items: out } });
        return;
      }
      sendJson(res, 200, { jsonrpc: '2.0', id, error: { code: -32601, message: 'method_not_found' } });
      return;
    }
    res.writeHead(404);
    res.end();
  });

  return new Promise<{ url: string; state: MockServerState; close: () => Promise<void> }>((resolve) => {
    server.listen(0, '127.0.0.1', () => {
      const addr = server.address() as AddressInfo;
      resolve({
        url: `http://127.0.0.1:${addr.port}`,
        state,
        close: () => new Promise<void>((r) => server.close(() => r())),
      });
    });
  });
}

async function runAxe(page: import('@playwright/test').Page, label: string) {
  const res = await new AxeBuilder({ page })
    .withTags(['wcag2a', 'wcag2aa', 'wcag21a', 'wcag21aa', 'wcag22aa'])
    .analyze();
  expect(res.violations, `axe-core violations (${label}): ${JSON.stringify(res.violations, null, 2)}`).toEqual([]);
}

test('strict CSP, P1/P2 WebUI fixes, and axe-core WCAG 2.2 AA (light mode)', async ({ page }) => {
  const srv = await startMockServer({ failCapabilitiesOnce: true, conflictOnce: true });
  const cspViolations: string[] = [];
  const consoleErrors: string[] = [];
  const pageErrors: string[] = [];
  page.on('console', (msg) => {
    if (msg.type() === 'error') {
      const txt = msg.text();
      // Expected negative-path responses exercised by this mock test:
      // initial unauthenticated 401 probe, simulated capabilities.get 500, and unmocked WS 404.
      if (
        txt.includes('status of 401') ||
        txt.includes('status of 500') ||
        txt.includes('/rpc/ws')
      ) {
        return;
      }
      consoleErrors.push(txt);
    }
  });
  page.on('pageerror', (err) => pageErrors.push(String(err)));
  await page.addInitScript(() => {
    document.addEventListener('securitypolicyviolation', (e) => {
      (window as unknown as { __cspv?: string[] }).__cspv ??= [];
      (window as unknown as { __cspv: string[] }).__cspv.push(`${e.violatedDirective}:${e.blockedURI}`);
    });
  });
  await page.route('**/*', (route) => {
    const reqUrl = route.request().url();
    if (reqUrl.startsWith(srv.url) || reqUrl.startsWith('ws://127.0.0.1')) {
      return route.continue();
    }
    return route.abort();
  });

  try {
    await page.goto(srv.url);
    await runAxe(page, 'login-light');

    // UI-P2-7: post-login capabilities.get failure must surface error cleanly on login card.
    await page.locator('#login-pw').fill('CorrectHorse#99');
    await page.getByRole('button', { name: 'Sign In' }).click();
    await expect(page.locator('#login-error')).toBeVisible();

    // Retry login succeeds and loads cluster.
    await page.locator('#login-pw').fill('CorrectHorse#99');
    await page.getByRole('button', { name: 'Sign In' }).click();
    await expect(page.locator('#attr-0-io-schedule-lbl')).toBeVisible();

    // UI-P2-2: raw read-only Copy button and writable Export .bin button exist.
    await expect(page.getByRole('button', { name: 'Copy' })).toBeVisible();
    await expect(page.getByRole('button', { name: 'Export .bin' })).toBeVisible();

    // UI-P1-1: nullable struct field "Set to Null" stays checked and hides its input.
    const structSetNull = page.locator('fieldset').filter({ hasText: 'Hour' }).getByLabel('Set to Null');
    await structSetNull.check();
    await expect(structSetNull).toBeChecked();

    // UI-P2-6: nullable array element "Set to Null" leaves zero dangling <label for>.
    const arrSetNull = page.locator('fieldset').filter({ hasText: 'Levels' }).getByLabel('Set to Null').first();
    await arrSetNull.check();
    await expect(arrSetNull).toBeChecked();
    const danglingLabels = await page.evaluate(() => {
      const labels = Array.from(document.querySelectorAll('label[for]'));
      return labels
        .map((l) => l.getAttribute('for') || '')
        .filter((id) => id && !document.getElementById(id));
    });
    expect(danglingLabels).toEqual([]);

    // Trigger -32003 conflict on Schedule, then edit Hour to invalid value 99 -> validation error MUST remain visible (UI-P2-1).
    await page.getByRole('button', { name: 'Save Changes' }).click();
    await expect(page.getByText('Version conflict (-32003)')).toBeVisible();
    const hourInput = page.locator('#attr-0-io-schedule-hour');
    await hourInput.fill('99');
    await page.getByRole('button', { name: 'Save Changes' }).click();
    await expect(page.getByText('Maximum value is 23.')).toBeVisible();

    // UI-P2-3: switching to zh localizes validation error message.
    await page.locator('#app-lang-select').selectOption('zh');
    await page.getByRole('button', { name: '保存更改' }).click();
    await expect(page.getByText('最大值为 23。')).toBeVisible();
    await page.locator('#app-lang-select').selectOption('en');

    // UI-P2-5: numeric draft "9" matches remote 9 in ConflictValueView (not highlighted as diff-changed).
    await hourInput.fill('9');
    const hourDiffs = await page
      .locator('.conflict-panel .kv-pair dt')
      .filter({ hasText: 'Hour' })
      .evaluateAll((els) => els.filter((el) => el.classList.contains('diff-changed')).length);
    expect(hourDiffs).toBe(0);

    await runAxe(page, 'cluster-conflict-light');

    const collected = await page.evaluate(() => (window as unknown as { __cspv?: string[] }).__cspv ?? []);
    cspViolations.push(...collected);
    expect(cspViolations).toEqual([]);
    expect(consoleErrors).toEqual([]);
    expect(pageErrors).toEqual([]);
  } finally {
    await srv.close();
  }
});

test('axe-core WCAG 2.2 AA in dark mode and mobile viewport', async ({ browser }) => {
  const srv = await startMockServer({ loggedIn: true });
  try {
    const darkCtx = await browser.newContext({ colorScheme: 'dark', viewport: { width: 1280, height: 800 } });
    const darkPage = await darkCtx.newPage();
    await darkPage.goto(srv.url);
    await expect(darkPage.locator('#attr-0-io-schedule-lbl')).toBeVisible();
    await runAxe(darkPage, 'cluster-dark');
    await darkCtx.close();

    const mobileCtx = await browser.newContext({ colorScheme: 'light', viewport: { width: 375, height: 812 } });
    const mobilePage = await mobileCtx.newPage();
    await mobilePage.goto(srv.url);
    await expect(mobilePage.locator('#attr-0-io-schedule-lbl')).toBeVisible();
    await runAxe(mobilePage, 'cluster-mobile');
    await mobileCtx.close();
  } finally {
    await srv.close();
  }
});
