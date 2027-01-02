import { useEffect, useRef, useState } from 'preact/hooks';
import {
  base64ToBytes,
  bytesToBase64,
  bytesToHex,
  cleanFloatNoise,
  formatBitmapHex,
  formatNumberWithPrecision,
  hexToBytes,
  parseBitmapHex,
  parseInt64Decimal,
  parseUint64Decimal,
} from '../codec';
import {
  resolveBitLabel,
  resolveEnumLabel,
  resolveFieldLabel,
  translate,
  type Locale,
} from '../i18n';
import type { JsonObject, JsonValue, ParamConstraints } from '../types';
import { utf8ByteLength } from '../validation';

export function initialValueForSchema(c: ParamConstraints): JsonValue {
  switch (c.type) {
    case 'boolean':
      return false;
    case 'integer':
      return typeof c.minimum === 'number' ? c.minimum : 0;
    case 'number':
      return typeof c.minimum === 'number' ? c.minimum : 0;
    case 'int64':
      return typeof c.minimum === 'string' ? c.minimum : '0';
    case 'uint64':
      return typeof c.minimum === 'string' ? c.minimum : '0';
    case 'enum':
      return c.enumValues && c.enumValues.length > 0 ? c.enumValues[0] : '';
    case 'string':
      return '';
    case 'bitmap':
      return '0x0';
    case 'raw':
      return '';
    case 'struct': {
      const obj: JsonObject = {};
      for (const f of c.fields ?? []) {
        if (f.id && f.required) {
          obj[f.id] = f.default !== undefined ? f.default : initialValueForSchema(f);
        }
      }
      return obj;
    }
    case 'array': {
      const count = c.minItems ?? 0;
      const arr: JsonValue[] = [];
      for (let i = 0; i < count; i++) {
        arr.push(c.element ? initialValueForSchema(c.element) : null);
      }
      return arr;
    }
    default:
      return null;
  }
}

export function canUseIntSlider(c: ParamConstraints): boolean {
  if (
    c.type !== 'integer' ||
    typeof c.minimum !== 'number' ||
    typeof c.maximum !== 'number' ||
    c.maximum <= c.minimum
  ) {
    return false;
  }
  const step = typeof c.step === 'number' && c.step > 0 ? c.step : 1;
  const span = c.maximum - c.minimum;
  return span % step === 0 && span / step <= 1000;
}

export function canUseNumberSlider(c: ParamConstraints): boolean {
  if (
    c.type !== 'number' ||
    typeof c.minimum !== 'number' ||
    typeof c.maximum !== 'number' ||
    typeof c.step !== 'number' ||
    c.step <= 0 ||
    c.maximum <= c.minimum
  ) {
    return false;
  }
  return (c.maximum - c.minimum) / c.step <= 1000;
}

export function canUseBigIntSlider(c: ParamConstraints): boolean {
  if (
    (c.type !== 'int64' && c.type !== 'uint64') ||
    typeof c.minimum !== 'string' ||
    typeof c.maximum !== 'string' ||
    typeof c.step !== 'string'
  ) {
    return false;
  }
  const parse = c.type === 'int64' ? parseInt64Decimal : parseUint64Decimal;
  const mn = parse(c.minimum);
  const mx = parse(c.maximum);
  const st = parse(c.step);
  if (mn === null || mx === null || st === null || st <= 0n || mx <= mn) return false;
  return (mx - mn) % st === 0n && (mx - mn) / st <= 1000n;
}

export function usesGroupLabel(c: ParamConstraints): boolean {
  return (
    c.type === 'bitmap' ||
    c.type === 'struct' ||
    c.type === 'array' ||
    (c.type === 'enum' && Boolean(c.enumValues && c.enumValues.length <= 5))
  );
}

export function formatReadOnlyValue(
  locale: Locale,
  endpointId: string,
  clusterId: string,
  itemId: string,
  c: ParamConstraints,
  val: JsonValue | undefined,
): string {
  if (val === undefined) return '';
  if (val === null) return 'null';
  switch (c.type) {
    case 'boolean':
      return val ? translate(locale, 'value.on') : translate(locale, 'value.off');
    case 'number': {
      const n =
        typeof val === 'number'
          ? val
          : typeof val === 'string' && val.trim() !== ''
            ? Number(val)
            : NaN;
      return Number.isFinite(n)
        ? `${formatNumberWithPrecision(n, c.precision)}${c.unit ? ` ${c.unit}` : ''}`
        : String(val);
    }
    case 'enum': {
      const s = String(val);
      const idx = c.enumValues?.indexOf(s) ?? -1;
      return resolveEnumLabel(locale, endpointId, clusterId, itemId, s, idx >= 0 ? c.enumLabels?.[idx] : undefined);
    }
    case 'bitmap': {
      const bm = typeof val === 'string' ? parseBitmapHex(val) : null;
      if (bm === null) return String(val);
      if (bm === 0n) return translate(locale, 'value.noneMask');
      const active = (c.bits ?? [])
        .filter((b) => (bm & (1n << BigInt(b.bit))) !== 0n)
        .map((b) => resolveBitLabel(locale, endpointId, clusterId, itemId, b.id, b.label));
      return `${active.join(', ')} (${formatBitmapHex(bm)})`;
    }
    case 'raw': {
      if (typeof val !== 'string') return String(val);
      const bytes = base64ToBytes(val);
      if (!bytes) return val;
      return `${bytesToHex(bytes)} (${bytes.length} ${translate(locale, 'value.bytes')})`;
    }
    case 'struct':
    case 'array':
      return JSON.stringify(val);
    default:
      return `${String(val)}${c.unit ? ` ${c.unit}` : ''}`;
  }
}

interface ReadOnlyViewProps {
  locale: Locale;
  endpointId: string;
  clusterId: string;
  itemId: string;
  schema: ParamConstraints;
  value: JsonValue | undefined;
}

interface ConflictValueViewProps extends ReadOnlyViewProps {
  otherValue: JsonValue | undefined;
}

export function valuesEqualForSchema(
  schema: ParamConstraints,
  a: JsonValue | undefined,
  b: JsonValue | undefined,
): boolean {
  if (a === b) return true;
  if (a === undefined || b === undefined) return false;
  if (a === null || b === null) return false;
  if (schema.type === 'integer' || schema.type === 'number') {
    const na = typeof a === 'number' ? a : typeof a === 'string' && a.trim() !== '' ? Number(a) : NaN;
    const nb = typeof b === 'number' ? b : typeof b === 'string' && b.trim() !== '' ? Number(b) : NaN;
    if (Number.isFinite(na) && Number.isFinite(nb)) {
      return na === nb;
    }
    return String(a) === String(b);
  }
  if (schema.type === 'struct') {
    if (typeof a !== 'object' || Array.isArray(a) || typeof b !== 'object' || Array.isArray(b)) {
      return false;
    }
    const oa = a as JsonObject;
    const ob = b as JsonObject;
    for (const f of schema.fields ?? []) {
      const fid = f.id ?? '';
      const hasA = fid in oa && oa[fid] !== undefined;
      const hasB = fid in ob && ob[fid] !== undefined;
      if (hasA !== hasB) return false;
      if (hasA && !valuesEqualForSchema(f, oa[fid], ob[fid])) return false;
    }
    return true;
  }
  if (schema.type === 'array' && schema.element) {
    if (!Array.isArray(a) || !Array.isArray(b) || a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) {
      if (!valuesEqualForSchema(schema.element, a[i], b[i])) return false;
    }
    return true;
  }
  return JSON.stringify(a) === JSON.stringify(b);
}

export function ConflictValueView({
  locale,
  endpointId,
  clusterId,
  itemId,
  schema,
  value,
  otherValue,
}: ConflictValueViewProps) {
  if (schema.type === 'raw') {
    const same = valuesEqualForSchema(schema, value, otherValue);
    const bytes = typeof value === 'string' ? base64ToBytes(value) : null;
    if (!bytes) {
      return <span class={`mono ${same ? '' : 'diff-changed'}`}>{String(value ?? '')}</span>;
    }
    return (
      <div class={same ? '' : 'diff-changed'}>
        <span class="mono small raw-preview">
          {bytes.length === 0 ? translate(locale, 'value.emptyRaw') : bytesToHex(bytes)}
        </span>{' '}
        <span class="small muted">({bytes.length} {translate(locale, 'value.bytes')})</span>
      </div>
    );
  }

  if (schema.type === 'struct') {
    const obj = value && typeof value === 'object' && !Array.isArray(value) ? (value as JsonObject) : {};
    const otherObj =
      otherValue && typeof otherValue === 'object' && !Array.isArray(otherValue)
        ? (otherValue as JsonObject)
        : {};
    const fields = schema.fields ?? [];
    return (
      <dl class="kv-list">
        {fields.map((f) => {
          const fid = f.id ?? '';
          const fv = obj[fid];
          const ov = otherObj[fid];
          const diff = !valuesEqualForSchema(f, fv, ov);
          return (
            <div key={fid} class={diff ? 'kv-pair diff-changed' : 'kv-pair'}>
              <dt class={diff ? 'diff-changed' : undefined}>
                {resolveFieldLabel(locale, endpointId, clusterId, itemId, fid, f.label)}
              </dt>
              <dd class={diff ? 'diff-changed' : undefined}>
                {fid in obj
                  ? formatReadOnlyValue(locale, endpointId, clusterId, `${itemId}.${fid}`, f, fv)
                  : translate(locale, 'cluster.omitted')}
              </dd>
            </div>
          );
        })}
      </dl>
    );
  }

  if (schema.type === 'array' && schema.element) {
    const arr = Array.isArray(value) ? value : [];
    const otherArr = Array.isArray(otherValue) ? otherValue : [];
    const len = Math.max(arr.length, otherArr.length);
    if (len === 0) {
      return <span class="muted">{translate(locale, 'value.emptyList')}</span>;
    }
    const elSchema = schema.element;
    return (
      <ol class="array-ro-list">
        {Array.from({ length: len }, (_, idx) => {
          const has = idx < arr.length;
          const hasOther = idx < otherArr.length;
          const diff = has !== hasOther || !valuesEqualForSchema(elSchema, arr[idx], otherArr[idx]);
          return (
            <li key={idx} class={diff ? 'diff-changed' : undefined}>
              {has
                ? formatReadOnlyValue(locale, endpointId, clusterId, itemId, elSchema, arr[idx])
                : '—'}
            </li>
          );
        })}
      </ol>
    );
  }

  return <span>{formatReadOnlyValue(locale, endpointId, clusterId, itemId, schema, value)}</span>;
}

export function ReadOnlyValueView({
  locale,
  endpointId,
  clusterId,
  itemId,
  schema,
  value,
}: ReadOnlyViewProps) {
  const t = (k: string) => translate(locale, k);
  const [expanded, setExpanded] = useState(false);
  const [copied, setCopied] = useState(false);

  if (value === undefined || value === null) {
    return <span class="mono muted">null</span>;
  }

  if (schema.type === 'boolean') {
    return (
      <span class={`badge ${value ? 'badge-live' : 'badge-muted'}`}>
        {value ? t('value.on') : t('value.off')}
      </span>
    );
  }

  if (schema.type === 'bitmap') {
    const bm = typeof value === 'string' ? parseBitmapHex(value) : null;
    if (bm === null) return <span class="mono">{String(value)}</span>;
    const active = (schema.bits ?? []).filter((b) => (bm & (1n << BigInt(b.bit))) !== 0n);
    return (
      <div class="badge-list">
        {active.length === 0 ? (
          <span class="badge badge-muted">{t('value.noneMask')}</span>
        ) : (
          active.map((b) => (
            <span key={b.id} class="badge badge-warn">
              {resolveBitLabel(locale, endpointId, clusterId, itemId, b.id, b.label)}
            </span>
          ))
        )}
        <span class="mono muted small">{formatBitmapHex(bm)}</span>
      </div>
    );
  }

  if (schema.type === 'raw') {
    const bytes = typeof value === 'string' ? base64ToBytes(value) : null;
    if (!bytes) return <span class="mono">{String(value)}</span>;
    const isLong = bytes.length > 64;
    const shown = isLong && !expanded ? bytes.slice(0, 32) : bytes;
    const download = () => {
      const blob = new Blob([bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength) as ArrayBuffer], {
        type: 'application/octet-stream',
      });
      const url = URL.createObjectURL(blob);
      const a = document.createElement('a');
      a.href = url;
      a.download = `${itemId}.bin`;
      a.click();
      setTimeout(() => URL.revokeObjectURL(url), 1000);
    };
    const copyHex = async () => {
      if (!navigator.clipboard?.writeText) return;
      try {
        await navigator.clipboard.writeText(bytesToHex(bytes));
        setCopied(true);
        setTimeout(() => setCopied(false), 1500);
      } catch {
        // Ignore clipboard errors in restricted environments.
      }
    };
    return (
      <div class="stack-xs">
        <div class="status-group">
          <span class="badge badge-muted">
            {bytes.length} {t('value.bytes')}
          </span>
          {bytes.length > 0 && (
            <>
              <button type="button" class="btn btn-sm" onClick={() => void copyHex()}>
                {copied ? t('app.copied') : t('app.copy')}
              </button>
              <button type="button" class="btn btn-sm" onClick={download}>
                {t('app.download')} .bin
              </button>
            </>
          )}
          {isLong && (
            <button type="button" class="btn btn-sm" onClick={() => setExpanded((e) => !e)}>
              {expanded ? t('value.collapse') : t('value.expandAll')}
            </button>
          )}
        </div>
        <span class="mono small raw-preview">
          {bytes.length === 0 ? t('value.emptyRaw') : bytesToHex(shown)}
          {isLong && !expanded ? ' …' : ''}
        </span>
      </div>
    );
  }

  if (schema.type === 'struct' && typeof value === 'object' && !Array.isArray(value)) {
    const obj = value as JsonObject;
    return (
      <dl class="kv-grid struct-ro">
        {(schema.fields ?? []).map((f) => {
          const fid = f.id ?? '';
          const flbl = resolveFieldLabel(locale, endpointId, clusterId, itemId, fid, f.label);
          return (
            <div key={fid} class="kv-pair">
              <dt>{flbl}</dt>
              <dd>
                {!(fid in obj) ? (
                  <span class="muted small">{t('cluster.omitted')}</span>
                ) : (
                  <ReadOnlyValueView
                    locale={locale}
                    endpointId={endpointId}
                    clusterId={clusterId}
                    itemId={`${itemId}.${fid}`}
                    schema={f}
                    value={obj[fid]}
                  />
                )}
              </dd>
            </div>
          );
        })}
      </dl>
    );
  }

  if (schema.type === 'array' && Array.isArray(value) && schema.element) {
    if (value.length === 0) {
      return <span class="muted small">{t('value.emptyList')}</span>;
    }
    if (schema.element.type === 'struct') {
      const fields = schema.element.fields ?? [];
      return (
        <div class="table-wrap">
          <table class="data-table">
            <thead>
              <tr>
                <th scope="col">#</th>
                {fields.map((f) => (
                  <th key={f.id} scope="col">
                    {resolveFieldLabel(locale, endpointId, clusterId, itemId, f.id ?? '', f.label)}
                    {f.unit ? ` (${f.unit})` : ''}
                  </th>
                ))}
              </tr>
            </thead>
            <tbody>
              {value.map((row, idx) => {
                const robj = (row && typeof row === 'object' && !Array.isArray(row)) ? (row as JsonObject) : {};
                return (
                  <tr key={idx}>
                    <td class="mono muted">{idx + 1}</td>
                    {fields.map((f) => {
                      const fid = f.id ?? '';
                      return (
                        <td key={fid}>
                          <ReadOnlyValueView
                            locale={locale}
                            endpointId={endpointId}
                            clusterId={clusterId}
                            itemId={`${itemId}.${fid}`}
                            schema={f}
                            value={fid in robj ? robj[fid] : undefined}
                          />
                        </td>
                      );
                    })}
                  </tr>
                );
              })}
            </tbody>
          </table>
        </div>
      );
    }
    return (
      <ol class="array-ro-list">
        {value.map((el, idx) => (
          <li key={idx}>
            <ReadOnlyValueView
              locale={locale}
              endpointId={endpointId}
              clusterId={clusterId}
              itemId={itemId}
              schema={schema.element!}
              value={el}
            />
          </li>
        ))}
      </ol>
    );
  }

  return (
    <span class="mono">
      {formatReadOnlyValue(locale, endpointId, clusterId, itemId, schema, value)}
    </span>
  );
}

interface EditableControlProps {
  locale: Locale;
  endpointId: string;
  clusterId: string;
  itemId: string;
  label: string;
  inputId: string;
  labelId: string;
  errId?: string;
  hasError?: boolean;
  schema: ParamConstraints;
  value: JsonValue;
  maxStringBytes: number;
  maxRawBytes: number;
  onChange: (next: JsonValue) => void;
}

export function EditableValueControl({
  locale,
  endpointId,
  clusterId,
  itemId,
  label,
  inputId,
  labelId,
  errId,
  hasError,
  schema,
  value,
  maxStringBytes,
  maxRawBytes,
  onChange,
}: EditableControlProps) {
  const t = (k: string) => translate(locale, k);
  const [rawMode, setRawMode] = useState<'hex' | 'base64'>('hex');
  const [rawText, setRawText] = useState<string>(() => {
    if (schema.type !== 'raw' || typeof value !== 'string') return '';
    const bytes = base64ToBytes(value);
    return bytes ? bytesToHex(bytes) : '';
  });
  const [rawErr, setRawErr] = useState<string | null>(null);
  const lastRawEmittedRef = useRef<string | undefined>(typeof value === 'string' ? value : undefined);

  useEffect(() => {
    if (schema.type !== 'raw') return;
    if (typeof value === 'string' && value !== lastRawEmittedRef.current) {
      lastRawEmittedRef.current = value;
      setRawErr(null);
      const bytes = base64ToBytes(value);
      setRawText(bytes ? (rawMode === 'hex' ? bytesToHex(bytes) : bytesToBase64(bytes)) : '');
    }
  }, [schema.type, value, rawMode]);

  const invalid = hasError ? 'true' : undefined;
  const describedBy = hasError && errId ? errId : undefined;

  if (schema.type === 'boolean') {
    return (
      <input
        id={inputId}
        type="checkbox"
        role="switch"
        checked={Boolean(value)}
        aria-invalid={invalid}
        aria-describedby={describedBy}
        onChange={(e) => onChange((e.target as HTMLInputElement).checked)}
      />
    );
  }

  if (schema.type === 'integer') {
    const step = typeof schema.step === 'number' && schema.step > 0 ? schema.step : 1;
    const min = typeof schema.minimum === 'number' ? schema.minimum : undefined;
    const max = typeof schema.maximum === 'number' ? schema.maximum : undefined;
    if (canUseIntSlider(schema)) {
      return (
        <div class="range-pair">
          <input
            type="range"
            min={min}
            max={max}
            step={step}
            aria-label={label}
            value={String(value ?? min ?? 0)}
            onInput={(e) => onChange((e.target as HTMLInputElement).value)}
          />
          <input
            id={inputId}
            type="number"
            step={step}
            min={min}
            max={max}
            value={String(value ?? '')}
            aria-invalid={invalid}
            aria-describedby={describedBy}
            onInput={(e) => onChange((e.target as HTMLInputElement).value)}
          />
        </div>
      );
    }
    return (
      <input
        id={inputId}
        type="number"
        step={step}
        min={min}
        max={max}
        value={String(value ?? '')}
        aria-invalid={invalid}
        aria-describedby={describedBy}
        onInput={(e) => onChange((e.target as HTMLInputElement).value)}
      />
    );
  }

  if (schema.type === 'number') {
    const step = typeof schema.step === 'number' && schema.step > 0 ? schema.step : undefined;
    const min = typeof schema.minimum === 'number' ? schema.minimum : undefined;
    const max = typeof schema.maximum === 'number' ? schema.maximum : undefined;
    if (canUseNumberSlider(schema)) {
      return (
        <div class="range-pair">
          <input
            type="range"
            min={min}
            max={max}
            step={step}
            aria-label={label}
            value={String(value ?? min ?? 0)}
            onInput={(e) => {
              const n = Number((e.target as HTMLInputElement).value);
              onChange(String(cleanFloatNoise(n)));
            }}
          />
          <input
            id={inputId}
            type="number"
            step={step ?? 'any'}
            min={min}
            max={max}
            value={String(value ?? '')}
            aria-invalid={invalid}
            aria-describedby={describedBy}
            onInput={(e) => onChange((e.target as HTMLInputElement).value)}
          />
        </div>
      );
    }
    return (
      <input
        id={inputId}
        type="number"
        step={step ?? 'any'}
        min={min}
        max={max}
        value={String(value ?? '')}
        aria-invalid={invalid}
        aria-describedby={describedBy}
        onInput={(e) => onChange((e.target as HTMLInputElement).value)}
      />
    );
  }

  if (schema.type === 'int64' || schema.type === 'uint64') {
    const parse = schema.type === 'int64' ? parseInt64Decimal : parseUint64Decimal;
    const hardMin = schema.type === 'int64' ? -9223372036854775808n : 0n;
    const hardMax = schema.type === 'int64' ? 9223372036854775807n : 18446744073709551615n;
    const minB = typeof schema.minimum === 'string' ? parse(schema.minimum) : null;
    const maxB = typeof schema.maximum === 'string' ? parse(schema.maximum) : null;
    const loB = minB !== null && minB > hardMin ? minB : hardMin;
    const hiB = maxB !== null && maxB < hardMax ? maxB : hardMax;
    const stepB = typeof schema.step === 'string' ? (parse(schema.step) ?? 1n) : 1n;
    const curB = parse(String(value ?? '0').trim());

    const adjust = (delta: bigint) => {
      let next = (curB ?? loB) + delta;
      if (next < loB) next = loB;
      if (next > hiB) next = hiB;
      onChange(next.toString());
    };

    const showSlider = canUseBigIntSlider(schema) && minB !== null && maxB !== null;
    const stepsCount = showSlider ? Number((maxB! - minB!) / stepB) : 0;
    const sliderIdx = showSlider && curB !== null ? Number((curB - minB!) / stepB) : 0;

    return (
      <div class="stack-xs">
        <div class="bigint-row">
          <button
            type="button"
            class="btn btn-sm"
            aria-label={`${t('value.decrement')} ${label}`}
            onClick={() => adjust(-stepB)}
          >
            −
          </button>
          <input
            id={inputId}
            type="text"
            inputmode="numeric"
            class="mono"
            value={String(value ?? '')}
            aria-invalid={invalid}
            aria-describedby={describedBy}
            onInput={(e) => onChange((e.target as HTMLInputElement).value)}
          />
          <button
            type="button"
            class="btn btn-sm"
            aria-label={`${t('value.increment')} ${label}`}
            onClick={() => adjust(stepB)}
          >
            +
          </button>
        </div>
        {showSlider && (
          <input
            type="range"
            min={0}
            max={stepsCount}
            step={1}
            aria-label={label}
            value={String(Math.max(0, Math.min(stepsCount, sliderIdx)))}
            onInput={(e) => {
              const idx = BigInt(Number((e.target as HTMLInputElement).value));
              onChange((minB! + idx * stepB).toString());
            }}
          />
        )}
      </div>
    );
  }

  if (schema.type === 'enum' && schema.enumValues) {
    if (schema.enumValues.length <= 5) {
      return (
        <div
          role="radiogroup"
          aria-labelledby={labelId}
          aria-invalid={invalid}
          aria-describedby={describedBy}
          class="radio-group"
        >
          {schema.enumValues.map((ev, idx) => (
            <label key={ev} class="radio-opt">
              <input
                type="radio"
                name={inputId}
                value={ev}
                checked={value === ev}
                onChange={() => onChange(ev)}
              />
              <span>
                {resolveEnumLabel(locale, endpointId, clusterId, itemId, ev, schema.enumLabels?.[idx])}
              </span>
            </label>
          ))}
        </div>
      );
    }
    return (
      <select
        id={inputId}
        value={String(value ?? '')}
        aria-invalid={invalid}
        aria-describedby={describedBy}
        onChange={(e) => onChange((e.target as HTMLSelectElement).value)}
      >
        {schema.enumValues.map((ev, idx) => (
          <option key={ev} value={ev}>
            {resolveEnumLabel(locale, endpointId, clusterId, itemId, ev, schema.enumLabels?.[idx])}
          </option>
        ))}
      </select>
    );
  }

  if (schema.type === 'string') {
    const limit = schema.maxBytes ?? maxStringBytes;
    const strVal = String(value ?? '');
    return (
      <div class="stack-xs">
        {limit > 128 ? (
          <textarea
            id={inputId}
            rows={3}
            value={strVal}
            aria-invalid={invalid}
            aria-describedby={describedBy}
            onInput={(e) => onChange((e.target as HTMLTextAreaElement).value)}
          />
        ) : (
          <input
            id={inputId}
            type="text"
            value={strVal}
            aria-invalid={invalid}
            aria-describedby={describedBy}
            onInput={(e) => onChange((e.target as HTMLInputElement).value)}
          />
        )}
        <span class="small muted">
          {utf8ByteLength(strVal)} / {limit} {t('cluster.utf8Bytes')}
        </span>
      </div>
    );
  }

  if (schema.type === 'bitmap') {
    const cur = typeof value === 'string' ? (parseBitmapHex(value) ?? 0n) : 0n;
    return (
      <fieldset class="group-fieldset" aria-describedby={describedBy}>
        <legend class="small muted">{label} ({formatBitmapHex(cur)})</legend>
        <div class="checkbox-grid">
          {(schema.bits ?? []).map((b) => {
            const bitMask = 1n << BigInt(b.bit);
            const checked = (cur & bitMask) !== 0n;
            return (
              <label key={b.id} class="inline-check">
                <input
                  type="checkbox"
                  checked={checked}
                  onChange={(e) => {
                    const next = (e.target as HTMLInputElement).checked
                      ? (cur | bitMask)
                      : (cur & ~bitMask);
                    onChange(formatBitmapHex(next));
                  }}
                />
                <span>
                  {resolveBitLabel(locale, endpointId, clusterId, itemId, b.id, b.label)}
                  <span class="mono muted small"> (b{b.bit})</span>
                </span>
              </label>
            );
          })}
        </div>
      </fieldset>
    );
  }

  if (schema.type === 'raw') {
    const limit = schema.maxBytes ?? maxRawBytes;
    const currentBytes = typeof value === 'string' ? base64ToBytes(value) : null;
    const byteCount = currentBytes?.length ?? 0;
    const rawErrId = `${inputId}-raw-err`;
    const combinedDescribedBy = [describedBy, rawErr ? rawErrId : undefined]
      .filter(Boolean)
      .join(' ') || undefined;
    const switchMode = (nextMode: 'hex' | 'base64') => {
      setRawMode(nextMode);
      if (currentBytes) {
        setRawErr(null);
        setRawText(nextMode === 'hex' ? bytesToHex(currentBytes) : bytesToBase64(currentBytes));
      } else {
        const parsed = nextMode === 'hex' ? hexToBytes(rawText) : base64ToBytes(rawText.trim());
        setRawErr(parsed ? null : t(nextMode === 'hex' ? 'value.invalidHex' : 'value.invalidBase64'));
      }
    };
    const handleText = (txt: string) => {
      setRawText(txt);
      if (rawMode === 'hex') {
        const parsed = hexToBytes(txt);
        if (!parsed) {
          setRawErr(t('value.invalidHex'));
          lastRawEmittedRef.current = '!';
          onChange('!'); // sentinel rejected by validateRawInput
        } else {
          setRawErr(null);
          const b64 = bytesToBase64(parsed);
          lastRawEmittedRef.current = b64;
          onChange(b64);
        }
      } else {
        const trimmed = txt.trim();
        const parsed = base64ToBytes(trimmed);
        if (!parsed) {
          setRawErr(t('value.invalidBase64'));
          lastRawEmittedRef.current = trimmed;
          onChange(trimmed);
        } else {
          setRawErr(null);
          lastRawEmittedRef.current = trimmed;
          onChange(trimmed);
        }
      }
    };
    const handleFile = async (e: Event) => {
      const input = e.target as HTMLInputElement;
      const file = input.files?.[0];
      if (!file) return;
      try {
        if (file.size > limit) {
          setRawErr(t('value.fileTooLarge'));
          return;
        }
        const buf = new Uint8Array(await file.arrayBuffer());
        setRawErr(null);
        const b64 = bytesToBase64(buf);
        setRawText(rawMode === 'hex' ? bytesToHex(buf) : b64);
        lastRawEmittedRef.current = b64;
        onChange(b64);
      } finally {
        input.value = '';
      }
    };
    const exportBin = () => {
      if (!currentBytes || currentBytes.length === 0) return;
      const blob = new Blob(
        [currentBytes.buffer.slice(currentBytes.byteOffset, currentBytes.byteOffset + currentBytes.byteLength) as ArrayBuffer],
        { type: 'application/octet-stream' },
      );
      const url = URL.createObjectURL(blob);
      const a = document.createElement('a');
      a.href = url;
      a.download = `${itemId}.bin`;
      a.click();
      setTimeout(() => URL.revokeObjectURL(url), 1000);
    };
    return (
      <div class="stack-xs">
        <div class="status-group">
          <button
            type="button"
            class={`btn btn-sm ${rawMode === 'hex' ? 'btn-primary' : ''}`}
            aria-pressed={rawMode === 'hex'}
            onClick={() => switchMode('hex')}
          >
            {t('value.hexMode')}
          </button>
          <button
            type="button"
            class={`btn btn-sm ${rawMode === 'base64' ? 'btn-primary' : ''}`}
            aria-pressed={rawMode === 'base64'}
            onClick={() => switchMode('base64')}
          >
            {t('value.base64Mode')}
          </button>
          <label class="btn btn-sm file-btn">
            <span>{t('value.loadFile')}</span>
            <input type="file" class="sr-only" onChange={(e) => void handleFile(e)} />
          </label>
          {currentBytes && currentBytes.length > 0 && (
            <button type="button" class="btn btn-sm" onClick={exportBin}>
              {t('value.exportBin')}
            </button>
          )}
        </div>
        <textarea
          id={inputId}
          rows={3}
          class="mono"
          value={rawText}
          aria-invalid={invalid || (rawErr ? 'true' : undefined)}
          aria-describedby={combinedDescribedBy}
          onInput={(e) => handleText((e.target as HTMLTextAreaElement).value)}
        />
        <span class="small muted">
          {byteCount} / {limit} {t('value.bytes')}
        </span>
        {rawErr && <p id={rawErrId} class="small text-error" role="alert">{rawErr}</p>}
      </div>
    );
  }

  if (schema.type === 'struct') {
    const obj: JsonObject =
      value && typeof value === 'object' && !Array.isArray(value) ? (value as JsonObject) : {};
    const fields = schema.fields ?? [];
    return (
      <fieldset class="group-fieldset stack" aria-describedby={describedBy}>
        <legend class="small muted">{label}</legend>
        {fields.map((f) => {
          const fid = f.id ?? '';
          const flbl = resolveFieldLabel(locale, endpointId, clusterId, itemId, fid, f.label);
          const fId = `${inputId}-${fid}`;
          const fLblId = `${fId}-lbl`;
          const present = f.required || fid in obj;
          const fval = present ? (obj[fid] !== undefined ? obj[fid] : initialValueForSchema(f)) : null;
          const setField = (nv: JsonValue | undefined) => {
            const nextObj: JsonObject = { ...obj };
            if (nv === undefined) {
              delete nextObj[fid];
            } else {
              nextObj[fid] = nv;
            }
            onChange(nextObj);
          };
          return (
            <div key={fid} class="field">
              <div class="attr-head">
                {present && fval !== null && !usesGroupLabel(f) ? (
                  <label for={fId}>
                    {flbl}
                    {f.unit ? <span class="muted"> ({f.unit})</span> : null}
                  </label>
                ) : (
                  <span id={fLblId} class="attr-label">
                    {flbl}
                    {f.unit ? <span class="muted"> ({f.unit})</span> : null}
                  </span>
                )}
                {!f.required && (
                  <label class="inline-check">
                    <input
                      type="checkbox"
                      checked={present}
                      onChange={(e) => {
                        setField((e.target as HTMLInputElement).checked ? initialValueForSchema(f) : undefined);
                      }}
                    />
                    <span class="small">{t('cluster.includeParam')}</span>
                  </label>
                )}
              </div>
              {!present ? (
                <span class="small muted">{t('cluster.omitted')}</span>
              ) : (
                <div class="control-wrap">
                  {fval !== null && (
                    <EditableValueControl
                      locale={locale}
                      endpointId={endpointId}
                      clusterId={clusterId}
                      itemId={`${itemId}.${fid}`}
                      label={flbl}
                      inputId={fId}
                      labelId={fLblId}
                      schema={f}
                      value={fval}
                      maxStringBytes={maxStringBytes}
                      maxRawBytes={maxRawBytes}
                      onChange={(nv) => setField(nv)}
                    />
                  )}
                  {f.nullable && (
                    <label class="inline-check">
                      <input
                        type="checkbox"
                        checked={fval === null}
                        onChange={(e) => {
                          setField((e.target as HTMLInputElement).checked ? null : initialValueForSchema(f));
                        }}
                      />
                      <span class="small">{t('cluster.setNull')}</span>
                    </label>
                  )}
                </div>
              )}
            </div>
          );
        })}
      </fieldset>
    );
  }

  if (schema.type === 'array' && schema.element) {
    const arr = Array.isArray(value) ? value : [];
    const minI = schema.minItems ?? 0;
    const maxI = schema.maxItems ?? 32;
    const fixedLen = minI === maxI;
    const elSchema = schema.element;
    const updateAt = (idx: number, nv: JsonValue) => {
      const next = [...arr];
      next[idx] = nv;
      onChange(next);
    };
    const move = (idx: number, dir: -1 | 1) => {
      const target = idx + dir;
      if (target < 0 || target >= arr.length) return;
      const next = [...arr];
      const tmp = next[idx];
      next[idx] = next[target];
      next[target] = tmp;
      onChange(next);
    };
    const removeAt = (idx: number) => {
      const next = arr.filter((_, i) => i !== idx);
      onChange(next);
    };
    const addItem = () => {
      if (arr.length >= maxI) return;
      onChange([...arr, initialValueForSchema(elSchema)]);
    };
    return (
      <fieldset class="group-fieldset stack" aria-describedby={describedBy}>
        <legend class="small muted">
          {label} ({arr.length} / {maxI})
        </legend>
        {arr.length === 0 && <p class="small muted">{t('value.emptyList')}</p>}
        {arr.map((el, idx) => {
          const elId = `${inputId}-${idx}`;
          const elLblId = `${elId}-lbl`;
          return (
            <div key={idx} class="array-edit-item stack-xs">
              <div class="attr-head">
                {el !== null && !usesGroupLabel(elSchema) ? (
                  <label for={elId} id={elLblId} class="small muted mono">
                    #{idx + 1}
                  </label>
                ) : (
                  <span id={elLblId} class="small muted mono">
                    #{idx + 1}
                  </span>
                )}
                {!fixedLen && (
                  <div class="actions">
                    <button
                      type="button"
                      class="btn btn-sm"
                      disabled={idx === 0}
                      aria-label={`${t('value.moveUp')} ${idx + 1}`}
                      onClick={() => move(idx, -1)}
                    >
                      ↑
                    </button>
                    <button
                      type="button"
                      class="btn btn-sm"
                      disabled={idx === arr.length - 1}
                      aria-label={`${t('value.moveDown')} ${idx + 1}`}
                      onClick={() => move(idx, 1)}
                    >
                      ↓
                    </button>
                    <button
                      type="button"
                      class="btn btn-sm"
                      disabled={arr.length <= minI}
                      aria-label={`${t('value.removeItem')} ${idx + 1}`}
                      onClick={() => removeAt(idx)}
                    >
                      ×
                    </button>
                  </div>
                )}
              </div>
              {el !== null && (
                <EditableValueControl
                  locale={locale}
                  endpointId={endpointId}
                  clusterId={clusterId}
                  itemId={itemId}
                  label={`${label} #${idx + 1}`}
                  inputId={elId}
                  labelId={elLblId}
                  schema={elSchema}
                  value={el}
                  maxStringBytes={maxStringBytes}
                  maxRawBytes={maxRawBytes}
                  onChange={(nv) => updateAt(idx, nv)}
                />
              )}
              {elSchema.nullable && (
                <label class="inline-check">
                  <input
                    type="checkbox"
                    checked={el === null}
                    onChange={(e) => {
                      updateAt(idx, (e.target as HTMLInputElement).checked ? null : initialValueForSchema(elSchema));
                    }}
                  />
                  <span class="small">{t('cluster.setNull')}</span>
                </label>
              )}
            </div>
          );
        })}
        {!fixedLen && (
          <div>
            <button
              type="button"
              class="btn btn-sm"
              disabled={arr.length >= maxI}
              onClick={addItem}
            >
              + {t('value.addItem')} ({arr.length} / {maxI})
            </button>
          </div>
        )}
      </fieldset>
    );
  }

  return null;
}
