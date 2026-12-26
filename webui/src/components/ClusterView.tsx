import { useEffect, useRef, useState } from 'preact/hooks';
import {
  resolveEnumLabel,
  resolveSchemaLabel,
  translate,
  type Locale,
} from '../i18n';
import { RpcClient, RpcClientError, WsClient } from '../rpc';
import type {
  AttributeSchema,
  ClusterSummary,
  CommandSchema,
  InvokeResult,
  JsonPrimitive,
  LimitsConfig,
  ParamConstraints,
  ReadResult,
  SchemaItem,
  SchemaPageResult,
  SubscribeResult,
  SubscriptionReportParams,
  WriteItemRequest,
  WriteResult,
} from '../types';
import {
  chunkItems,
  isClusterSchemaValid,
  isNewerSequence,
  utf8ByteLength,
  validateRawInput,
} from '../validation';
import type { TrackedOperation } from './OperationBar';

interface AttrState {
  deviceValue: JsonPrimitive;
  deviceVersion: string;
  hasDeviceValue: boolean;
  lastSeq: string | null;
  draft: string | boolean | null;
  isDirty: boolean;
  bgHint: JsonPrimitive | undefined;
  latestRemoteValue?: JsonPrimitive;
  latestRemoteVersion?: string;
  fieldError: string | null;
  conflict: {
    isWriteOnly: boolean;
    remoteValue?: JsonPrimitive;
    remoteVersion: string;
  } | null;
}

interface CommandDraftState {
  included: Record<string, boolean>;
  values: Record<string, string | boolean | null>;
  busy: boolean;
  resultText: string | null;
  errorText: string | null;
  canRetry: boolean;
}

interface ClusterViewProps {
  locale: Locale;
  rpc: RpcClient;
  ws: WsClient;
  wsConnected: boolean;
  wsReconnectTick: number;
  cluster: ClusterSummary;
  limits: LimitsConfig;
  readOnlyDiag: boolean;
  onCapabilitiesRefresh: () => Promise<void>;
  onOperationAccepted: (op: TrackedOperation) => void;
  onBindWsEvents: (
    onReport: ((p: SubscriptionReportParams) => void) | null,
    onTerminated: (() => void) | null,
  ) => void;
}

const PERSISTENCE_STATES = new Set(['Applied', 'Pending', 'Persisted', 'Failed']);

function primitiveToDraft(val: JsonPrimitive, schema: ParamConstraints): string | boolean | null {
  if (val === null) return null;
  if (schema.type === 'boolean') return Boolean(val);
  return String(val);
}

function initialDraftForAttr(a: AttributeSchema): string | boolean | null {
  if (a.type === 'boolean') return false;
  if (a.type === 'enum' && a.enumValues && a.enumValues.length > 0) return a.enumValues[0];
  return '';
}

function canUseSlider(c: ParamConstraints): boolean {
  return (
    c.type === 'integer' &&
    c.minimum !== undefined &&
    c.maximum !== undefined &&
    c.maximum >= c.minimum &&
    c.maximum - c.minimum <= 1000
  );
}

function formatVal(val: JsonPrimitive | undefined): string {
  if (val === undefined) return '';
  if (val === null) return 'null';
  return String(val);
}

export function ClusterView({
  locale,
  rpc,
  ws,
  wsConnected,
  wsReconnectTick,
  cluster,
  limits,
  readOnlyDiag,
  onCapabilitiesRefresh,
  onOperationAccepted,
  onBindWsEvents,
}: ClusterViewProps) {
  const t = (k: string) => translate(locale, k);
  const [loading, setLoading] = useState(true);
  const [isolated, setIsolated] = useState(false);
  const [loadError, setLoadError] = useState<string | null>(null);
  const [items, setItems] = useState<SchemaItem[]>([]);
  const [attrs, setAttrs] = useState<Record<string, AttrState>>({});
  const [cmdDrafts, setCmdDrafts] = useState<Record<string, CommandDraftState>>({});
  const [saveBusy, setSaveBusy] = useState(false);
  const [saveNotice, setSaveNotice] = useState<{ kind: 'ok' | 'warn' | 'error'; text: string } | null>(null);
  const [subActive, setSubActive] = useState(false);
  const [subFault, setSubFault] = useState(false);
  const activeSubIdRef = useRef<string | null>(null);
  const schemaRef = useRef<AttributeSchema[]>([]);
  const loadGenRef = useRef(0);
  const subscribingRef = useRef(false);
  const lastHandledReconnectTickRef = useRef(wsReconnectTick);

  const attrSchemas = items.filter((i): i is AttributeSchema => i.kind === 'attribute');
  const cmdSchemas = items.filter(
    (i): i is CommandSchema => i.kind === 'command' || i.kind === 'method',
  );
  schemaRef.current = attrSchemas;

  const unsubscribeCurrent = async () => {
    const sid = activeSubIdRef.current;
    activeSubIdRef.current = null;
    setSubActive(false);
    if (sid && ws.isOpen()) {
      try {
        await ws.call('esp_cockpit.unsubscribe', { subscriptionId: sid });
      } catch {
        // Best-effort cleanup when navigating away.
      }
    }
  };

  const subscribeReadable = async (readableAttrs: AttributeSchema[], expectedGen: number) => {
    if (readableAttrs.length === 0 || !ws.isOpen() || subscribingRef.current) return;
    subscribingRef.current = true;
    const batch = readableAttrs.slice(0, limits.maxSubscriptionPaths);
    try {
      await unsubscribeCurrent();
      if (loadGenRef.current !== expectedGen || !ws.isOpen()) return;
      const res = await ws.call<SubscribeResult>('esp_cockpit.subscribe', {
        items: batch.map((a) => ({
          path: { clusterId: cluster.id, attributeId: a.id },
        })),
      });
      if (loadGenRef.current !== expectedGen) {
        if (ws.isOpen()) {
          void ws.call('esp_cockpit.unsubscribe', { subscriptionId: res.subscriptionId }).catch(() => {});
        }
        return;
      }
      activeSubIdRef.current = res.subscriptionId;
      setSubActive(true);
      setSubFault(false);
      setAttrs((prev) => {
        const next = { ...prev };
        for (const it of res.items) {
          if (it.status !== 'ok') continue;
          const aid = it.path.attributeId;
          const cur = next[aid];
          const ad = batch.find((a) => a.id === aid);
          if (!cur || !ad) continue;
          const seq = it.sequence ?? '0';
          if (cur.lastSeq !== null && !isNewerSequence(seq, cur.lastSeq)) continue;
          const val = it.value ?? null;
          const ver = it.version ?? cur.deviceVersion;
          next[aid] = {
            ...cur,
            // Preserve draft baseline version/value so background updates never bypass -32003 checks.
            deviceValue: cur.isDirty ? cur.deviceValue : val,
            deviceVersion: cur.isDirty ? cur.deviceVersion : ver,
            hasDeviceValue: true,
            lastSeq: seq,
            draft: cur.isDirty ? cur.draft : primitiveToDraft(val, ad),
            bgHint: cur.isDirty ? val : undefined,
            latestRemoteValue: cur.isDirty ? val : undefined,
            latestRemoteVersion: cur.isDirty ? ver : undefined,
          };
        }
        return next;
      });
    } catch (err) {
      if (loadGenRef.current === expectedGen) {
        setSubActive(false);
        if (err instanceof RpcClientError && (err.code === -32010 || err.code === -32005)) {
          setSubFault(true);
        }
      }
    } finally {
      subscribingRef.current = false;
    }
  };

  const loadSchemaAndBaseline = async () => {
    const myGen = ++loadGenRef.current;
    setLoading(true);
    setIsolated(false);
    setLoadError(null);
    setSaveNotice(null);
    setSubFault(false);
    await unsubscribeCurrent();
    if (loadGenRef.current !== myGen) return;

    let allItems: SchemaItem[] = [];
    let expectedVersion = cluster.schemaVersion;
    let retried = false;

    for (;;) {
      try {
        allItems = [];
        let cursor: string | null = null;
        do {
          const params: Record<string, unknown> = {
            clusterId: cluster.id,
            limit: Math.max(1, limits.maxSchemaPageItems),
          };
          if (cursor !== null) {
            params.cursor = cursor;
          }
          const page = await rpc.call<SchemaPageResult>('esp_cockpit.schema.list', params);
          if (loadGenRef.current !== myGen) return;
          if (cursor === null) {
            expectedVersion = page.schemaVersion;
          } else if (page.schemaVersion !== expectedVersion) {
            throw new RpcClientError('stale_cursor', { code: -32009 });
          }
          allItems.push(...page.items);
          cursor = page.nextCursor;
        } while (cursor !== null);
        break;
      } catch (err) {
        if (loadGenRef.current !== myGen) return;
        if (err instanceof RpcClientError && err.code === -32009 && !retried) {
          retried = true;
          await onCapabilitiesRefresh();
          if (loadGenRef.current !== myGen) return;
          continue;
        }
        setLoadError(err instanceof Error ? err.message : t('cluster.loadError'));
        setLoading(false);
        return;
      }
    }

    if (!isClusterSchemaValid(allItems)) {
      setIsolated(true);
      setItems([]);
      setLoading(false);
      return;
    }

    setItems(allItems);

    const aSchemas = allItems.filter((i): i is AttributeSchema => i.kind === 'attribute');
    const cSchemas = allItems.filter(
      (i): i is CommandSchema => i.kind === 'command' || i.kind === 'method',
    );

    const initAttrs: Record<string, AttrState> = {};
    for (const a of aSchemas) {
      initAttrs[a.id] = {
        deviceValue: null,
        deviceVersion: '',
        hasDeviceValue: false,
        lastSeq: null,
        draft: initialDraftForAttr(a),
        isDirty: false,
        bgHint: undefined,
        latestRemoteValue: undefined,
        latestRemoteVersion: undefined,
        fieldError: null,
        conflict: null,
      };
    }

    // Fetch baseline values (readable) and version tokens (write-only) once on cluster load.
    const batches = chunkItems(aSchemas, limits.maxMultiPathItems);
    for (const batch of batches) {
      try {
        const rd = await rpc.call<ReadResult>('esp_cockpit.read', {
          items: batch.map((a) => ({
            path: { clusterId: cluster.id, attributeId: a.id },
          })),
        });
        if (loadGenRef.current !== myGen) return;
        for (const it of rd.items) {
          if (it.status !== 'ok') continue;
          const aid = it.path.attributeId;
          const ad = aSchemas.find((a) => a.id === aid);
          if (!ad || !initAttrs[aid]) continue;
          const readable = ad.access.includes('read');
          initAttrs[aid].deviceVersion = it.version ?? '';
          if (readable && it.value !== undefined) {
            initAttrs[aid].deviceValue = it.value;
            initAttrs[aid].hasDeviceValue = true;
            initAttrs[aid].draft = primitiveToDraft(it.value, ad);
          }
        }
      } catch {
        if (loadGenRef.current !== myGen) return;
        // Leave baseline blank if initial read fails; save/refresh surfaces errors.
      }
    }
    setAttrs(initAttrs);

    const initCmds: Record<string, CommandDraftState> = {};
    for (const cmd of cSchemas) {
      const included: Record<string, boolean> = {};
      const values: Record<string, string | boolean | null> = {};
      for (const arg of cmd.arguments) {
        const aid = arg.id ?? '';
        included[aid] = Boolean(arg.required);
        values[aid] =
          arg.type === 'boolean'
            ? false
            : arg.type === 'enum' && arg.enumValues && arg.enumValues.length > 0
              ? arg.enumValues[0]
              : '';
      }
      initCmds[cmd.id] = {
        included,
        values,
        busy: false,
        resultText: null,
        errorText: null,
        canRetry: false,
      };
    }
    setCmdDrafts(initCmds);
    setLoading(false);
  };

  useEffect(() => {
    void loadSchemaAndBaseline();
    return () => {
      loadGenRef.current++;
      void unsubscribeCurrent();
    };
  }, [cluster.id]);

  // Single subscription owner: subscribe once after load completes and re-subscribe only on new reconnect ticks.
  useEffect(() => {
    const needsReconnect = wsReconnectTick !== lastHandledReconnectTickRef.current;
    if (
      wsConnected &&
      !loading &&
      !isolated &&
      !subFault &&
      (needsReconnect || activeSubIdRef.current === null)
    ) {
      lastHandledReconnectTickRef.current = wsReconnectTick;
      const readableAttrs = schemaRef.current.filter((a) => a.access.includes('read'));
      void subscribeReadable(readableAttrs, loadGenRef.current);
    }
  }, [wsReconnectTick, wsConnected, loading, isolated, subFault]);

  useEffect(() => {
    const onReport = (params: SubscriptionReportParams) => {
      if (activeSubIdRef.current && params.subscriptionId !== activeSubIdRef.current) {
        return;
      }
      setAttrs((prev) => {
        let changed = false;
        const next = { ...prev };
        for (const u of params.updates) {
          if (u.path.clusterId !== cluster.id) continue;
          const aid = u.path.attributeId;
          const cur = next[aid];
          const ad = schemaRef.current.find((a) => a.id === aid);
          if (!cur || !ad) continue;
          if (!isNewerSequence(u.sequence, cur.lastSeq)) continue;
          changed = true;
          next[aid] = {
            ...cur,
            // Preserve draft baseline version/value so background updates never bypass -32003 checks.
            deviceValue: cur.isDirty ? cur.deviceValue : u.value,
            deviceVersion: cur.isDirty ? cur.deviceVersion : u.version,
            hasDeviceValue: true,
            lastSeq: u.sequence,
            draft: cur.isDirty ? cur.draft : primitiveToDraft(u.value, ad),
            bgHint: cur.isDirty ? u.value : undefined,
            latestRemoteValue: cur.isDirty ? u.value : undefined,
            latestRemoteVersion: cur.isDirty ? u.version : undefined,
          };
        }
        return changed ? next : prev;
      });
    };
    const onTerminated = () => {
      activeSubIdRef.current = null;
      setSubActive(false);
      setSubFault(true);
    };
    onBindWsEvents(onReport, onTerminated);
    return () => onBindWsEvents(null, null);
  }, [cluster.id, onBindWsEvents]);

  const updateDraft = (attrId: string, draft: string | boolean | null) => {
    setAttrs((prev) => {
      const cur = prev[attrId];
      if (!cur) return prev;
      return {
        ...prev,
        [attrId]: {
          ...cur,
          draft,
          isDirty: true,
          fieldError: null,
        },
      };
    });
  };

  const dirtyAttrs = attrSchemas.filter((a) => a.access.includes('write') && attrs[a.id]?.isDirty);

  const handleSave = async () => {
    if (dirtyAttrs.length === 0 || readOnlyDiag) return;
    setSaveNotice(null);

    const validated: { attr: AttributeSchema; value: JsonPrimitive; version: string }[] = [];
    let hasLocalErr = false;
    const errPatch: Record<string, string | null> = {};

    for (const a of dirtyAttrs) {
      const st = attrs[a.id];
      const out = validateRawInput(a, st.draft, limits.maxStringBytes);
      if (!out.ok) {
        hasLocalErr = true;
        errPatch[a.id] = out.error ?? 'Invalid value';
      } else {
        errPatch[a.id] = null;
        validated.push({ attr: a, value: out.value as JsonPrimitive, version: st.deviceVersion });
      }
    }

    if (hasLocalErr) {
      setAttrs((prev) => {
        const next = { ...prev };
        for (const [k, msg] of Object.entries(errPatch)) {
          if (next[k]) next[k] = { ...next[k], fieldError: msg };
        }
        return next;
      });
      return;
    }

    setSaveBusy(true);
    let okCount = 0;
    let errCount = 0;
    let hasUnknownOutcome = false;
    const conflictIds: AttributeSchema[] = [];

    const batches = chunkItems(validated, limits.maxMultiPathItems);
    for (const batch of batches) {
      const reqItems: WriteItemRequest[] = batch.map((b) => ({
        path: { clusterId: cluster.id, attributeId: b.attr.id },
        value: b.value,
        expectedVersion: b.version,
      }));
      try {
        const res = await rpc.call<WriteResult>('esp_cockpit.write', { items: reqItems });
        const okUpdates: { entry: { attr: AttributeSchema; value: JsonPrimitive }; version?: string }[] = [];
        const errUpdates: { aid: string; message: string }[] = [];
        for (const it of res.items) {
          const aid = it.path.attributeId;
          const entry = batch.find((b) => b.attr.id === aid);
          if (!entry) continue;
          if (it.status === 'ok') {
            okCount++;
            okUpdates.push({ entry, version: it.version });
          } else {
            errCount++;
            if (it.error?.code === -32003) {
              conflictIds.push(entry.attr);
            }
            errUpdates.push({ aid, message: it.error?.message ?? 'Write failed' });
          }
        }
        setAttrs((prev) => {
          const next = { ...prev };
          for (const upd of okUpdates) {
            const aid = upd.entry.attr.id;
            const cur = next[aid];
            if (!cur) continue;
            next[aid] = {
              ...cur,
              deviceValue: upd.entry.value,
              deviceVersion: upd.version ?? cur.deviceVersion,
              hasDeviceValue: upd.entry.attr.access.includes('read'),
              isDirty: false,
              bgHint: undefined,
              latestRemoteValue: undefined,
              latestRemoteVersion: undefined,
              fieldError: null,
              conflict: null,
              draft: upd.entry.attr.access.includes('read') ? cur.draft : initialDraftForAttr(upd.entry.attr),
            };
          }
          for (const eu of errUpdates) {
            const cur = next[eu.aid];
            if (!cur) continue;
            next[eu.aid] = {
              ...cur,
              fieldError: eu.message,
            };
          }
          return next;
        });
      } catch (err) {
        errCount += batch.length;
        if (err instanceof RpcClientError && (err.isTimeout || err.isNetwork)) {
          hasUnknownOutcome = true;
        }
        setSaveNotice({
          kind: 'error',
          text:
            err instanceof RpcClientError && (err.isTimeout || err.isNetwork)
              ? t('cluster.unknownOutcome')
              : err instanceof Error
                ? err.message
                : 'Write failed',
        });
      }
    }

    // Fetch latest versions/values for any -32003 conflicts in bounded batches.
    if (conflictIds.length > 0) {
      const readBatches = chunkItems(conflictIds, limits.maxMultiPathItems);
      for (const rBatch of readBatches) {
        try {
          const rd = await rpc.call<ReadResult>('esp_cockpit.read', {
            items: rBatch.map((a) => ({
              path: { clusterId: cluster.id, attributeId: a.id },
            })),
          });
          setAttrs((prev) => {
            const next = { ...prev };
            for (const it of rd.items) {
              if (it.status !== 'ok') continue;
              const aid = it.path.attributeId;
              const ad = rBatch.find((a) => a.id === aid);
              const cur = next[aid];
              if (!ad || !cur) continue;
              const isWriteOnly = !ad.access.includes('read');
              next[aid] = {
                ...cur,
                conflict: {
                  isWriteOnly,
                  remoteValue: isWriteOnly ? undefined : it.value,
                  remoteVersion: it.version ?? cur.deviceVersion,
                },
              };
            }
            return next;
          });
        } catch {
          // Keep conflict error message visible if follow-up read fails.
        }
      }
    }

    setSaveBusy(false);
    if (hasUnknownOutcome) {
      setSaveNotice({
        kind: 'error',
        text: `${t('cluster.unknownOutcome')} (${okCount} ${t('cluster.savedOk')}, ${errCount} ${t('cluster.savedErr')}.)`,
      });
    } else if (okCount > 0 || errCount > 0) {
      setSaveNotice({
        kind: errCount === 0 ? 'ok' : okCount > 0 ? 'warn' : 'error',
        text: `${t('cluster.partialSuccess')} ${okCount} ${t('cluster.savedOk')}, ${errCount} ${t('cluster.savedErr')}.`,
      });
    }
  };

  const handleDiscardDrafts = () => {
    setSaveNotice(null);
    setAttrs((prev) => {
      const next = { ...prev };
      for (const a of attrSchemas) {
        const cur = next[a.id];
        if (!cur) continue;
        const nextVal = cur.latestRemoteValue !== undefined ? cur.latestRemoteValue : cur.deviceValue;
        const nextVer = cur.latestRemoteVersion !== undefined ? cur.latestRemoteVersion : cur.deviceVersion;
        next[a.id] = {
          ...cur,
          deviceValue: a.access.includes('read') ? nextVal : cur.deviceValue,
          deviceVersion: nextVer,
          draft: a.access.includes('read') ? primitiveToDraft(nextVal, a) : initialDraftForAttr(a),
          isDirty: false,
          bgHint: undefined,
          latestRemoteValue: undefined,
          latestRemoteVersion: undefined,
          fieldError: null,
          conflict: null,
        };
      }
      return next;
    });
  };

  const handleAcceptDeviceValue = (a: AttributeSchema) => {
    setAttrs((prev) => {
      const cur = prev[a.id];
      if (!cur || !cur.conflict) return prev;
      const rv = cur.conflict.isWriteOnly ? initialDraftForAttr(a) : (cur.conflict.remoteValue ?? null);
      return {
        ...prev,
        [a.id]: {
          ...cur,
          deviceValue: cur.conflict.isWriteOnly ? cur.deviceValue : (cur.conflict.remoteValue ?? null),
          deviceVersion: cur.conflict.remoteVersion,
          draft: cur.conflict.isWriteOnly ? initialDraftForAttr(a) : primitiveToDraft(rv as JsonPrimitive, a),
          isDirty: false,
          bgHint: undefined,
          fieldError: null,
          conflict: null,
        },
      };
    });
  };

  const handlePrepareOverwrite = async (a: AttributeSchema) => {
    const cur = attrs[a.id];
    if (!cur || !cur.conflict) return;
    let latestVersion = cur.conflict.remoteVersion;
    if (cur.conflict.isWriteOnly) {
      try {
        const rd = await rpc.call<ReadResult>('esp_cockpit.read', {
          items: [{ path: { clusterId: cluster.id, attributeId: a.id } }],
        });
        const it = rd.items[0];
        if (it?.status === 'ok' && it.version) {
          latestVersion = it.version;
        }
      } catch {
        // Keep existing remoteVersion if refresh fails.
      }
    }
    setAttrs((prev) => {
      const c = prev[a.id];
      if (!c) return prev;
      return {
        ...prev,
        [a.id]: {
          ...c,
          deviceVersion: latestVersion,
          isDirty: true,
          fieldError: null,
          conflict: null,
        },
      };
    });
  };

  const handleInvoke = async (cmd: CommandSchema) => {
    if (readOnlyDiag) return;
    const st = cmdDrafts[cmd.id];
    if (!st) return;

    const argsObj: Record<string, unknown> = {};
    for (const arg of cmd.arguments) {
      const aid = arg.id ?? '';
      if (!arg.required && !st.included[aid]) {
        // Omit disabled optional parameter rather than sending null.
        continue;
      }
      const out = validateRawInput(arg, st.values[aid], limits.maxStringBytes);
      if (!out.ok) {
        setCmdDrafts((prev) => ({
          ...prev,
          [cmd.id]: { ...prev[cmd.id], errorText: `${aid}: ${out.error}`, canRetry: false },
        }));
        return;
      }
      argsObj[aid] = out.value;
    }

    setCmdDrafts((prev) => ({
      ...prev,
      [cmd.id]: { ...prev[cmd.id], busy: true, resultText: null, errorText: null, canRetry: false },
    }));

    try {
      const res =
        cmd.kind === 'command'
          ? await rpc.call<InvokeResult>('esp_cockpit.invoke', {
              clusterId: cluster.id,
              commandId: cmd.id,
              arguments: argsObj,
            })
          : await rpc.call<InvokeResult>(cmd.id, argsObj);

      if (res.status === 'accepted') {
        onOperationAccepted({
          operationId: res.operationId,
          label: resolveSchemaLabel(locale, cluster.id, cmd.id),
          state: 'queued',
          progress: null,
        });
        setCmdDrafts((prev) => ({
          ...prev,
          [cmd.id]: { ...prev[cmd.id], busy: false, resultText: `#${res.operationId}` },
        }));
      } else {
        setCmdDrafts((prev) => ({
          ...prev,
          [cmd.id]: {
            ...prev[cmd.id],
            busy: false,
            resultText: res.result === null ? t('cluster.voidResult') : String(res.result),
          },
        }));
      }
    } catch (err) {
      const unknown = err instanceof RpcClientError && (err.isTimeout || err.isNetwork);
      setCmdDrafts((prev) => ({
        ...prev,
        [cmd.id]: {
          ...prev[cmd.id],
          busy: false,
          errorText: unknown ? t('cluster.unknownOutcome') : err instanceof Error ? err.message : 'Invoke failed',
          canRetry: unknown && cmd.retrySafe,
        },
      }));
    }
  };

  if (loading) {
    return (
      <section class="card" aria-busy="true">
        <p class="muted">{t('cluster.loading')}</p>
        <div class="skeleton-line" />
        <div class="skeleton-line short" />
      </section>
    );
  }

  if (isolated) {
    return (
      <section class="card">
        <div class="alert alert-warn" role="alert">
          <strong>{cluster.id}:</strong> {t('cluster.isolated')}
        </div>
      </section>
    );
  }

  if (loadError) {
    return (
      <section class="card stack">
        <div class="alert alert-error" role="alert">{loadError}</div>
        <div class="actions">
          <button type="button" class="btn btn-primary" onClick={() => void loadSchemaAndBaseline()}>
            {t('app.retry')}
          </button>
        </div>
      </section>
    );
  }

  const persistAttr = attrSchemas.find(
    (a) =>
      a.access.includes('read') &&
      typeof attrs[a.id]?.deviceValue === 'string' &&
      PERSISTENCE_STATES.has(String(attrs[a.id]?.deviceValue)),
  );
  const persistVal = persistAttr ? String(attrs[persistAttr.id].deviceValue) : null;

  return (
    <div class="stack-lg">
      <section class="card">
        <div class="section-head">
          <div>
            <h2 class="mono">{cluster.id}</h2>
            <span class="muted">schema v{cluster.schemaVersion}</span>
          </div>
          <div class="status-group">
            {persistVal && (
              <span class={`badge badge-${persistVal.toLowerCase()}`}>{persistVal}</span>
            )}
            {subActive && !subFault ? (
              <span class="badge badge-live">{t('cluster.liveSync')}</span>
            ) : (
              <span class="badge badge-warn">{t('cluster.staticMode')}</span>
            )}
            {subFault && (
              <button
                type="button"
                class="btn btn-sm"
                onClick={() =>
                  void subscribeReadable(
                    attrSchemas.filter((a) => a.access.includes('read')),
                    loadGenRef.current,
                  )
                }
              >
                {t('cluster.resubscribe')}
              </button>
            )}
            <button type="button" class="btn btn-sm" onClick={() => void loadSchemaAndBaseline()}>
              {t('app.refresh')}
            </button>
          </div>
        </div>

        {persistVal === 'Pending' && (
          <div class="alert alert-warn" role="status">{t('cluster.persistWarning')}</div>
        )}
        {subFault && (
          <div class="alert alert-warn" role="status">{t('cluster.staticMode')}</div>
        )}
        {saveNotice && (
          <div
            class={`alert ${
              saveNotice.kind === 'ok'
                ? 'alert-ok'
                : saveNotice.kind === 'warn'
                  ? 'alert-warn'
                  : 'alert-error'
            }`}
            role="status"
          >
            {saveNotice.text}
          </div>
        )}

        <h3>{t('cluster.attributes')}</h3>
        <div class="stack">
          {attrSchemas.map((a) => {
            const st = attrs[a.id];
            if (!st) return null;
            const readable = a.access.includes('read');
            const writable = a.access.includes('write') && !readOnlyDiag;
            const label = resolveSchemaLabel(locale, cluster.id, a.id, a.label);
            const inputId = `attr-${cluster.id}-${a.id}`;
            const labelId = `${inputId}-lbl`;
            const errId = `${inputId}-err`;
            const isNullDraft = st.draft === null;
            const isRadioGroup = a.type === 'enum' && Boolean(a.enumValues && a.enumValues.length <= 5);
            const hasLabelTarget = writable && !isNullDraft && !isRadioGroup;

            return (
              <div key={a.id} class={`attr-row ${st.isDirty ? 'attr-dirty' : ''}`}>
                <div class="attr-head">
                  {hasLabelTarget ? (
                    <label for={inputId} class="attr-label">
                      {label}
                      {a.unit && <span class="muted"> ({a.unit})</span>}
                    </label>
                  ) : (
                    <span id={labelId} class="attr-label">
                      {label}
                      {a.unit && <span class="muted"> ({a.unit})</span>}
                    </span>
                  )}
                  <span class="mono muted small">{a.id}</span>
                </div>

                {!readable && writable && (
                  <p class="small muted">{t('cluster.writeOnlyHint')}</p>
                )}

                {!writable ? (
                  <div class="ro-value">
                    {st.deviceValue === null ? (
                      <span class="mono muted">null</span>
                    ) : a.type === 'boolean' ? (
                      <span class={`badge ${st.deviceValue ? 'badge-live' : 'badge-muted'}`}>
                        {st.deviceValue ? 'On' : 'Off'}
                      </span>
                    ) : a.type === 'enum' && a.enumValues ? (
                      <span>
                        {resolveEnumLabel(
                          locale,
                          cluster.id,
                          a.id,
                          String(st.deviceValue),
                          a.enumLabels?.[a.enumValues.indexOf(String(st.deviceValue))],
                        )}
                      </span>
                    ) : (
                      <span class="mono">
                        {formatVal(st.deviceValue)}
                        {a.unit ? ` ${a.unit}` : ''}
                      </span>
                    )}
                  </div>
                ) : (
                  <div class="control-wrap">
                    {!isNullDraft && a.type === 'boolean' && (
                      <input
                        id={inputId}
                        type="checkbox"
                        role="switch"
                        checked={Boolean(st.draft)}
                        aria-invalid={st.fieldError ? 'true' : undefined}
                        aria-describedby={st.fieldError ? errId : undefined}
                        onChange={(e) => updateDraft(a.id, (e.target as HTMLInputElement).checked)}
                      />
                    )}
                    {!isNullDraft && a.type === 'integer' && canUseSlider(a) && (
                      <div class="range-pair">
                        <input
                          type="range"
                          min={a.minimum}
                          max={a.maximum}
                          step={1}
                          aria-label={label}
                          value={String(st.draft ?? a.minimum ?? 0)}
                          onInput={(e) => updateDraft(a.id, (e.target as HTMLInputElement).value)}
                        />
                        <input
                          id={inputId}
                          type="number"
                          step={1}
                          min={a.minimum}
                          max={a.maximum}
                          value={String(st.draft ?? '')}
                          aria-invalid={st.fieldError ? 'true' : undefined}
                          aria-describedby={st.fieldError ? errId : undefined}
                          onInput={(e) => updateDraft(a.id, (e.target as HTMLInputElement).value)}
                        />
                      </div>
                    )}
                    {!isNullDraft && a.type === 'integer' && !canUseSlider(a) && (
                      <input
                        id={inputId}
                        type="number"
                        step={1}
                        min={a.minimum}
                        max={a.maximum}
                        value={String(st.draft ?? '')}
                        aria-invalid={st.fieldError ? 'true' : undefined}
                        aria-describedby={st.fieldError ? errId : undefined}
                        onInput={(e) => updateDraft(a.id, (e.target as HTMLInputElement).value)}
                      />
                    )}
                    {!isNullDraft && a.type === 'number' && (
                      <input
                        id={inputId}
                        type="number"
                        step="any"
                        min={a.minimum}
                        max={a.maximum}
                        value={String(st.draft ?? '')}
                        aria-invalid={st.fieldError ? 'true' : undefined}
                        aria-describedby={st.fieldError ? errId : undefined}
                        onInput={(e) => updateDraft(a.id, (e.target as HTMLInputElement).value)}
                      />
                    )}
                    {!isNullDraft && a.type === 'enum' && a.enumValues && (
                      a.enumValues.length <= 5 ? (
                        <div
                          role="radiogroup"
                          aria-labelledby={labelId}
                          aria-invalid={st.fieldError ? 'true' : undefined}
                          aria-describedby={st.fieldError ? errId : undefined}
                          class="radio-group"
                        >
                          {a.enumValues.map((ev, idx) => (
                            <label key={ev} class="radio-opt">
                              <input
                                type="radio"
                                name={inputId}
                                value={ev}
                                checked={st.draft === ev}
                                onChange={() => updateDraft(a.id, ev)}
                              />
                              <span>
                                {resolveEnumLabel(locale, cluster.id, a.id, ev, a.enumLabels?.[idx])}
                              </span>
                            </label>
                          ))}
                        </div>
                      ) : (
                        <select
                          id={inputId}
                          value={String(st.draft ?? '')}
                          aria-invalid={st.fieldError ? 'true' : undefined}
                          aria-describedby={st.fieldError ? errId : undefined}
                          onChange={(e) => updateDraft(a.id, (e.target as HTMLSelectElement).value)}
                        >
                          {a.enumValues.map((ev, idx) => (
                            <option key={ev} value={ev}>
                              {resolveEnumLabel(locale, cluster.id, a.id, ev, a.enumLabels?.[idx])}
                            </option>
                          ))}
                        </select>
                      )
                    )}
                    {!isNullDraft && a.type === 'string' && (
                      <div class="stack-xs">
                        {(a.maxBytes ?? limits.maxStringBytes) > 128 ? (
                          <textarea
                            id={inputId}
                            rows={3}
                            value={String(st.draft ?? '')}
                            aria-invalid={st.fieldError ? 'true' : undefined}
                            aria-describedby={st.fieldError ? errId : undefined}
                            onInput={(e) => updateDraft(a.id, (e.target as HTMLTextAreaElement).value)}
                          />
                        ) : (
                          <input
                            id={inputId}
                            type="text"
                            value={String(st.draft ?? '')}
                            aria-invalid={st.fieldError ? 'true' : undefined}
                            aria-describedby={st.fieldError ? errId : undefined}
                            onInput={(e) => updateDraft(a.id, (e.target as HTMLInputElement).value)}
                          />
                        )}
                        <span class="small muted">
                          {utf8ByteLength(String(st.draft ?? ''))} / {a.maxBytes ?? limits.maxStringBytes}{' '}
                          {t('cluster.utf8Bytes')}
                        </span>
                      </div>
                    )}

                    <div class="control-extras">
                      {a.nullable && (
                        <label class="inline-check">
                          <input
                            type="checkbox"
                            checked={isNullDraft}
                            onChange={(e) => {
                              const checked = (e.target as HTMLInputElement).checked;
                              updateDraft(a.id, checked ? null : initialDraftForAttr(a));
                            }}
                          />
                          <span>{t('cluster.setNull')}</span>
                        </label>
                      )}
                      {a.default !== undefined && (
                        <button
                          type="button"
                          class="btn btn-sm"
                          onClick={() => updateDraft(a.id, primitiveToDraft(a.default ?? null, a))}
                        >
                          {t('cluster.fillDefault')}
                        </button>
                      )}
                    </div>
                  </div>
                )}

                {st.bgHint !== undefined && (
                  <p class="small alert-inline" role="status">
                    {t('cluster.bgUpdate')} <span class="mono">{formatVal(st.bgHint)}</span>
                  </p>
                )}

                {st.fieldError && !st.conflict && (
                  <p id={errId} class="small text-error" role="alert">
                    {st.fieldError}
                  </p>
                )}

                {st.conflict && (
                  <div class="conflict-panel" role="alert">
                    <strong>{t('cluster.conflictTitle')}</strong>
                    <p class="small">
                      {st.conflict.isWriteOnly
                        ? t('cluster.conflictWriteOnly')
                        : t('cluster.conflictReadable')}
                    </p>
                    {!st.conflict.isWriteOnly && (
                      <div class="conflict-cols">
                        <div>
                          <div class="small muted">{t('cluster.deviceValue')}</div>
                          <div class="mono">{formatVal(st.conflict.remoteValue ?? null)}</div>
                        </div>
                        <div>
                          <div class="small muted">{t('cluster.yourDraft')}</div>
                          <div class="mono">{formatVal(st.draft as JsonPrimitive)}</div>
                        </div>
                      </div>
                    )}
                    <div class="actions">
                      <button
                        type="button"
                        class="btn btn-sm"
                        onClick={() => handleAcceptDeviceValue(a)}
                      >
                        {st.conflict.isWriteOnly ? t('app.cancel') : t('cluster.useDevice')}
                      </button>
                      <button
                        type="button"
                        class="btn btn-sm btn-primary"
                        onClick={() => void handlePrepareOverwrite(a)}
                      >
                        {st.conflict.isWriteOnly
                          ? t('cluster.confirmOverwrite')
                          : t('cluster.keepDraft')}
                      </button>
                    </div>
                  </div>
                )}
              </div>
            );
          })}
        </div>

        {!readOnlyDiag && attrSchemas.some((a) => a.access.includes('write')) && (
          <div class="save-bar">
            <span class="muted small">
              {dirtyAttrs.length} {t('cluster.dirtyCount')}
            </span>
            <div class="actions">
              <button
                type="button"
                class="btn"
                disabled={saveBusy || dirtyAttrs.length === 0}
                onClick={handleDiscardDrafts}
              >
                {t('cluster.discardDrafts')}
              </button>
              <button
                type="button"
                class="btn btn-primary"
                disabled={saveBusy || dirtyAttrs.length === 0}
                onClick={() => void handleSave()}
              >
                {saveBusy ? t('cluster.saving') : t('cluster.saveChanges')}
              </button>
            </div>
          </div>
        )}
      </section>

      {cmdSchemas.length > 0 && (
        <section class="card stack">
          <h3>{t('cluster.commands')}</h3>
          {cmdSchemas.map((cmd) => {
            const cst = cmdDrafts[cmd.id];
            if (!cst) return null;
            return (
              <div key={cmd.id} class="cmd-card stack">
                <div class="attr-head">
                  <strong>{resolveSchemaLabel(locale, cluster.id, cmd.id)}</strong>
                  <span class="mono muted small">
                    {cmd.kind}: {cmd.id}
                  </span>
                </div>
                {cmd.arguments.map((arg) => {
                  const aid = arg.id ?? '';
                  const inc = Boolean(arg.required || cst.included[aid]);
                  const val = cst.values[aid];
                  const ctrlId = `cmd-${cmd.id}-${aid}`;
                  const hasCtrlTarget = inc && val !== null;
                  return (
                    <div key={aid} class="field">
                      <div class="attr-head">
                        {hasCtrlTarget ? (
                          <label for={ctrlId}>
                            {resolveSchemaLabel(locale, cluster.id, aid, arg.label)}
                            {arg.unit && <span class="muted"> ({arg.unit})</span>}
                          </label>
                        ) : (
                          <span class="attr-label">
                            {resolveSchemaLabel(locale, cluster.id, aid, arg.label)}
                            {arg.unit && <span class="muted"> ({arg.unit})</span>}
                          </span>
                        )}
                        {!arg.required && (
                          <label class="inline-check">
                            <input
                              type="checkbox"
                              checked={inc}
                              onChange={(e) => {
                                const checked = (e.target as HTMLInputElement).checked;
                                setCmdDrafts((prev) => ({
                                  ...prev,
                                  [cmd.id]: {
                                    ...prev[cmd.id],
                                    included: { ...prev[cmd.id].included, [aid]: checked },
                                  },
                                }));
                              }}
                            />
                            <span class="small">{t('cluster.includeParam')}</span>
                          </label>
                        )}
                      </div>
                      {!inc ? (
                        <span class="small muted">{t('cluster.omitted')}</span>
                      ) : (
                        <div class="control-wrap">
                          {val !== null && arg.type === 'boolean' && (
                            <input
                              id={ctrlId}
                              type="checkbox"
                              role="switch"
                              checked={Boolean(val)}
                              onChange={(e) =>
                                setCmdDrafts((prev) => ({
                                  ...prev,
                                  [cmd.id]: {
                                    ...prev[cmd.id],
                                    values: {
                                      ...prev[cmd.id].values,
                                      [aid]: (e.target as HTMLInputElement).checked,
                                    },
                                  },
                                }))
                              }
                            />
                          )}
                          {val !== null && (arg.type === 'integer' || arg.type === 'number') && (
                            <input
                              id={ctrlId}
                              type="number"
                              step={arg.type === 'integer' ? 1 : 'any'}
                              value={String(val ?? '')}
                              onInput={(e) =>
                                setCmdDrafts((prev) => ({
                                  ...prev,
                                  [cmd.id]: {
                                    ...prev[cmd.id],
                                    values: {
                                      ...prev[cmd.id].values,
                                      [aid]: (e.target as HTMLInputElement).value,
                                    },
                                  },
                                }))
                              }
                            />
                          )}
                          {val !== null && arg.type === 'string' && (
                            <input
                              id={ctrlId}
                              type="text"
                              value={String(val ?? '')}
                              onInput={(e) =>
                                setCmdDrafts((prev) => ({
                                  ...prev,
                                  [cmd.id]: {
                                    ...prev[cmd.id],
                                    values: {
                                      ...prev[cmd.id].values,
                                      [aid]: (e.target as HTMLInputElement).value,
                                    },
                                  },
                                }))
                              }
                            />
                          )}
                          {val !== null && arg.type === 'enum' && arg.enumValues && (
                            <select
                              id={ctrlId}
                              value={String(val ?? '')}
                              onChange={(e) =>
                                setCmdDrafts((prev) => ({
                                  ...prev,
                                  [cmd.id]: {
                                    ...prev[cmd.id],
                                    values: {
                                      ...prev[cmd.id].values,
                                      [aid]: (e.target as HTMLSelectElement).value,
                                    },
                                  },
                                }))
                              }
                            >
                              {arg.enumValues.map((ev, idx) => (
                                <option key={ev} value={ev}>
                                  {resolveEnumLabel(locale, cluster.id, aid, ev, arg.enumLabels?.[idx])}
                                </option>
                              ))}
                            </select>
                          )}
                          {arg.nullable && (
                            <label class="inline-check">
                              <input
                                type="checkbox"
                                checked={val === null}
                                onChange={(e) => {
                                  const checked = (e.target as HTMLInputElement).checked;
                                  setCmdDrafts((prev) => ({
                                    ...prev,
                                    [cmd.id]: {
                                      ...prev[cmd.id],
                                      values: {
                                        ...prev[cmd.id].values,
                                        [aid]: checked
                                          ? null
                                          : arg.type === 'boolean'
                                            ? false
                                            : arg.type === 'enum'
                                              ? (arg.enumValues?.[0] ?? '')
                                              : '',
                                      },
                                    },
                                  }));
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
                <div class="actions">
                  <button
                    type="button"
                    class="btn btn-primary btn-sm"
                    disabled={cst.busy || readOnlyDiag}
                    onClick={() => void handleInvoke(cmd)}
                  >
                    {cst.busy ? t('cluster.running') : t('cluster.invoke')}
                  </button>
                  {cst.canRetry && (
                    <button
                      type="button"
                      class="btn btn-sm"
                      onClick={() => void handleInvoke(cmd)}
                    >
                      {t('app.retry')}
                    </button>
                  )}
                </div>
                {cst.resultText && (
                  <p class="small alert-ok-inline" role="status">
                    {t('cluster.result')}: <span class="mono">{cst.resultText}</span>
                  </p>
                )}
                {cst.errorText && (
                  <p class="small text-error" role="alert">{cst.errorText}</p>
                )}
              </div>
            );
          })}
        </section>
      )}
    </div>
  );
}
