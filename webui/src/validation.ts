import type { JsonPrimitive, ParamConstraints, SchemaItem } from './types';

export const INT32_MIN = -2147483648;
export const INT32_MAX = 2147483647;

const KNOWN_TYPES = new Set(['boolean', 'integer', 'number', 'enum', 'string']);
const KNOWN_ACCESS = new Set(['read', 'write']);
const INTEGER_TEXT_RE = /^-?\d+$/;

const encoder = new TextEncoder();

export function utf8ByteLength(text: string): number {
  return encoder.encode(text).length;
}

function isValidParamConstraints(p: ParamConstraints, allowNullType: boolean): boolean {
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
  }
  return true;
}

/**
 * Validate a complete cluster schema page list before rendering controls.
 * Unknown kind/type/access isolates only the affected cluster.
 */
export function isClusterSchemaValid(items: SchemaItem[]): boolean {
  for (const item of items) {
    if (item.kind === 'attribute') {
      if (!isValidParamConstraints(item, false)) {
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
        if (!isValidParamConstraints(arg, false)) {
          return false;
        }
      }
      // Void command/method results legally use { type: "null", nullable: true }.
      if (!isValidParamConstraints(item.result, true)) {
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
  value?: JsonPrimitive;
  error?: string;
}

/**
 * Validate raw UI input against schema constraints without silently truncating strings.
 */
export function validateRawInput(
  constraints: ParamConstraints,
  raw: string | boolean | null,
  maxStringBytes: number,
): ValidationOutcome {
  if (raw === null) {
    if (constraints.nullable) {
      return { ok: true, value: null };
    }
    return { ok: false, error: 'Value cannot be null.' };
  }

  switch (constraints.type) {
    case 'boolean':
      if (typeof raw !== 'boolean') {
        return { ok: false, error: 'Expected boolean value.' };
      }
      return { ok: true, value: raw };

    case 'integer': {
      const s = String(raw).trim();
      if (!INTEGER_TEXT_RE.test(s)) {
        return { ok: false, error: 'Enter a strict integer (no decimals or exponents).' };
      }
      const n = Number(s);
      if (!Number.isSafeInteger(n) || n < INT32_MIN || n > INT32_MAX) {
        return { ok: false, error: `Integer must be between ${INT32_MIN} and ${INT32_MAX}.` };
      }
      if (constraints.minimum !== undefined && n < constraints.minimum) {
        return { ok: false, error: `Minimum value is ${constraints.minimum}.` };
      }
      if (constraints.maximum !== undefined && n > constraints.maximum) {
        return { ok: false, error: `Maximum value is ${constraints.maximum}.` };
      }
      return { ok: true, value: n };
    }

    case 'number': {
      const s = String(raw).trim();
      if (s.length === 0) {
        return { ok: false, error: 'Enter a valid number.' };
      }
      const n = Number(s);
      if (!Number.isFinite(n)) {
        return { ok: false, error: 'Value must be a finite number.' };
      }
      if (constraints.minimum !== undefined && n < constraints.minimum) {
        return { ok: false, error: `Minimum value is ${constraints.minimum}.` };
      }
      if (constraints.maximum !== undefined && n > constraints.maximum) {
        return { ok: false, error: `Maximum value is ${constraints.maximum}.` };
      }
      return { ok: true, value: n };
    }

    case 'enum': {
      const s = String(raw);
      if (!constraints.enumValues || !constraints.enumValues.includes(s)) {
        return { ok: false, error: 'Select a valid option.' };
      }
      return { ok: true, value: s };
    }

    case 'string': {
      const s = String(raw);
      const limit = constraints.maxBytes ?? maxStringBytes;
      const bytes = utf8ByteLength(s);
      if (bytes > limit) {
        return { ok: false, error: `Exceeds maximum length (${bytes} / ${limit} UTF-8 bytes).` };
      }
      return { ok: true, value: s };
    }

    default:
      return { ok: false, error: 'Unsupported parameter type.' };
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
 * Returns true strictly when nextSeq > lastSeq using BigInt decimal comparison.
 */
export function isNewerSequence(nextSeq: string, lastSeq: string | null): boolean {
  const next = BigInt(nextSeq);
  if (lastSeq === null) {
    return true;
  }
  return next > BigInt(lastSeq);
}

/**
 * Client-side password policy pre-check matching device normalization:
 * trim leading/trailing ASCII space (0x20) only, require printable ASCII (0x20..0x7E)
 * and length 12..128 bytes.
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
