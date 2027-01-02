import { useEffect, useRef } from 'preact/hooks';
import { translate, type Locale } from '../i18n';
import { RpcClient, RpcClientError } from '../rpc';
import type { OperationResult } from '../types';

export interface TrackedOperation {
  operationId: string;
  label: string;
  state: 'queued' | 'running' | 'succeeded' | 'failed' | 'lost';
  progress: { completed: number; total: number } | null;
  resultText?: string;
  errorText?: string;
}

interface OperationBarProps {
  locale: Locale;
  rpc: RpcClient;
  operations: TrackedOperation[];
  onUpdate: (op: TrackedOperation) => void;
  onDismiss: (operationId: string) => void;
}

export function OperationBar({ locale, rpc, operations, onUpdate, onDismiss }: OperationBarProps) {
  const t = (k: string) => translate(locale, k);
  const opsRef = useRef(operations);
  opsRef.current = operations;
  const localeRef = useRef(locale);
  localeRef.current = locale;
  const hasActive = operations.some((o) => o.state === 'queued' || o.state === 'running');

  useEffect(() => {
    if (!hasActive) return;
    let cancelled = false;
    let timer: ReturnType<typeof setTimeout> | null = null;

    const pollOnce = async () => {
      for (const op of opsRef.current) {
        if (cancelled) return;
        if (op.state !== 'queued' && op.state !== 'running') continue;
        try {
          const res = await rpc.call<OperationResult>('esp_cockpit.operation.get', {
            operationId: op.operationId,
          });
          if (cancelled) return;
          if (res.state === 'succeeded') {
            onUpdate({
              ...op,
              state: 'succeeded',
              progress: res.progress,
              resultText:
                res.result === null
                  ? translate(localeRef.current, 'cluster.voidResult')
                  : typeof res.result === 'object'
                    ? JSON.stringify(res.result)
                    : String(res.result),
            });
          } else if (res.state === 'failed') {
            onUpdate({
              ...op,
              state: 'failed',
              progress: res.progress,
              errorText: res.error?.message ?? translate(localeRef.current, 'ops.failedDefault'),
            });
          } else {
            onUpdate({
              ...op,
              state: res.state,
              progress: res.progress,
            });
          }
        } catch (err) {
          if (cancelled) return;
          if (err instanceof RpcClientError && err.code === -32004) {
            onUpdate({
              ...op,
              state: 'lost',
              errorText: translate(localeRef.current, 'ops.lostOnReboot'),
            });
          }
        }
      }
      if (!cancelled) {
        timer = setTimeout(() => {
          void pollOnce();
        }, 1000);
      }
    };

    timer = setTimeout(() => {
      void pollOnce();
    }, 1000);

    return () => {
      cancelled = true;
      if (timer !== null) {
        clearTimeout(timer);
      }
    };
  }, [hasActive, rpc]);

  if (operations.length === 0) return null;

  return (
    <section class="ops-bar card" aria-live="polite" aria-label={t('ops.title')}>
      <h3 class="ops-title">{t('ops.title')}</h3>
      <ul class="ops-list">
        {operations.map((op) => (
          <li key={op.operationId} class="ops-item">
            <div class="ops-meta">
              <strong>{op.label}</strong>
              <span class="mono muted">#{op.operationId}</span>
              <span class={`badge badge-${op.state}`}>
                {op.state === 'lost' ? t('ops.failed') : t(`ops.${op.state}`)}
              </span>
            </div>
            {(op.state === 'queued' || op.state === 'running') && (
              op.progress && op.progress.total > 0 ? (
                <div class="ops-meta">
                  <progress value={op.progress.completed} max={op.progress.total} aria-label={op.label} />
                  <span class="mono muted small">
                    {op.progress.completed}/{op.progress.total}
                  </span>
                </div>
              ) : (
                <span class="spinner" aria-hidden="true" />
              )
            )}
            {op.resultText && <span class="ops-detail">{op.resultText}</span>}
            {op.errorText && <span class="ops-detail text-error">{op.errorText}</span>}
            {(op.state === 'succeeded' || op.state === 'failed' || op.state === 'lost') && (
              <button type="button" class="btn btn-sm" onClick={() => onDismiss(op.operationId)}>
                {t('app.close')}
              </button>
            )}
          </li>
        ))}
      </ul>
    </section>
  );
}
