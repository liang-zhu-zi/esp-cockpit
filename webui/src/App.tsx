import { useCallback, useEffect, useMemo, useRef, useState } from 'preact/hooks';
import { InitFormView, InitWaitingView, LoginView } from './components/AuthViews';
import { ClusterView } from './components/ClusterView';
import { OperationBar, type TrackedOperation } from './components/OperationBar';
import { SecurityPanel } from './components/SecurityPanel';
import {
  detectLocale,
  resolveClusterLabel,
  resolveEndpointLabel,
  translate,
  type Locale,
} from './i18n';
import { RpcClient, WsClient } from './rpc';
import {
  clusterKey,
  type AuthSessionResult,
  type AuthStatusResult,
  type CapabilitiesResult,
  type ClusterSummary,
  type SubscriptionReportParams,
} from './types';

type ViewMode = 'loading' | 'init_wait' | 'init_form' | 'login' | 'ready';

const SUPPORTED_PROTOCOL_MAJOR = 1;

export function App() {
  const [locale, setLocale] = useState<Locale>(() => detectLocale());
  const [mode, setMode] = useState<ViewMode>('loading');
  const [authNotice, setAuthNotice] = useState<string | null>(null);
  const [caps, setCaps] = useState<CapabilitiesResult | null>(null);
  const [selectedView, setSelectedView] = useState<string>('');
  const [collapsedEndpoints, setCollapsedEndpoints] = useState<Record<string, boolean>>({});
  const [wsConnected, setWsConnected] = useState(false);
  const [wsReconnectTick, setWsReconnectTick] = useState(0);
  const [operations, setOperations] = useState<TrackedOperation[]>([]);

  const wsReportCbRef = useRef<((p: SubscriptionReportParams) => void) | null>(null);
  const wsTermCbRef = useRef<(() => void) | null>(null);
  const localeRef = useRef<Locale>(locale);
  localeRef.current = locale;
  const rpcRef = useRef<RpcClient | null>(null);
  const wsRef = useRef<WsClient | null>(null);

  useEffect(() => {
    document.documentElement.lang = locale;
  }, [locale]);

  if (!rpcRef.current) {
    rpcRef.current = new RpcClient();
  }
  const rpc = rpcRef.current;

  const t = (k: string) => translate(locale, k);

  const routeByAuthStatus = useCallback(
    async (notice?: string) => {
      wsRef.current?.disconnect();
      rpc.clearSession();
      setCaps(null);
      setWsConnected(false);
      setOperations([]);
      setSelectedView('');
      if (notice) {
        setAuthNotice(notice);
      }
      try {
        const st = await rpc.call<AuthStatusResult>('esp_cockpit.auth.status', undefined, {
          suppressUnauthorized: true,
        });
        if (!st.initialized) {
          setMode(st.initializationAvailable ? 'init_form' : 'init_wait');
        } else {
          setMode('login');
        }
      } catch {
        setMode('login');
      }
    },
    [rpc],
  );

  const refreshCapabilities = useCallback(async () => {
    const res = await rpc.call<CapabilitiesResult>('esp_cockpit.capabilities.get');
    setCaps(res);
    setSelectedView((prev) => {
      if (prev === '__security__') return prev;
      if (prev && res.clusters.some((c) => clusterKey(c.endpointId, c.clusterId) === prev)) return prev;
      return res.clusters[0]
        ? clusterKey(res.clusters[0].endpointId, res.clusters[0].clusterId)
        : '__security__';
    });
  }, [rpc]);

  useEffect(() => {
    rpc.setHandlers({
      onUnauthorized: () => {
        void routeByAuthStatus(translate(locale, 'auth.sessionExpired'));
      },
    });
  }, [locale, routeByAuthStatus, rpc]);

  if (!wsRef.current) {
    wsRef.current = new WsClient({
      onOpen: (isReconnect) => {
        setWsConnected(true);
        if (isReconnect) {
          setWsReconnectTick((n) => n + 1);
          void refreshCapabilities().catch(() => {});
        }
      },
      onClose: () => {
        setWsConnected(false);
      },
      onAuthRevoked: () => {
        void routeByAuthStatus(translate(localeRef.current, 'auth.sessionExpired'));
      },
      onReport: (p) => wsReportCbRef.current?.(p),
      onTerminated: () => wsTermCbRef.current?.(),
    });
  }
  const ws = wsRef.current;

  const enterAuthenticated = useCallback(
    async (csrfToken: string) => {
      rpc.setCsrfToken(csrfToken);
      setAuthNotice(null);
      await refreshCapabilities();
      setMode('ready');
      ws.connect();
    },
    [refreshCapabilities, rpc, ws],
  );

  useEffect(() => {
    let cancelled = false;
    (async () => {
      try {
        const sess = await rpc.call<AuthSessionResult>('esp_cockpit.auth.session.get', undefined, {
          suppressUnauthorized: true,
        });
        if (cancelled) return;
        if (sess.authenticated && sess.csrfToken) {
          await enterAuthenticated(sess.csrfToken);
        } else {
          await routeByAuthStatus();
        }
      } catch {
        if (!cancelled) {
          await routeByAuthStatus();
        }
      }
    })();
    return () => {
      cancelled = true;
      ws.disconnect();
    };
  }, []);

  const handleLogout = async () => {
    try {
      await rpc.call('esp_cockpit.auth.logout');
    } catch {
      // Clear local state regardless of transport errors.
    }
    await routeByAuthStatus();
  };

  const methodSet = useMemo(() => new Set(caps?.methods ?? []), [caps]);
  const capSet = useMemo(() => new Set(caps?.capabilities ?? []), [caps]);
  const hasSecurityView =
    methodSet.has('esp_cockpit.auth.password.change') ||
    capSet.has('esp_cockpit.cert_management') ||
    capSet.has('esp_cockpit.security_audit');
  const readOnlyDiag =
    caps !== null && caps.protocolVersion.major !== SUPPORTED_PROTOCOL_MAJOR;
  const activeCluster =
    caps?.clusters.find((c) => clusterKey(c.endpointId, c.clusterId) === selectedView) ?? null;

  const endpointGroups = useMemo(() => {
    const groups: { endpointId: string; endpointLabel?: string; clusters: ClusterSummary[] }[] = [];
    const byId = new Map<string, { endpointId: string; endpointLabel?: string; clusters: ClusterSummary[] }>();
    for (const c of caps?.clusters ?? []) {
      let g = byId.get(c.endpointId);
      if (!g) {
        g = { endpointId: c.endpointId, endpointLabel: c.endpointLabel, clusters: [] };
        byId.set(c.endpointId, g);
        groups.push(g);
      } else if (!g.endpointLabel && c.endpointLabel) {
        g.endpointLabel = c.endpointLabel;
      }
      g.clusters.push(c);
    }
    return groups;
  }, [caps]);

  const bindWsEvents = useCallback(
    (
      onReport: ((p: SubscriptionReportParams) => void) | null,
      onTerminated: (() => void) | null,
    ) => {
      wsReportCbRef.current = onReport;
      wsTermCbRef.current = onTerminated;
    },
    [],
  );

  const handleOpAccepted = useCallback((op: TrackedOperation) => {
    setOperations((prev) => [op, ...prev]);
  }, []);

  const handleOpUpdate = useCallback((op: TrackedOperation) => {
    setOperations((prev) => prev.map((x) => (x.operationId === op.operationId ? op : x)));
  }, []);

  const handleOpDismiss = useCallback((operationId: string) => {
    setOperations((prev) => prev.filter((x) => x.operationId !== operationId));
  }, []);

  return (
    <div class="shell">
      <header class="topbar">
        <div class="brand">
          <svg
            class="brand-icon"
            viewBox="0 0 24 24"
            width="24"
            height="24"
            fill="none"
            stroke="currentColor"
            stroke-width="2"
            aria-hidden="true"
          >
            <rect x="4" y="4" width="16" height="16" rx="3" />
            <circle cx="12" cy="12" r="3" />
          </svg>
          <div>
            <h1 class="brand-title">{t('app.title')}</h1>
            <p class="brand-sub">{t('app.subtitle')}</p>
          </div>
        </div>
        {mode === 'ready' && (
          <div class="topbar-actions">
            <span class={`badge ${wsConnected ? 'badge-live' : 'badge-muted'}`}>
              {wsConnected ? 'WSS' : 'HTTP'}
            </span>
            <button type="button" class="btn btn-sm" onClick={() => void handleLogout()}>
              {t('app.logout')}
            </button>
          </div>
        )}
      </header>

      <main class="content">
        {mode === 'loading' && (
          <section class="card auth-card" aria-busy="true">
            <p>{t('app.loading')}</p>
          </section>
        )}

        {mode === 'init_wait' && (
          <InitWaitingView
            locale={locale}
            notice={authNotice}
            onRefresh={() => void routeByAuthStatus()}
          />
        )}

        {mode === 'init_form' && (
          <InitFormView
            locale={locale}
            rpc={rpc}
            notice={authNotice}
            onAuthenticated={(tok) => void enterAuthenticated(tok)}
            onInitUnavailable={(msg) => void routeByAuthStatus(msg)}
          />
        )}

        {mode === 'login' && (
          <LoginView
            locale={locale}
            rpc={rpc}
            notice={authNotice}
            onAuthenticated={(tok) => void enterAuthenticated(tok)}
            onInitUnavailable={(msg) => void routeByAuthStatus(msg)}
          />
        )}

        {mode === 'ready' && caps && (
          <>
            {readOnlyDiag && (
              <div class="alert alert-error" role="alert">
                <strong>{t('diag.title')}:</strong> {t('diag.desc')} (UI v{SUPPORTED_PROTOCOL_MAJOR}.x / device v{caps.protocolVersion.major}.{caps.protocolVersion.minor})
              </div>
            )}

            <div class="layout">
              <nav class="sidebar card" aria-label={t('nav.clusters')}>
                <h2 class="nav-heading">{t('nav.clusters')}</h2>
                {endpointGroups.length === 0 ? (
                  <p class="small muted">{t('nav.noClusters')}</p>
                ) : (
                  <div class="stack-xs">
                    {endpointGroups.map((g) => {
                      const isCollapsed = Boolean(collapsedEndpoints[g.endpointId]);
                      const epTitle = resolveEndpointLabel(locale, g.endpointId, g.endpointLabel);
                      return (
                        <div key={g.endpointId} class="nav-group">
                          <button
                            type="button"
                            class="nav-group-toggle"
                            aria-expanded={!isCollapsed}
                            onClick={() =>
                              setCollapsedEndpoints((prev) => ({
                                ...prev,
                                [g.endpointId]: !prev[g.endpointId],
                              }))
                            }
                          >
                            <span>
                              <span aria-hidden="true">{isCollapsed ? '▸' : '▾'}</span> {epTitle}
                            </span>
                            {epTitle !== g.endpointId && (
                              <span class="mono muted small">{g.endpointId}</span>
                            )}
                          </button>
                          {!isCollapsed && (
                            <ul class="nav-list nav-sublist">
                              {g.clusters.map((c) => {
                                const key = clusterKey(c.endpointId, c.clusterId);
                                const clTitle = resolveClusterLabel(locale, c.endpointId, c.clusterId, c.clusterLabel);
                                return (
                                  <li key={key}>
                                    <button
                                      type="button"
                                      class={`nav-item ${selectedView === key ? 'active' : ''}`}
                                      aria-current={selectedView === key ? 'page' : undefined}
                                      onClick={() => setSelectedView(key)}
                                    >
                                      <span>{clTitle}</span>
                                      {clTitle !== c.clusterId && (
                                        <span class="mono muted small nav-id">{c.clusterId}</span>
                                      )}
                                    </button>
                                  </li>
                                );
                              })}
                            </ul>
                          )}
                        </div>
                      );
                    })}
                  </div>
                )}
                {hasSecurityView && (
                  <>
                    <h2 class="nav-heading">{t('nav.security')}</h2>
                    <ul class="nav-list">
                      <li>
                        <button
                          type="button"
                          class={`nav-item ${selectedView === '__security__' ? 'active' : ''}`}
                          aria-current={selectedView === '__security__' ? 'page' : undefined}
                          onClick={() => setSelectedView('__security__')}
                        >
                          {t('nav.security')}
                        </button>
                      </li>
                    </ul>
                  </>
                )}
              </nav>

              <div class="workspace">
                {selectedView === '__security__' && hasSecurityView ? (
                  <SecurityPanel
                    locale={locale}
                    rpc={rpc}
                    methods={methodSet}
                    capabilities={capSet}
                    maxSchemaPageItems={caps.limits.maxSchemaPageItems}
                    readOnlyDiag={readOnlyDiag}
                    onPasswordChanged={() => void routeByAuthStatus(t('sec.passwordChanged'))}
                  />
                ) : activeCluster ? (
                  <ClusterView
                    locale={locale}
                    rpc={rpc}
                    ws={ws}
                    wsConnected={wsConnected}
                    wsReconnectTick={wsReconnectTick}
                    cluster={activeCluster}
                    limits={caps.limits}
                    operations={operations}
                    readOnlyDiag={readOnlyDiag}
                    onCapabilitiesRefresh={refreshCapabilities}
                    onOperationAccepted={handleOpAccepted}
                    onBindWsEvents={bindWsEvents}
                  />
                ) : null}
              </div>
            </div>

            <OperationBar
              locale={locale}
              rpc={rpc}
              operations={operations}
              onUpdate={handleOpUpdate}
              onDismiss={handleOpDismiss}
            />
          </>
        )}
      </main>

      <footer class="footer">
        <span class="muted small">
          {caps ? `Protocol v${caps.protocolVersion.major}.${caps.protocolVersion.minor}` : 'Offline UI'}
        </span>
        <label for="app-lang-select" class="lang-switch small">
          <span>{t('app.lang')}:</span>
          <select
            id="app-lang-select"
            value={locale}
            onChange={(e) => setLocale((e.target as HTMLSelectElement).value as Locale)}
          >
            <option value="en">English</option>
            <option value="zh">简体中文</option>
          </select>
        </label>
      </footer>
    </div>
  );
}
