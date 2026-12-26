import { defineConfig } from '@playwright/test';

const HOST = process.env.COCKPIT_HOST || 'esp-cockpit-e2e.local';
const IP = process.env.COCKPIT_IP || '192.168.99.183';
const BASE_URL = process.env.COCKPIT_URL || `https://${HOST}`;

export default defineConfig({
  testDir: '.',
  testMatch: '*.spec.ts',
  timeout: 120_000,
  expect: {
    timeout: 20_000,
  },
  workers: 1,
  retries: 0,
  reporter: [['list']],
  use: {
    baseURL: BASE_URL,
    // Chromium cannot trust the test-only Root CA in-memory without NSS import;
    // cockpit.spec.ts explicitly validates the leaf cert against ca_cert.pem via Node tls.
    ignoreHTTPSErrors: true,
    viewport: { width: 1280, height: 800 },
    launchOptions: {
      args: [
        `--host-resolver-rules=MAP ${HOST} ${IP}`,
      ],
    },
  },
});
