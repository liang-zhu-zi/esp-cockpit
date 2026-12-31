import { useEffect, useRef, useState } from 'preact/hooks';
import { translate, type Locale } from '../i18n';
import { RpcClient, RpcClientError } from '../rpc';
import type {
  AuditEntry,
  AuditListResult,
  CertImportResult,
  CertInfoResult,
  CsrResult,
} from '../types';
import { parseBigIntSafe, validatePasswordPolicy } from '../validation';

interface SecurityPanelProps {
  locale: Locale;
  rpc: RpcClient;
  methods: Set<string>;
  capabilities: Set<string>;
  maxSchemaPageItems: number;
  readOnlyDiag: boolean;
  onPasswordChanged: () => void;
}

function formatUnix(secStr: string): string {
  const n = Number(secStr);
  if (!Number.isFinite(n) || n <= 0) return secStr;
  return new Date(n * 1000).toISOString();
}

export function SecurityPanel({
  locale,
  rpc,
  methods,
  capabilities,
  maxSchemaPageItems,
  readOnlyDiag,
  onPasswordChanged,
}: SecurityPanelProps) {
  const t = (k: string) => translate(locale, k);
  const canPwChange = methods.has('esp_cockpit.auth.password.change');
  const canCert =
    capabilities.has('esp_cockpit.cert_management') || methods.has('esp_cockpit.cert.info.get');
  const canAudit =
    capabilities.has('esp_cockpit.security_audit') || methods.has('esp_cockpit.audit.list');

  // Password change state
  const [curPw, setCurPw] = useState('');
  const [newPw, setNewPw] = useState('');
  const [confPw, setConfPw] = useState('');
  const [pwBusy, setPwBusy] = useState(false);
  const [pwMsg, setPwMsg] = useState<{ kind: 'ok' | 'error'; text: string } | null>(null);

  // Cert state
  const [certInfo, setCertInfo] = useState<CertInfoResult | null>(null);
  const [csrPem, setCsrPem] = useState('');
  const [importPem, setImportPem] = useState('');
  const [certBusy, setCertBusy] = useState(false);
  const [certMsg, setCertMsg] = useState<{ kind: 'ok' | 'error' | 'warn'; text: string } | null>(null);

  // Audit state
  const [auditEntries, setAuditEntries] = useState<AuditEntry[]>([]);
  const [auditDropped, setAuditDropped] = useState('0');
  const [auditBusy, setAuditBusy] = useState(false);
  const [auditErr, setAuditErr] = useState<string | null>(null);
  const mountedRef = useRef(true);

  useEffect(() => {
    mountedRef.current = true;
    return () => {
      mountedRef.current = false;
    };
  }, []);

  const loadCertInfo = async () => {
    if (!canCert) return;
    try {
      const info = await rpc.call<CertInfoResult>('esp_cockpit.cert.info.get');
      if (!mountedRef.current) return;
      setCertInfo(info);
    } catch (err) {
      if (!mountedRef.current) return;
      if (err instanceof RpcClientError) {
        setCertMsg({ kind: 'error', text: err.message });
      }
    }
  };

  const loadAudit = async () => {
    if (!canAudit) return;
    setAuditBusy(true);
    setAuditErr(null);
    try {
      const limit = Math.max(1, Math.min(20, maxSchemaPageItems));
      const bySeq = new Map<string, AuditEntry>();
      let cursor: string | null = null;
      let dropped = '0';

      // Device returns ascending recordSeq pages; fetch all pages (bounded) and sort newest-first.
      for (let page = 0; page < 64; page++) {
        const params: Record<string, unknown> = { limit };
        if (cursor !== null) params.startSeq = cursor;
        const res = await rpc.call<AuditListResult>('esp_cockpit.audit.list', params);
        if (!mountedRef.current) return;
        dropped = res.droppedCount;
        for (const item of res.items) {
          bySeq.set(item.recordSeq, item);
        }
        if (!res.nextStartSeq || res.nextStartSeq === cursor || res.items.length === 0) {
          break;
        }
        cursor = res.nextStartSeq;
      }

      const sorted = Array.from(bySeq.values()).sort((a, b) => {
        const sa = parseBigIntSafe(a.recordSeq) ?? 0n;
        const sb = parseBigIntSafe(b.recordSeq) ?? 0n;
        if (sa === sb) return 0;
        return sa < sb ? 1 : -1;
      });
      if (!mountedRef.current) return;
      setAuditDropped(dropped);
      setAuditEntries(sorted);
    } catch (err) {
      if (!mountedRef.current) return;
      setAuditErr(err instanceof Error ? err.message : 'Failed to load audit log');
    } finally {
      if (mountedRef.current) setAuditBusy(false);
    }
  };

  useEffect(() => {
    void loadCertInfo();
    void loadAudit();
  }, [canCert, canAudit]);

  const handlePwSubmit = async (ev: Event) => {
    ev.preventDefault();
    setPwMsg(null);
    if (newPw.length === 0 || newPw !== confPw) {
      setPwMsg({ kind: 'error', text: t('auth.passwordMismatch') });
      return;
    }
    const policy = validatePasswordPolicy(newPw);
    if (policy === 'ascii') {
      setPwMsg({ kind: 'error', text: t('auth.passwordPolicyAscii') });
      return;
    }
    if (policy === 'length') {
      setPwMsg({ kind: 'error', text: t('auth.passwordPolicyLength') });
      return;
    }
    setPwBusy(true);
    try {
      await rpc.call('esp_cockpit.auth.password.change', {
        currentPassword: curPw,
        newPassword: newPw,
      });
      setCurPw('');
      setNewPw('');
      setConfPw('');
      setPwMsg({ kind: 'ok', text: t('sec.passwordChanged') });
      onPasswordChanged();
    } catch (err) {
      if (err instanceof RpcClientError) {
        if (err.httpStatus === 429 || err.code === -32007) {
          setPwMsg({ kind: 'error', text: t('auth.rateLimited') });
        } else if (err.code === -32001) {
          setPwMsg({ kind: 'error', text: t('auth.invalidCredentials') });
        } else if (err.code === -32602) {
          setPwMsg({ kind: 'error', text: t('auth.weakPassword') });
        } else if (err.isTimeout) {
          setPwMsg({ kind: 'error', text: t('auth.timeout') });
        } else {
          setPwMsg({ kind: 'error', text: err.message });
        }
      } else {
        setPwMsg({ kind: 'error', text: t('auth.networkError') });
      }
    } finally {
      setPwBusy(false);
    }
  };

  const handleGenCsr = async () => {
    setCertBusy(true);
    setCertMsg(null);
    try {
      const res = await rpc.call<CsrResult>('esp_cockpit.cert.csr.generate');
      setCsrPem(res.csrPem);
      await loadCertInfo();
    } catch (err) {
      setCertMsg({
        kind: 'error',
        text: err instanceof Error ? err.message : t('auth.networkError'),
      });
    } finally {
      setCertBusy(false);
    }
  };

  const handleDownloadCsr = () => {
    if (!csrPem) return;
    const blob = new Blob([csrPem], { type: 'application/pkcs10' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = 'device.csr.pem';
    a.click();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
  };

  const handleCopyCsr = async () => {
    if (!csrPem || !navigator.clipboard) {
      setCertMsg({ kind: 'error', text: t('sec.copyFailed') });
      return;
    }
    try {
      await navigator.clipboard.writeText(csrPem);
      setCertMsg({ kind: 'ok', text: t('app.copied') });
    } catch {
      setCertMsg({ kind: 'error', text: t('sec.copyFailed') });
    }
  };

  const handleImportCert = async (ev: Event) => {
    ev.preventDefault();
    setCertBusy(true);
    setCertMsg(null);
    try {
      await rpc.call<CertImportResult>('esp_cockpit.cert.import', {
        certPem: importPem.trim(),
      });
      setImportPem('');
      setCsrPem('');
      setCertMsg({ kind: 'warn', text: t('sec.importReloading') });
      // Device reloads HTTPS listener briefly while keeping RAM session intact.
      for (let attempt = 0; attempt < 10; attempt++) {
        await new Promise((r) => setTimeout(r, 500));
        if (!mountedRef.current) return;
        try {
          const info = await rpc.call<CertInfoResult>('esp_cockpit.cert.info.get');
          if (!mountedRef.current) return;
          setCertInfo(info);
          setCertMsg({ kind: 'ok', text: t('sec.importOk') });
          return;
        } catch (pollErr) {
          if (!mountedRef.current) return;
          if (pollErr instanceof RpcClientError && pollErr.httpStatus === 401) {
            return;
          }
        }
      }
      if (!mountedRef.current) return;
      setCertMsg({ kind: 'warn', text: t('sec.importPollTimeout') });
    } catch (err) {
      if (!mountedRef.current) return;
      setCertMsg({
        kind: 'error',
        text: err instanceof Error ? err.message : t('sec.importError'),
      });
    } finally {
      setCertBusy(false);
    }
  };

  return (
    <div class="stack-lg">
      {canPwChange && (
        <section class="card" aria-labelledby="sec-pw-title">
          <h2 id="sec-pw-title">{t('sec.passwordTitle')}</h2>
          {pwMsg && (
            <div
              id="sec-pw-msg"
              class={`alert ${pwMsg.kind === 'ok' ? 'alert-ok' : 'alert-error'}`}
              role="alert"
            >
              {pwMsg.text}
            </div>
          )}
          <form onSubmit={handlePwSubmit} class="stack">
            <div class="field">
              <label for="sec-cur-pw">{t('auth.currentPassword')}</label>
              <input
                id="sec-cur-pw"
                type="password"
                autocomplete="current-password"
                required
                disabled={pwBusy || readOnlyDiag}
                value={curPw}
                aria-invalid={pwMsg?.kind === 'error' ? 'true' : undefined}
                aria-describedby={pwMsg?.kind === 'error' ? 'sec-pw-msg' : undefined}
                onInput={(e) => setCurPw((e.target as HTMLInputElement).value)}
              />
            </div>
            <div class="field">
              <label for="sec-new-pw">{t('auth.newPassword')}</label>
              <input
                id="sec-new-pw"
                type="password"
                autocomplete="new-password"
                required
                disabled={pwBusy || readOnlyDiag}
                value={newPw}
                aria-invalid={pwMsg?.kind === 'error' ? 'true' : undefined}
                aria-describedby={pwMsg?.kind === 'error' ? 'sec-new-pw-hint sec-pw-msg' : 'sec-new-pw-hint'}
                onInput={(e) => setNewPw((e.target as HTMLInputElement).value)}
              />
              <p class="small muted" id="sec-new-pw-hint">{t('auth.passwordPolicyHint')}</p>
            </div>
            <div class="field">
              <label for="sec-conf-pw">{t('auth.confirmPassword')}</label>
              <input
                id="sec-conf-pw"
                type="password"
                autocomplete="new-password"
                required
                disabled={pwBusy || readOnlyDiag}
                value={confPw}
                aria-invalid={pwMsg?.kind === 'error' ? 'true' : undefined}
                aria-describedby={pwMsg?.kind === 'error' ? 'sec-pw-msg' : undefined}
                onInput={(e) => setConfPw((e.target as HTMLInputElement).value)}
              />
            </div>
            <div class="actions">
              <button type="submit" class="btn btn-primary" disabled={pwBusy || readOnlyDiag}>
                {pwBusy ? t('sec.passwordBusy') : t('sec.passwordSubmit')}
              </button>
            </div>
          </form>
        </section>
      )}

      {canCert && (
        <section class="card" aria-labelledby="sec-cert-title">
          <h2 id="sec-cert-title">{t('sec.certTitle')}</h2>
          {certMsg && (
            <div
              class={`alert ${
                certMsg.kind === 'ok'
                  ? 'alert-ok'
                  : certMsg.kind === 'warn'
                    ? 'alert-warn'
                    : 'alert-error'
              }`}
              role="status"
            >
              {certMsg.text}
            </div>
          )}
          {certInfo && (
            <div class="stack">
              <dl class="kv-grid">
                <dt>{t('sec.certSubject')}</dt>
                <dd class="mono">{certInfo.subjectCn}</dd>
                <dt>{t('sec.certSan')}</dt>
                <dd class="mono">{certInfo.sanDns}</dd>
                <dt>{t('sec.certValidFrom')}</dt>
                <dd class="mono">{formatUnix(certInfo.notBeforeUnix)}</dd>
                <dt>{t('sec.certValidTo')}</dt>
                <dd class="mono">{formatUnix(certInfo.notAfterUnix)}</dd>
              </dl>
              {!certInfo.timeTrusted && (
                <div class="alert alert-warn" role="status">{t('sec.certTimeUntrusted')}</div>
              )}
              {certInfo.isExpired && (
                <div class="alert alert-error" role="alert">{t('sec.certExpired')}</div>
              )}
              {certInfo.expiryWarning && !certInfo.isExpired && (
                <div class="alert alert-warn" role="status">{t('sec.certWarning')}</div>
              )}
              {certInfo.hasPendingCsr && (
                <div class="alert alert-info" role="status">{t('sec.certPendingCsr')}</div>
              )}
            </div>
          )}

          <div class="actions">
            <button
              type="button"
              class="btn"
              disabled={certBusy || readOnlyDiag}
              onClick={handleGenCsr}
            >
              {t('sec.genCsr')}
            </button>
            <button type="button" class="btn" disabled={certBusy} onClick={() => void loadCertInfo()}>
              {t('app.refresh')}
            </button>
          </div>

          {csrPem && (
            <div class="field">
              <label for="csr-output">CSR (PEM)</label>
              <textarea id="csr-output" class="mono" rows={6} readOnly value={csrPem} />
              <div class="actions">
                <button type="button" class="btn btn-sm" onClick={() => void handleCopyCsr()}>
                  {t('app.copy')}
                </button>
                <button type="button" class="btn btn-sm" onClick={handleDownloadCsr}>
                  {t('app.download')}
                </button>
              </div>
            </div>
          )}

          <form onSubmit={handleImportCert} class="stack">
            <div class="field">
              <label for="cert-import-pem">{t('sec.importCert')}</label>
              <textarea
                id="cert-import-pem"
                class="mono"
                rows={6}
                required
                disabled={certBusy || readOnlyDiag}
                value={importPem}
                onInput={(e) => setImportPem((e.target as HTMLTextAreaElement).value)}
              />
            </div>
            <div class="actions">
              <button type="submit" class="btn btn-primary" disabled={certBusy || readOnlyDiag}>
                {t('sec.importSubmit')}
              </button>
            </div>
          </form>
        </section>
      )}

      {canAudit && (
        <section class="card" aria-labelledby="sec-audit-title">
          <div class="section-head">
            <h2 id="sec-audit-title">{t('sec.auditTitle')}</h2>
            <button type="button" class="btn btn-sm" disabled={auditBusy} onClick={() => void loadAudit()}>
              {t('sec.auditRefresh')}
            </button>
          </div>
          {auditErr && <div class="alert alert-error" role="alert">{auditErr}</div>}
          {(parseBigIntSafe(auditDropped || '0') ?? 0n) > 0n && (
            <p class="muted">{t('sec.auditDropped')} {auditDropped}</p>
          )}
          {auditEntries.length === 0 ? (
            <p class="muted">{t('sec.auditEmpty')}</p>
          ) : (
            <div class="table-wrap">
              <table class="data-table">
                <thead>
                  <tr>
                    <th scope="col">{t('sec.auditSeq')}</th>
                    <th scope="col">{t('sec.auditEvent')}</th>
                    <th scope="col">{t('sec.auditActor')}</th>
                    <th scope="col">{t('sec.auditTime')}</th>
                    <th scope="col">{t('sec.auditCount')}</th>
                  </tr>
                </thead>
                <tbody>
                  {auditEntries.map((e) => (
                    <tr key={e.recordSeq}>
                      <td class="mono">{e.recordSeq}</td>
                      <td class="mono">{e.eventType}</td>
                      <td>{e.actor}</td>
                      <td class="mono">
                        {e.timeValid && e.utcTimestamp
                          ? formatUnix(e.utcTimestamp)
                          : `boot ${e.bootId} +${e.uptimeMs}ms`}
                      </td>
                      <td>{e.count}</td>
                    </tr>
                  ))}
                </tbody>
              </table>
            </div>
          )}
        </section>
      )}
    </div>
  );
}
