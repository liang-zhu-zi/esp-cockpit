import type {
  AttributeSchema,
  JsonPrimitive,
  SubscribeAckItem,
} from './types';

export interface AttrConflictState {
  isWriteOnly: boolean;
  remoteValue?: JsonPrimitive;
  remoteVersion: string;
}

export interface AttrRuntimeState {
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
  conflict: AttrConflictState | null;
}

/**
 * Subscribe snapshot items omit `status` per ECWP/EC-RPC wire contract;
 * only skip an item when `status` is explicitly present and not `'ok'`.
 */
export function isSubscribeAckItemOk(item: SubscribeAckItem): boolean {
  return !item.status || item.status === 'ok';
}

/**
 * Apply an initial or reconnected subscribe snapshot item, resetting `lastSeq`
 * because every new subscription starts a fresh sequence stream at `"0"`.
 */
export function applySubscribeSnapshotItem(
  cur: AttrRuntimeState,
  item: SubscribeAckItem,
  attr: AttributeSchema,
  toDraft: (v: JsonPrimitive, a: AttributeSchema) => string | boolean | null,
): AttrRuntimeState {
  if (!isSubscribeAckItemOk(item)) {
    return cur;
  }
  const seq = item.sequence ?? '0';
  const val = item.value ?? null;
  const ver = item.version ?? cur.deviceVersion;
  return {
    ...cur,
    // Preserve draft baseline version/value so background updates never bypass -32003 checks.
    deviceValue: cur.isDirty ? cur.deviceValue : val,
    deviceVersion: cur.isDirty ? cur.deviceVersion : ver,
    hasDeviceValue: true,
    lastSeq: seq,
    draft: cur.isDirty ? cur.draft : toDraft(val, attr),
    bgHint: cur.isDirty ? val : undefined,
    latestRemoteValue: cur.isDirty ? val : undefined,
    latestRemoteVersion: cur.isDirty ? ver : undefined,
  };
}

export function applyAcceptDeviceValue(
  cur: AttrRuntimeState,
  attr: AttributeSchema,
  toDraft: (v: JsonPrimitive, a: AttributeSchema) => string | boolean | null,
  initialDraft: (a: AttributeSchema) => string | boolean | null,
): AttrRuntimeState {
  if (!cur.conflict) {
    return cur;
  }
  const rv = cur.conflict.isWriteOnly ? null : (cur.conflict.remoteValue ?? null);
  return {
    ...cur,
    deviceValue: cur.conflict.isWriteOnly ? cur.deviceValue : rv,
    deviceVersion: cur.conflict.remoteVersion,
    draft: cur.conflict.isWriteOnly ? initialDraft(attr) : toDraft(rv, attr),
    isDirty: false,
    bgHint: undefined,
    latestRemoteValue: undefined,
    latestRemoteVersion: undefined,
    fieldError: null,
    conflict: null,
  };
}

export function applyPrepareOverwrite(
  cur: AttrRuntimeState,
  latestVersion: string,
): AttrRuntimeState {
  return {
    ...cur,
    deviceVersion: latestVersion,
    isDirty: true,
    bgHint: undefined,
    latestRemoteValue: undefined,
    latestRemoteVersion: undefined,
    fieldError: null,
    conflict: null,
  };
}
