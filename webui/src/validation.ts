import {
  base64ToBytes,
  parseBitmapHex,
  parseInt64Decimal,
  parseUint64Decimal,
} from './codec';
import { translate, type Locale } from './i18n';
import type { JsonObject, JsonValue, ParamConstraints, SchemaItem } from './types';

export const INT32_MIN = -2147483648;
export const INT32_MAX = 2147483647;

const KNOWN_TYPES = new Set([
  'boolean',
  'integer',
  'number',
  'int64',
  'uint64',
  'enum',
  'string',
  'bitmap',
  'raw',
  'struct',
  'array',
]);
const KNOWN_ACCESS = new Set(['read', 'write']);
const INTEGER_TEXT_RE = /^-?\d+$/;

const encoder = new TextEncoder();

export function utf8ByteLength(text: string): number {
  return encoder.encode(text).length;
}

function isValidParamConstraints(
  p: ParamConstraints,
  allowNullType: boolean,
  depth: number,
): boolean {
  if (!p || typeof p.type !== 'string' || typeof p.nullable !== 'boolean') {
    return false;
  }
  if (p.type === 'null') {
    return allowNullType && p.nullable;
  }
  if (!KNOWN_TYPES.has(p.type)) {
    return false;
  }
  if (p.type === 'enum') {
    if (!Array.isArray(p.enumValues) || p.enumValues.length === 0) {
      return false;
    }
    if (p.enumLabels !== undefined && p.enumLabels.length !== p.enumValues.length) {
      return false;
    }
  } else if (p.type === 'integer') {
    if (p.step !== undefined && (typeof p.step !== 'number' || !Number.isInteger(p.step) || p.step <= 0)) {
      return false;
    }
  } else if (p.type === 'number') {
    if (p.step !== undefined && (typeof p.step !== 'number' || !Number.isFinite(p.step) || p.step <= 0)) {
      return false;
    }
    if (p.precision !== undefined && (typeof p.precision !== 'number' || !Number.isInteger(p.precision) || p.precision < 0 || p.precision > 6)) {
      return false;
    }
  } else if (p.type === 'int64') {
    if (p.minimum !== undefined && (typeof p.minimum !== 'string' || parseInt64Decimal(p.minimum) === null)) {
      return false;
    }
    if (p.maximum !== undefined && (typeof p.maximum !== 'string' || parseInt64Decimal(p.maximum) === null)) {
      return false;
    }
    if (p.step !== undefined) {
      const st = typeof p.step === 'string' ? parseInt64Decimal(p.step) : null;
      if (st === null || st <= 0n) return false;
    }
  } else if (p.type === 'uint64') {
    if (p.minimum !== undefined && (typeof p.minimum !== 'string' || parseUint64Decimal(p.minimum) === null)) {
      return false;
    }
    if (p.maximum !== undefined && (typeof p.maximum !== 'string' || parseUint64Decimal(p.maximum) === null)) {
      return false;
    }
    if (p.step !== undefined) {
      const st = typeof p.step === 'string' ? parseUint64Decimal(p.step) : null;
      if (st === null || st <= 0n) return false;
    }
  } else if (p.type === 'bitmap') {
    if (typeof p.bitWidth !== 'number' || !Number.isInteger(p.bitWidth) || p.bitWidth < 1 || p.bitWidth > 64) {
      return false;
    }
    if (typeof p.validMask !== 'string') return false;
    const vm = parseBitmapHex(p.validMask);
    if (vm === null || vm === 0n) return false;
    if (!Array.isArray(p.bits) || p.bits.length === 0) return false;
    let mask = 0n;
    let prev = -1;
    const ids = new Set<string>();
    for (const b of p.bits) {
      if (!b || !Number.isInteger(b.bit) || b.bit < 0 || b.bit >= p.bitWidth || b.bit <= prev) {
        return false;
      }
      if (typeof b.id !== 'string' || b.id.length === 0 || ids.has(b.id)) {
        return false;
      }
      ids.add(b.id);
      prev = b.bit;
      mask |= 1n << BigInt(b.bit);
    }
    if (mask !== vm) return false;
  } else if (p.type === 'struct') {
    if (depth >= 2) return false;
    if (!Array.isArray(p.fields) || p.fields.length === 0) return false;
    const ids = new Set<string>();
    for (const f of p.fields) {
      if (typeof f.id !== 'string' || f.id.length === 0 || ids.has(f.id) || typeof f.required !== 'boolean') {
        return false;
      }
      ids.add(f.id);
      if (!isValidParamConstraints(f, false, depth + 1)) return false;
    }
  } else if (p.type === 'array') {
    if (depth >= 2) return false;
    if (!p.element || p.element.type === 'array') return false;
    if (typeof p.maxItems !== 'number' || !Number.isInteger(p.maxItems) || p.maxItems < 1) {
      return false;
    }
    const minI = p.minItems ?? 0;
    if (!Number.isInteger(minI) || minI < 0 || minI > p.maxItems) return false;
    if (!isValidParamConstraints(p.element, false, depth + 1)) return false;
  }
  return true;
}

/**
 * Validate a complete cluster schema page list before rendering controls.
 * Unknown kind/type/access or invalid nested definitions isolate only the affected cluster.
 */
export function isClusterSchemaValid(items: SchemaItem[]): boolean {
  for (const item of items) {
    if (item.kind === 'attribute') {
      if (!isValidParamConstraints(item, false, 0)) {
        return false;
      }
      if (!Array.isArray(item.access) || item.access.length === 0) {
        return false;
      }
      for (const a of item.access) {
        if (!KNOWN_ACCESS.has(a)) {
          return false;
        }
      }
    } else if (item.kind === 'command' || item.kind === 'method') {
      if (!Array.isArray(item.arguments)) {
        return false;
      }
      for (const arg of item.arguments) {
        if (typeof arg.id !== 'string' || typeof arg.required !== 'boolean') {
          return false;
        }
        if (!isValidParamConstraints(arg, false, 0)) {
          return false;
        }
      }
      if (!isValidParamConstraints(item.result, true, 0)) {
        return false;
      }
    } else {
      return false;
    }
  }
  return true;
}

export interface ValidationOutcome {
  ok: boolean;
  value?: JsonValue;
  error?: string;
}

function fmtMsg(locale: Locale, key: string, vars?: Record<string, string | number>): string {
  let msg = translate(locale, key);
  if (vars) {
    for (const [k, v] of Object.entries(vars)) {
      msg = msg.split(`{${k}}`).join(String(v));
    }
  }
  return msg;
}

/**
 * Validate a wire-shaped or string-draft value against schema constraints (all 11 types).
 * Never silently truncates strings or raw bytes; step and precision are UI hints only.
 */
export function validateRawInput(
  constraints: ParamConstraints,
  raw: JsonValue,
  maxStringBytes: number,
  maxRawBytes = 1024,
  locale: Locale = 'en',
): ValidationOutcome {
  if (raw === null) {
    if (constraints.nullable) {
      return { ok: true, value: null };
    }
    return { ok: false, error: fmtMsg(locale, 'val.notNull') };
  }

  switch (constraints.type) {
    case 'boolean':
      if (typeof raw !== 'boolean') {
        return { ok: false, error: fmtMsg(locale, 'val.boolExpected') };
      }
      return { ok: true, value: raw };

    case 'integer': {
      const s = String(raw).trim();
      if (!INTEGER_TEXT_RE.test(s)) {
        return { ok: false, error: fmtMsg(locale, 'val.intStrict') };
      }
      const n = Number(s);
      if (!Number.isSafeInteger(n) || n < INT32_MIN || n > INT32_MAX) {
        return { ok: false, error: fmtMsg(locale, 'val.intRange', { min: INT32_MIN, max: INT32_MAX }) };
      }
      if (typeof constraints.minimum === 'number' && n < constraints.minimum) {
        return { ok: false, error: fmtMsg(locale, 'val.minValue', { min: constraints.minimum }) };
      }
      if (typeof constraints.maximum === 'number' && n > constraints.maximum) {
        return { ok: false, error: fmtMsg(locale, 'val.maxValue', { max: constraints.maximum }) };
      }
      return { ok: true, value: n };
    }

    case 'number': {
      const s = String(raw).trim();
      if (s.length === 0) {
        return { ok: false, error: fmtMsg(locale, 'val.numValid') };
      }
      const n = Number(s);
      if (!Number.isFinite(n)) {
        return { ok: false, error: fmtMsg(locale, 'val.numFinite') };
      }
      if (typeof constraints.minimum === 'number' && n < constraints.minimum) {
        return { ok: false, error: fmtMsg(locale, 'val.minValue', { min: constraints.minimum }) };
      }
      if (typeof constraints.maximum === 'number' && n > constraints.maximum) {
        return { ok: false, error: fmtMsg(locale, 'val.maxValue', { max: constraints.maximum }) };
      }
      return { ok: true, value: n };
    }

    case 'int64': {
      const s = String(raw).trim();
      const v = parseInt64Decimal(s);
      if (v === null) {
        return { ok: false, error: fmtMsg(locale, 'val.int64Valid') };
      }
      if (typeof constraints.minimum === 'string') {
        const mn = parseInt64Decimal(constraints.minimum);
        if (mn !== null && v < mn) {
          return { ok: false, error: fmtMsg(locale, 'val.minValue', { min: constraints.minimum }) };
        }
      }
      if (typeof constraints.maximum === 'string') {
        const mx = parseInt64Decimal(constraints.maximum);
        if (mx !== null && v > mx) {
          return { ok: false, error: fmtMsg(locale, 'val.maxValue', { max: constraints.maximum }) };
        }
      }
      return { ok: true, value: v.toString() };
    }

    case 'uint64': {
      const s = String(raw).trim();
      const v = parseUint64Decimal(s);
      if (v === null) {
        return { ok: false, error: fmtMsg(locale, 'val.uint64Valid') };
      }
      if (typeof constraints.minimum === 'string') {
        const mn = parseUint64Decimal(constraints.minimum);
        if (mn !== null && v < mn) {
          return { ok: false, error: fmtMsg(locale, 'val.minValue', { min: constraints.minimum }) };
        }
      }
      if (typeof constraints.maximum === 'string') {
        const mx = parseUint64Decimal(constraints.maximum);
        if (mx !== null && v > mx) {
          return { ok: false, error: fmtMsg(locale, 'val.maxValue', { max: constraints.maximum }) };
        }
      }
      return { ok: true, value: v.toString() };
    }

    case 'enum': {
      const s = String(raw);
      if (!constraints.enumValues || !constraints.enumValues.includes(s)) {
        return { ok: false, error: fmtMsg(locale, 'val.enumSelect') };
      }
      return { ok: true, value: s };
    }

    case 'string': {
      const s = String(raw);
      const limit = constraints.maxBytes ?? maxStringBytes;
      const bytes = utf8ByteLength(s);
      if (bytes > limit) {
        return { ok: false, error: fmtMsg(locale, 'val.maxUtf8Bytes', { cur: bytes, limit }) };
      }
      return { ok: true, value: s };
    }

    case 'bitmap': {
      if (typeof raw !== 'string') {
        return { ok: false, error: fmtMsg(locale, 'val.bitmapExpected') };
      }
      const bm = parseBitmapHex(raw);
      if (bm === null) {
        return { ok: false, error: fmtMsg(locale, 'val.bitmapInvalid') };
      }
      const validMask = constraints.validMask ? parseBitmapHex(constraints.validMask) : null;
      if (validMask !== null && (bm & ~validMask) !== 0n) {
        return { ok: false, error: fmtMsg(locale, 'val.bitmapReserved') };
      }
      return { ok: true, value: `0x${bm.toString(16)}` };
    }

    case 'raw': {
      if (typeof raw !== 'string') {
        return { ok: false, error: fmtMsg(locale, 'val.rawExpected') };
      }
      const bytes = base64ToBytes(raw);
      if (bytes === null) {
        return { ok: false, error: fmtMsg(locale, 'val.rawInvalid') };
      }
      const limit = constraints.maxBytes ?? maxRawBytes;
      if (bytes.length > limit) {
        return { ok: false, error: fmtMsg(locale, 'val.rawMaxBytes', { cur: bytes.length, limit }) };
      }
      return { ok: true, value: raw };
    }

    case 'struct': {
      if (typeof raw !== 'object' || Array.isArray(raw) || !constraints.fields) {
        return { ok: false, error: fmtMsg(locale, 'val.objExpected') };
      }
      const obj = raw as JsonObject;
      const out: JsonObject = {};
      for (const f of constraints.fields) {
        const fid = f.id ?? '';
        if (!(fid in obj) || obj[fid] === undefined) {
          if (f.required) {
            return { ok: false, error: fmtMsg(locale, 'val.missingField', { field: f.label ?? fid }) };
          }
          continue;
        }
        const res = validateRawInput(f, obj[fid], maxStringBytes, maxRawBytes, locale);
        if (!res.ok) {
          return { ok: false, error: `${f.label ?? fid}: ${res.error}` };
        }
        out[fid] = res.value as JsonValue;
      }
      return { ok: true, value: out };
    }

    case 'array': {
      if (!Array.isArray(raw) || !constraints.element) {
        return { ok: false, error: fmtMsg(locale, 'val.arrExpected') };
      }
      const minI = constraints.minItems ?? 0;
      const maxI = constraints.maxItems ?? 32;
      if (raw.length < minI) {
        return { ok: false, error: fmtMsg(locale, 'val.arrMin', { min: minI }) };
      }
      if (raw.length > maxI) {
        return { ok: false, error: fmtMsg(locale, 'val.arrMax', { max: maxI }) };
      }
      const out: JsonValue[] = [];
      for (let i = 0; i < raw.length; i++) {
        const res = validateRawInput(constraints.element, raw[i], maxStringBytes, maxRawBytes, locale);
        if (!res.ok) {
          return { ok: false, error: `[${i}]: ${res.error}` };
        }
        out.push(res.value as JsonValue);
      }
      return { ok: true, value: out };
    }

    default:
      return { ok: false, error: fmtMsg(locale, 'val.unsupportedType') };
  }
}

export function chunkItems<T>(items: T[], chunkSize: number): T[][] {
  const size = Math.max(1, Math.floor(chunkSize));
  const batches: T[][] = [];
  for (let i = 0; i < items.length; i += size) {
    batches.push(items.slice(i, i + size));
  }
  return batches;
}

/**
 * Safely parse a decimal BigInt string without throwing SyntaxError.
 */
export function parseBigIntSafe(raw: string | null | undefined): bigint | null {
  if (typeof raw !== 'string') return null;
  const trimmed = raw.trim();
  if (!/^-?\d+$/.test(trimmed)) return null;
  try {
    return BigInt(trimmed);
  } catch {
    return null;
  }
}

/**
 * Returns true strictly when nextSeq > lastSeq using safe BigInt decimal comparison.
 */
export function isNewerSequence(nextSeq: string, lastSeq: string | null): boolean {
  const next = parseBigIntSafe(nextSeq);
  if (next === null) return false;
  if (lastSeq === null) {
    return true;
  }
  const last = parseBigIntSafe(lastSeq);
  if (last === null) return true;
  return next > last;
}

/**
 * Client-side password policy pre-check matching device normalization.
 */
export function validatePasswordPolicy(raw: string): 'ok' | 'length' | 'ascii' {
  let start = 0;
  let end = raw.length;
  while (start < end && raw.charCodeAt(start) === 0x20) {
    start++;
  }
  while (end > start && raw.charCodeAt(end - 1) === 0x20) {
    end--;
  }
  const len = end - start;
  for (let i = start; i < end; i++) {
    const code = raw.charCodeAt(i);
    if (code < 0x20 || code > 0x7e) {
      return 'ascii';
    }
  }
  if (len < 12 || len > 128) {
    return 'length';
  }
  return 'ok';
}
