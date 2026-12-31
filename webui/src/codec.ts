/**
 * Zero-dependency strict codecs for RFC 4648 Base64, Hex, Bitmap, and 64-bit decimal strings.
 */

const B64_ALPHABET = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
const B64_LUT = new Int16Array(128).fill(-1);
for (let i = 0; i < B64_ALPHABET.length; i++) {
  B64_LUT[B64_ALPHABET.charCodeAt(i)] = i;
}

export const INT64_MIN = -9223372036854775808n;
export const INT64_MAX = 9223372036854775807n;
export const UINT64_MIN = 0n;
export const UINT64_MAX = 18446744073709551615n;

const INT64_RE = /^-?(0|[1-9][0-9]*)$/;
const UINT64_RE = /^(0|[1-9][0-9]*)$/;
const BITMAP_HEX_RE = /^0x[0-9a-fA-F]{1,16}$/;

export function bytesToBase64(bytes: Uint8Array): string {
  if (bytes.length === 0) return '';
  let out = '';
  let i = 0;
  while (i + 3 <= bytes.length) {
    const triple = (bytes[i] << 16) | (bytes[i + 1] << 8) | bytes[i + 2];
    out +=
      B64_ALPHABET[(triple >> 18) & 0x3f] +
      B64_ALPHABET[(triple >> 12) & 0x3f] +
      B64_ALPHABET[(triple >> 6) & 0x3f] +
      B64_ALPHABET[triple & 0x3f];
    i += 3;
  }
  const rem = bytes.length - i;
  if (rem === 1) {
    const triple = bytes[i] << 16;
    out += B64_ALPHABET[(triple >> 18) & 0x3f] + B64_ALPHABET[(triple >> 12) & 0x3f] + '==';
  } else if (rem === 2) {
    const triple = (bytes[i] << 16) | (bytes[i + 1] << 8);
    out +=
      B64_ALPHABET[(triple >> 18) & 0x3f] +
      B64_ALPHABET[(triple >> 12) & 0x3f] +
      B64_ALPHABET[(triple >> 6) & 0x3f] +
      '=';
  }
  return out;
}

export function base64ToBytes(src: string): Uint8Array | null {
  if (src.length === 0) return new Uint8Array(0);
  if (src.length % 4 !== 0) return null;
  let pad = 0;
  if (src[src.length - 1] === '=') {
    pad++;
    if (src.length >= 2 && src[src.length - 2] === '=') pad++;
  }
  const outLen = (src.length / 4) * 3 - pad;
  const out = new Uint8Array(outLen);
  const groups = src.length / 4;
  let pos = 0;

  const lookup = (ch: string): number => {
    const code = ch.charCodeAt(0);
    return code < 128 ? B64_LUT[code] : -1;
  };

  for (let g = 0; g < groups; g++) {
    const base = g * 4;
    const isLast = g === groups - 1;
    const v0 = lookup(src[base]);
    const v1 = lookup(src[base + 1]);
    if (v0 < 0 || v1 < 0) return null;

    if (isLast && pad === 2) {
      if (src[base + 2] !== '=' || src[base + 3] !== '=') return null;
      if ((v1 & 0x0f) !== 0) return null;
      out[pos++] = (v0 << 2) | (v1 >> 4);
    } else if (isLast && pad === 1) {
      const v2 = lookup(src[base + 2]);
      if (v2 < 0 || src[base + 3] !== '=') return null;
      if ((v2 & 0x03) !== 0) return null;
      out[pos++] = (v0 << 2) | (v1 >> 4);
      out[pos++] = ((v1 & 0x0f) << 4) | (v2 >> 2);
    } else {
      const v2 = lookup(src[base + 2]);
      const v3 = lookup(src[base + 3]);
      if (v2 < 0 || v3 < 0) return null;
      out[pos++] = (v0 << 2) | (v1 >> 4);
      out[pos++] = ((v1 & 0x0f) << 4) | (v2 >> 2);
      out[pos++] = ((v2 & 0x03) << 6) | v3;
    }
  }
  return out;
}

export function bytesToHex(bytes: Uint8Array, grouped = true): string {
  const parts: string[] = [];
  for (let i = 0; i < bytes.length; i++) {
    parts.push(bytes[i].toString(16).toUpperCase().padStart(2, '0'));
  }
  return grouped ? parts.join(' ') : parts.join('');
}

export function hexToBytes(input: string): Uint8Array | null {
  const cleaned = input.replace(/[\s:\-,]+/g, '');
  if (cleaned.length === 0) return new Uint8Array(0);
  if (cleaned.length % 2 !== 0) return null;
  if (!/^[0-9a-fA-F]+$/.test(cleaned)) return null;
  const out = new Uint8Array(cleaned.length / 2);
  for (let i = 0; i < out.length; i++) {
    out[i] = parseInt(cleaned.slice(i * 2, i * 2 + 2), 16);
  }
  return out;
}

export function parseBitmapHex(src: string): bigint | null {
  if (!BITMAP_HEX_RE.test(src)) return null;
  return BigInt(src);
}

export function formatBitmapHex(val: bigint): string {
  return `0x${val.toString(16)}`;
}

export function parseInt64Decimal(src: string): bigint | null {
  if (!INT64_RE.test(src) || src === '-0') return null;
  const v = BigInt(src);
  if (v < INT64_MIN || v > INT64_MAX) return null;
  return v;
}

export function parseUint64Decimal(src: string): bigint | null {
  if (!UINT64_RE.test(src)) return null;
  const v = BigInt(src);
  if (v < UINT64_MIN || v > UINT64_MAX) return null;
  return v;
}

export function formatNumberWithPrecision(val: number, precision?: number): string {
  if (!Number.isFinite(val)) return String(val);
  if (precision === undefined) return String(val);
  const p = Math.max(0, Math.min(6, Math.floor(precision)));
  // Avoid classic binary rounding edge like (1.005).toFixed(2) -> "1.00".
  const factor = 10 ** p;
  const rounded = Math.round((val + Number.EPSILON * Math.sign(val || 1)) * factor) / factor;
  return rounded.toFixed(p);
}

export function cleanFloatNoise(val: number): number {
  if (!Number.isFinite(val)) return val;
  return Number(val.toPrecision(12));
}
