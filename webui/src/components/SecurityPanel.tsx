import { useEffect, useState } from 'preact/hooks';
import { translate, type Locale } from '../i18n';
import { RpcClient, RpcClientError } from '../rpc';
import type {
  AuditEntry,
  AuditListResult,
  CertImportResult,
  CertInfoResult,
  CsrResult,
} from '../types';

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
  const [auditNextSeq, setAuditNextSeq] = useState<string | null>(null);
  const [auditDropped, setAuditDropped] = useState('0');
  const [auditBusy, setAuditBusy] = useState(false);
  const [auditErr, setAuditErr] = useState<string | null>(null);

  const loadCertInfo = async () => {
    if (!canCert) return;
    try {
      const info = await rpc.call<CertInfoResult>('esp_cockpit.cert.info.get');
      setCertInfo(info);
    } catch (err) {
      if (err instanceof RpcClientError) {
        setCertMsg({ kind: 'error', text: err.message });
      }
    }
  };

  const loadAudit = async (startSeq?: string) => {
    if (!canAudit) return;
    setAuditBusy(true);
    setAuditErr(null);
    try {
      const limit = Math.max(1, Math.min(20, maxSchemaPageItems));
      const params: Record<string, unknown> = { limit };
      if (startSeq) params.startSeq = startSeq;
      const res = await rpc.call<AuditListResult>('esp_cockpit.audit.list', params);
      setAuditDropped(res.droppedCount);
      setAuditNextSeq(res.nextStartSeq);
      // Protocol returns ascending recordSeq; display newest-first locally.
      const sorted = [...res.items].reverse();
      if (startSeq) {
        setAuditEntries((prev) => [...prev, ...sorted]);
      } else {
        setAuditEntries(sorted);
      }
    } catch (err) {
      setAuditErr(err instanceof Error ? err.message : 'Failed to load audit log');
    } finally {
      setAuditBusy(false);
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
        if (err.code === -32001) {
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
    URL.revokeObjectURL(url);
  };

  const handleCopyCsr = async () => {
    if (!csrPem || !navigator.clipboard) return;
    await navigator.clipboard.writeText(csrPem);
    setCertMsg({ kind: 'ok', text: t('app.copied') });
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
        try {
          const info = await rpc.call<CertInfoResult>('esp_cockpit.cert.info.get');
          setCertInfo(info);
          setCertMsg({ kind: 'ok', text: t('sec.importOk') });
          return;
        } catch (pollErr) {
          if (pollErr instanceof RpcClientError && pollErr.httpStatus === 401) {
            return;
          }
        }
      }
      setCertMsg({ kind: 'ok', text: t('sec.importOk') });
    } catch (err) {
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
            <div class={`alert ${pwMsg.kind === 'ok' ? 'alert-ok' : 'alert-error'}`} role="alert">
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
                onInput={(e) => setNewPw((e.target as HTMLInputElement).value)}
              />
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
          {BigInt(auditDropped || '0') > 0n && (
            <p class="muted">{t('sec.auditDropped')} {auditDropped}</p>
          )}
          {auditEntries.length === 0 ? (
            <p class="muted">{t('sec.auditEmpty')}</p>
          ) : (
            <div class="table-wrap">
              <table class="data-table">
                <thead>
                  <tr>
                    <th>{t('sec.auditSeq')}</th>
                    <th>{t('sec.auditEvent')}</th>
                    <th>{t('sec.auditActor')}</th>
                    <th>{t('sec.auditTime')}</th>
                    <th>{t('sec.auditCount')}</th>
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
          {auditNextSeq && (
            <div class="actions">
              <button
                type="button"
                class="btn btn-sm"
                disabled={auditBusy}
                onClick={() => void loadAudit(auditNextSeq)}
              >
                {t('sec.auditLoadMore')}
              </button>
            </div>
          )}
        </section>
      )}
    </div>
  );
}
