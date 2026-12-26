import { describe, expect, it, vi } from 'vitest';
import { detectLocale, resolveEnumLabel, resolveSchemaLabel } from '../i18n';
import {
  AUTH_LOGIN_TIMEOUT_MS,
  AUTH_PW_CHANGE_TIMEOUT_MS,
  getMethodTimeoutMs,
  RpcClient,
} from '../rpc';
import type { SchemaItem } from '../types';
import {
  chunkItems,
  isClusterSchemaValid,
  isNewerSequence,
  utf8ByteLength,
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
});
