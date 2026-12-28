import { describe, expect, it, vi } from 'vitest';
import { detectLocale, DICTS, resolveEnumLabel, resolveSchemaLabel } from '../i18n';
import {
  AUTH_LOGIN_TIMEOUT_MS,
  AUTH_PW_CHANGE_TIMEOUT_MS,
  getMethodTimeoutMs,
  RpcClient,
  RpcClientError,
  WsClient,
} from '../rpc';
import type { AttributeSchema, SchemaItem } from '../types';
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

  it('follows label and enum fallback priority', () => {
    expect(resolveSchemaLabel('en', '0/demo', 'setpoint', 'Setpoint')).toBe('Setpoint');
    expect(resolveSchemaLabel('en', '0/demo', 'setpoint')).toBe('setpoint');
    expect(resolveEnumLabel('en', '0/demo', 'mode', 'auto', 'Automatic')).toBe('Automatic');
    expect(resolveEnumLabel('en', '0/demo', 'mode', 'auto')).toBe('auto');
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
  const toDraft = (v: string | number | boolean | null) => (v === null ? null : String(v));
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
        path: { clusterId: '0/env', attributeId: 'temp' },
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
      { path: { clusterId: '0/env', attributeId: 'temp' }, status: 'error', value: 99 },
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
