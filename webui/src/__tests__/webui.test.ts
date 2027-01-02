import { describe, expect, it, vi } from 'vitest';
import {
  base64ToBytes,
  bytesToBase64,
  bytesToHex,
  formatBitmapHex,
  formatNumberWithPrecision,
  hexToBytes,
  parseBitmapHex,
  parseInt64Decimal,
  parseUint64Decimal,
} from '../codec';
import {
  canUseBigIntSlider,
  canUseIntSlider,
  canUseNumberSlider,
  formatReadOnlyValue,
  valuesEqualForSchema,
} from '../components/ValueControl';
import {
  detectLocale,
  DICTS,
  resolveBitLabel,
  resolveClusterLabel,
  resolveEndpointLabel,
  resolveEnumLabel,
  resolveFieldLabel,
  resolveSchemaLabel,
} from '../i18n';
import {
  AUTH_LOGIN_TIMEOUT_MS,
  AUTH_PW_CHANGE_TIMEOUT_MS,
  getMethodTimeoutMs,
  RpcClient,
  RpcClientError,
  WsClient,
} from '../rpc';
import type { AttributeSchema, JsonValue, SchemaItem } from '../types';
import {
  applyAcceptDeviceValue,
  applyPrepareOverwrite,
  applySubscribeSnapshotItem,
  type AttrRuntimeState,
} from '../state';
import {
  chunkItems,
  isClusterSchemaValid,
  isNewerSequence,
  parseBigIntSafe,
  utf8ByteLength,
  validatePasswordPolicy,
  validateRawInput,
} from '../validation';

describe('validation helpers', () => {
  it('computes UTF-8 byte lengths accurately without truncation', () => {
    expect(utf8ByteLength('abc')).toBe(3);
    expect(utf8ByteLength('中文')).toBe(6);
    const out = validateRawInput({ type: 'string', nullable: false, maxBytes: 5 }, '中文', 64);
    expect(out.ok).toBe(false);
    expect(out.error).toContain('6 / 5');
  });

  it('enforces strict int32 integer syntax and bounds', () => {
    const desc = { type: 'integer', nullable: false, minimum: 0, maximum: 100 };
    expect(validateRawInput(desc, '42', 64)).toEqual({ ok: true, value: 42 });
    expect(validateRawInput(desc, '42.0', 64).ok).toBe(false);
    expect(validateRawInput(desc, '1e2', 64).ok).toBe(false);
    expect(validateRawInput(desc, '101', 64).ok).toBe(false);
    expect(validateRawInput({ type: 'integer', nullable: false }, '2147483648', 64).ok).toBe(false);
    expect(validateRawInput({ type: 'integer', nullable: true }, null, 64)).toEqual({
      ok: true,
      value: null,
    });
  });

  it('validates finite numbers and enum membership', () => {
    expect(validateRawInput({ type: 'number', nullable: false }, 'NaN', 64).ok).toBe(false);
    expect(validateRawInput({ type: 'number', nullable: false }, '3.5', 64)).toEqual({
      ok: true,
      value: 3.5,
    });
    const en = { type: 'enum', nullable: false, enumValues: ['off', 'on'] };
    expect(validateRawInput(en, 'on', 64)).toEqual({ ok: true, value: 'on' });
    expect(validateRawInput(en, 'auto', 64).ok).toBe(false);
  });

  it('validates cluster schemas and allows void command result null type', () => {
    const valid: SchemaItem[] = [
      { kind: 'attribute', id: 'en', type: 'boolean', nullable: false, access: ['read', 'write'] },
      {
        kind: 'command',
        id: 'reboot',
        arguments: [],
        result: { type: 'null', nullable: true },
        retrySafe: false,
      },
    ];
    expect(isClusterSchemaValid(valid)).toBe(true);

    const badType: SchemaItem[] = [
      { kind: 'attribute', id: 'x', type: 'blob', nullable: false, access: ['read'] },
    ];
    expect(isClusterSchemaValid(badType)).toBe(false);

    const badAttrNull: SchemaItem[] = [
      { kind: 'attribute', id: 'n', type: 'null', nullable: true, access: ['read'] },
    ];
    expect(isClusterSchemaValid(badAttrNull)).toBe(false);
  });

  it('chunks multi-path writes and compares BigInt subscription sequences', () => {
    expect(chunkItems([1, 2, 3, 4, 5], 2)).toEqual([[1, 2], [3, 4], [5]]);
    expect(isNewerSequence('1', null)).toBe(true);
    expect(isNewerSequence('9007199254740993', '9007199254740992')).toBe(true);
    expect(isNewerSequence('5', '5')).toBe(false);
  });
});

describe('i18n fallback rules', () => {
  it('resolves locale tags with zh-CN -> zh and fallback to en', () => {
    expect(detectLocale(['zh-CN', 'en-US'])).toBe('zh');
    expect(detectLocale(['fr-FR'])).toBe('en');
  });

  it('follows 5-level label, enum, bit, field, endpoint, and cluster fallback priority', () => {
    expect(resolveSchemaLabel('en', 'zone1', 'demo', 'setpoint', 'Setpoint')).toBe('Setpoint');
    expect(resolveSchemaLabel('en', 'zone1', 'demo', 'setpoint')).toBe('setpoint');
    expect(resolveEnumLabel('en', 'zone1', 'demo', 'mode', 'auto', 'Automatic')).toBe('Automatic');
    expect(resolveEnumLabel('en', 'zone1', 'demo', 'mode', 'auto')).toBe('auto');
    expect(resolveBitLabel('en', 'zone1', 'demo', 'faults', 'ovt', 'Over Temp')).toBe('Over Temp');
    expect(resolveFieldLabel('en', 'zone1', 'demo', 'pid', 'kp', 'Kp')).toBe('Kp');
    expect(resolveEndpointLabel('en', 'zone1', 'Zone 1')).toBe('Zone 1');
    expect(resolveClusterLabel('en', 'zone1', 'demo', 'Demo')).toBe('Demo');
  });
});

describe('rpc client contracts', () => {
  it('enforces minimum auth timeouts for hardware PBKDF2', () => {
    expect(AUTH_LOGIN_TIMEOUT_MS).toBeGreaterThanOrEqual(45_000);
    expect(AUTH_PW_CHANGE_TIMEOUT_MS).toBeGreaterThanOrEqual(60_000);
    expect(getMethodTimeoutMs('esp_cockpit.auth.login')).toBeGreaterThanOrEqual(45_000);
    expect(getMethodTimeoutMs('esp_cockpit.auth.initialize')).toBeGreaterThanOrEqual(45_000);
    expect(getMethodTimeoutMs('esp_cockpit.auth.password.change')).toBeGreaterThanOrEqual(60_000);
  });

  it('clears csrfToken and invokes onUnauthorized on HTTP 401', async () => {
    const client = new RpcClient();
    const onUnauthorized = vi.fn();
    client.setHandlers({ onUnauthorized });
    client.setCsrfToken('secret-csrf');

    const fetchMock = vi.fn().mockResolvedValue(new Response('', { status: 401 }));
    vi.stubGlobal('fetch', fetchMock);

    await expect(client.call('esp_cockpit.auth.session.get')).rejects.toThrow('Unauthorized');
    expect(client.getCsrfToken()).toBeNull();
    expect(onUnauthorized).toHaveBeenCalledTimes(1);

    vi.unstubAllGlobals();
  });

  it('validates password policy boundaries and maintains en/zh dictionary parity', () => {
    expect(validatePasswordPolicy('short')).toBe('length');
    expect(validatePasswordPolicy('12345678901')).toBe('length');
    expect(validatePasswordPolicy('   12345678901   ')).toBe('length');
    expect(validatePasswordPolicy('123456789012')).toBe('ok');
    expect(validatePasswordPolicy('a'.repeat(128))).toBe('ok');
    expect(validatePasswordPolicy('a'.repeat(129))).toBe('length');
    expect(validatePasswordPolicy('validPass123中文')).toBe('ascii');
    expect(validatePasswordPolicy('validPass\t123')).toBe('ascii');

    expect(Object.keys(DICTS.en).sort()).toEqual(Object.keys(DICTS.zh).sort());
  });

  it('surfaces HTTP 429 status and attaches X-CSRF-Token header', async () => {
    const client = new RpcClient();
    client.setCsrfToken('csrf-abc');
    const fetchMock = vi.fn().mockResolvedValue(new Response('', { status: 429 }));
    vi.stubGlobal('fetch', fetchMock);

    try {
      await client.call('esp_cockpit.auth.login', { password: 'example-password-123' });
      expect.unreachable('should have thrown');
    } catch (err) {
      expect(err).toBeInstanceOf(RpcClientError);
      expect((err as RpcClientError).httpStatus).toBe(429);
    }

    const [, init] = fetchMock.mock.calls[0];
    expect((init.headers as Record<string, string>)['X-CSRF-Token']).toBe('csrf-abc');
    vi.unstubAllGlobals();
  });

  it('resets hasConnectedOnce on disconnect and skips reconnect on 4401', () => {
    vi.useFakeTimers();
    const instances: MockWs[] = [];
    class MockWs {
      static OPEN = 1;
      readyState = 1;
      private listeners = new Map<string, Array<(ev?: unknown) => void>>();
      constructor(_url: string) {
        instances.push(this);
      }
      addEventListener(type: string, cb: (ev?: unknown) => void) {
        const list = this.listeners.get(type) ?? [];
        list.push(cb);
        this.listeners.set(type, list);
      }
      emit(type: string, ev?: unknown) {
        for (const cb of this.listeners.get(type) ?? []) {
          cb(ev);
        }
      }
      close() {}
      send() {}
    }
    vi.stubGlobal('WebSocket', MockWs as unknown as typeof WebSocket);
    vi.stubGlobal('window', { location: { protocol: 'https:', host: 'esp.local' } });

    const onOpen = vi.fn();
    const onAuthRevoked = vi.fn();
    const ws = new WsClient({ onOpen, onAuthRevoked });

    ws.connect();
    instances[0].emit('open');
    expect(onOpen).toHaveBeenLastCalledWith(false);

    ws.disconnect();
    ws.connect();
    instances[1].emit('open');
    expect(onOpen).toHaveBeenLastCalledWith(false);

    // 1012 triggers reconnect.
    instances[1].emit('close', { code: 1012 });
    vi.advanceTimersByTime(600);
    expect(instances.length).toBe(3);

    // 4401 triggers auth revocation and does not reconnect.
    instances[2].emit('close', { code: 4401 });
    expect(onAuthRevoked).toHaveBeenCalledTimes(1);
    vi.advanceTimersByTime(20_000);
    expect(instances.length).toBe(3);

    vi.unstubAllGlobals();
    vi.useRealTimers();
  });
});

describe('subscription snapshot & conflict state helpers', () => {
  const attr: AttributeSchema = {
    kind: 'attribute',
    id: 'temp',
    type: 'integer',
    nullable: false,
    access: ['read', 'write'],
  };
  const toDraft = (v: JsonValue) => (v === null ? null : String(v));
  const initialDraft = () => '';

  it('applies subscribe snapshot items without status and resets seq on reconnect', () => {
    const prev: AttrRuntimeState = {
      deviceValue: 20,
      deviceVersion: 'v1',
      hasDeviceValue: true,
      lastSeq: '5',
      draft: '20',
      isDirty: false,
      bgHint: undefined,
      fieldError: null,
      conflict: null,
    };
    const next = applySubscribeSnapshotItem(
      prev,
      {
        path: { endpointId: '0', clusterId: 'env', attributeId: 'temp' },
        value: 24,
        version: 'v2',
        sequence: '0',
      },
      attr,
      toDraft,
    );
    expect(next.deviceValue).toBe(24);
    expect(next.deviceVersion).toBe('v2');
    expect(next.lastSeq).toBe('0');
    expect(next.draft).toBe('24');

    const skipped = applySubscribeSnapshotItem(
      next,
      { path: { endpointId: '0', clusterId: 'env', attributeId: 'temp' }, status: 'error', value: 99 },
      attr,
      toDraft,
    );
    expect(skipped.deviceValue).toBe(24);
  });

  it('clears stale remote values and bgHint on accept and overwrite conflict actions', () => {
    const conflicted: AttrRuntimeState = {
      deviceValue: 20,
      deviceVersion: 'v1',
      hasDeviceValue: true,
      lastSeq: '3',
      draft: '99',
      isDirty: true,
      bgHint: 21,
      latestRemoteValue: 21,
      latestRemoteVersion: 'v2',
      fieldError: 'conflict',
      conflict: { isWriteOnly: false, remoteValue: 25, remoteVersion: 'v3' },
    };

    const accepted = applyAcceptDeviceValue(conflicted, attr, toDraft, initialDraft);
    expect(accepted.deviceValue).toBe(25);
    expect(accepted.deviceVersion).toBe('v3');
    expect(accepted.isDirty).toBe(false);
    expect(accepted.bgHint).toBeUndefined();
    expect(accepted.latestRemoteValue).toBeUndefined();
    expect(accepted.latestRemoteVersion).toBeUndefined();

    const overwritten = applyPrepareOverwrite(conflicted, 'v3');
    expect(overwritten.deviceVersion).toBe('v3');
    expect(overwritten.isDirty).toBe(true);
    expect(overwritten.bgHint).toBeUndefined();
    expect(overwritten.latestRemoteValue).toBeUndefined();
    expect(overwritten.latestRemoteVersion).toBeUndefined();
    expect(overwritten.conflict).toBeNull();
  });
});

describe('11-type codecs, validation, and slider eligibility', () => {
  it('enforces strict RFC 4648 Base64 and Hex round-trips', () => {
    const bytes = new Uint8Array([0x01, 0x02, 0x03, 0xfe, 0xff]);
    expect(bytesToBase64(bytes)).toBe('AQID/v8=');
    expect(base64ToBytes('AQID/v8=')).toEqual(bytes);
    expect(base64ToBytes('AB==')).toBeNull();
    expect(base64ToBytes('AQI D')).toBeNull();
    expect(bytesToHex(bytes)).toBe('01 02 03 FE FF');
    expect(hexToBytes('01 02:03-fe ff')).toEqual(bytes);
    expect(hexToBytes('01A')).toBeNull();
  });

  it('parses int64, uint64, and bitmap using BigInt without 53-bit loss', () => {
    expect(parseInt64Decimal('-9223372036854775808')).toBe(-9223372036854775808n);
    expect(parseInt64Decimal('-0')).toBeNull();
    expect(parseUint64Decimal('18446744073709551615')).toBe(18446744073709551615n);
    expect(parseUint64Decimal('18446744073709551616')).toBeNull();
    expect(parseBitmapHex('0x0A')).toBe(10n);
    expect(formatBitmapHex(10n)).toBe('0xa');
    expect(formatNumberWithPrecision(1.005, 2)).toBe('1.01');
  });

  it('validates all 11 schema types and isolates array<array> and depth > 2', () => {
    const valid: SchemaItem[] = [
      { kind: 'attribute', id: 'pwm', type: 'integer', nullable: false, access: ['read', 'write'], minimum: 0, maximum: 10000, step: 100 },
      { kind: 'attribute', id: 'temp', type: 'number', nullable: false, access: ['read', 'write'], minimum: -40, maximum: 85, step: 0.5, precision: 1 },
      { kind: 'attribute', id: 'e64', type: 'int64', nullable: false, access: ['read'], minimum: '-1000', maximum: '1000', step: '10' },
      { kind: 'attribute', id: 'u64', type: 'uint64', nullable: false, access: ['read'], minimum: '0', maximum: '18446744073709551600', step: '10' },
      {
        kind: 'attribute',
        id: 'faults',
        type: 'bitmap',
        nullable: false,
        access: ['read', 'write'],
        bitWidth: 8,
        validMask: '0x5',
        bits: [
          { bit: 0, id: 'a' },
          { bit: 2, id: 'b' },
        ],
      },
      { kind: 'attribute', id: 'raw', type: 'raw', nullable: false, access: ['read', 'write'], maxBytes: 32 },
      {
        kind: 'attribute',
        id: 'pid',
        type: 'struct',
        nullable: false,
        access: ['read', 'write'],
        fields: [
          { id: 'kp', required: true, type: 'integer', nullable: false, minimum: 0, maximum: 100 },
        ],
      },
      {
        kind: 'attribute',
        id: 'rules',
        type: 'array',
        nullable: false,
        access: ['read', 'write'],
        minItems: 0,
        maxItems: 4,
        element: {
          type: 'struct',
          nullable: false,
          fields: [{ id: 'en', required: true, type: 'boolean', nullable: false }],
        },
      },
    ];
    expect(isClusterSchemaValid(valid)).toBe(true);

    const arrOfArr: SchemaItem[] = [
      {
        kind: 'attribute',
        id: 'bad',
        type: 'array',
        nullable: false,
        access: ['read'],
        maxItems: 2,
        element: { type: 'array', nullable: false, maxItems: 2, element: { type: 'boolean', nullable: false } },
      },
    ];
    expect(isClusterSchemaValid(arrOfArr)).toBe(false);

    expect(
      validateRawInput(valid[4] as AttributeSchema, '0x2', 64, 32).ok,
    ).toBe(false);
    expect(
      validateRawInput(valid[4] as AttributeSchema, '0x5', 64, 32),
    ).toEqual({ ok: true, value: '0x5' });
    expect(
      validateRawInput(valid[6] as AttributeSchema, { kp: 50 }, 64, 32),
    ).toEqual({ ok: true, value: { kp: 50 } });
    expect(
      validateRawInput(valid[7] as AttributeSchema, [{ en: true }], 64, 32),
    ).toEqual({ ok: true, value: [{ en: true }] });
  });

  it('checks slider eligibility with step divisibility and BigInt step count', () => {
    expect(canUseIntSlider({ type: 'integer', nullable: false, minimum: 0, maximum: 10000, step: 100 })).toBe(true);
    expect(canUseIntSlider({ type: 'integer', nullable: false, minimum: 10, maximum: 10, step: 1 })).toBe(false);
    expect(canUseIntSlider({ type: 'integer', nullable: false, minimum: 0, maximum: 100, step: 30 })).toBe(false);
    expect(canUseNumberSlider({ type: 'number', nullable: false, minimum: 16, maximum: 30, step: 0.5 })).toBe(true);
    expect(
      canUseBigIntSlider({
        type: 'uint64',
        nullable: false,
        minimum: '900719925474099300',
        maximum: '900719925474100300',
        step: '10',
      }),
    ).toBe(true);
  });

  it('formats numeric string drafts with precision/unit and safely parses BigInt sequences', () => {
    expect(
      formatReadOnlyValue('en', '0', 'demo', 'temp_c', { type: 'number', nullable: false, precision: 1, unit: 'C' }, '25'),
    ).toBe('25.0 C');
    expect(parseBigIntSafe('42')).toBe(42n);
    expect(parseBigIntSafe('not-a-number')).toBeNull();
    expect(isNewerSequence('bad', '10')).toBe(false);
    expect(isNewerSequence('11', 'bad')).toBe(true);
  });

  it('compares schema values canonically across numeric drafts and struct key order', () => {
    const structSchema: AttributeSchema = {
      kind: 'attribute',
      id: 'sched',
      type: 'struct',
      nullable: false,
      access: ['read', 'write'],
      fields: [
        { id: 'hour', required: true, type: 'integer', nullable: false, minimum: 0, maximum: 23 },
        { id: 'gain', required: true, type: 'number', nullable: false },
      ],
    };
    expect(
      valuesEqualForSchema(structSchema, { gain: '1.5', hour: '15' }, { hour: 15, gain: 1.5 }),
    ).toBe(true);
    expect(
      valuesEqualForSchema(structSchema, { gain: '2.0', hour: '15' }, { hour: 15, gain: 1.5 }),
    ).toBe(false);
  });

  it('localizes validation errors in en/zh and keeps full dictionary key parity', () => {
    expect(Object.keys(DICTS.en).sort()).toEqual(Object.keys(DICTS.zh).sort());
    const zhOut = validateRawInput({ type: 'integer', nullable: false, minimum: 0, maximum: 10 }, '99', 64, 32, 'zh');
    expect(zhOut.ok).toBe(false);
    expect(zhOut.error).toContain('最大值');
    const enOut = validateRawInput({ type: 'integer', nullable: false, minimum: 0, maximum: 10 }, '99', 64, 32, 'en');
    expect(enOut.ok).toBe(false);
    expect(enOut.error).toContain('Maximum value');
  });

  it('ignores depth > 2 nested schemas and invalid bitmap/int64/uint64 definitions', () => {
    const depth3: SchemaItem[] = [
      {
        kind: 'attribute',
        id: 'deep',
        type: 'struct',
        nullable: false,
        access: ['read'],
        fields: [
          {
            id: 'a',
            required: true,
            type: 'struct',
            nullable: false,
            fields: [
              { id: 'b', required: true, type: 'struct', nullable: false, fields: [{ id: 'c', required: true, type: 'boolean', nullable: false }] },
            ],
          },
        ],
      },
    ];
    expect(isClusterSchemaValid(depth3)).toBe(false);

    const badBitmap: SchemaItem[] = [
      {
        kind: 'attribute',
        id: 'bm',
        type: 'bitmap',
        nullable: false,
        access: ['read'],
        bitWidth: 8,
        validMask: '0x1',
        bits: [{ bit: 1, id: 'mismatch' }],
      },
    ];
    expect(isClusterSchemaValid(badBitmap)).toBe(false);
  });

  it('prevents stale WebSocket close events (including 4401) from breaking a reconnected session', () => {
    const sockets: FakeSocket[] = [];
    class FakeSocket {
      static OPEN = 1;
      readyState = 1;
      listeners = new Map<string, ((ev: unknown) => void)[]>();
      constructor(public url: string) {
        sockets.push(this);
      }
      addEventListener(type: string, cb: (ev: unknown) => void) {
        const list = this.listeners.get(type) ?? [];
        list.push(cb);
        this.listeners.set(type, list);
      }
      emit(type: string, ev: unknown = {}) {
        for (const cb of this.listeners.get(type) ?? []) cb(ev);
      }
      send(_data: string) {}
      close(_code?: number, _reason?: string) {
        this.readyState = 3;
      }
    }

    const origWs = globalThis.WebSocket;
    const origWin = (globalThis as { window?: unknown }).window;
    (globalThis as { WebSocket: unknown }).WebSocket = FakeSocket;
    (globalThis as { window: unknown }).window = { location: { protocol: 'https:', host: 'dev.local' } };
    try {
      const onAuthRevoked = vi.fn();
      const onClose = vi.fn();
      const onOpen = vi.fn();
      const client = new WsClient({ onOpen, onClose, onAuthRevoked });

      client.connect();
      const ws1 = sockets[0];
      ws1.emit('open');
      expect(onOpen).toHaveBeenCalledTimes(1);

      client.disconnect();
      client.connect();
      const ws2 = sockets[1];
      ws2.emit('open');
      expect(onOpen).toHaveBeenCalledTimes(2);
      expect(client.isOpen()).toBe(true);

      // Delayed 4401 close from ws1 must be ignored completely.
      ws1.emit('close', { code: 4401 });
      expect(onAuthRevoked).not.toHaveBeenCalled();
      expect(onClose).not.toHaveBeenCalled();
      expect(client.isOpen()).toBe(true);
    } finally {
      (globalThis as { WebSocket: unknown }).WebSocket = origWs;
      (globalThis as { window: unknown }).window = origWin;
    }
  });
});
