import type {
  AttributeSchema,
  JsonValue,
  SubscribeAckItem,
} from './types';

export interface AttrConflictState {
  isWriteOnly: boolean;
  remoteValue?: JsonValue;
  remoteVersion: string;
}

export interface AttrRuntimeState {
  deviceValue: JsonValue;
  deviceVersion: string;
  hasDeviceValue: boolean;
  lastSeq: string | null;
  draft: JsonValue;
  isDirty: boolean;
  bgHint: JsonValue | undefined;
  latestRemoteValue?: JsonValue;
  latestRemoteVersion?: string;
  fieldError: string | null;
  conflict: AttrConflictState | null;
}

export function isSubscribeAckItemOk(item: SubscribeAckItem): boolean {
  return !item.status || item.status === 'ok';
}

export function applySubscribeSnapshotItem(
  cur: AttrRuntimeState,
  item: SubscribeAckItem,
  attr: AttributeSchema,
  toDraft: (v: JsonValue, a: AttributeSchema) => JsonValue,
): AttrRuntimeState {
  if (!isSubscribeAckItemOk(item)) {
    return cur;
  }
  const seq = item.sequence ?? '0';
  const val = item.value ?? null;
  const ver = item.version ?? cur.deviceVersion;
  return {
    ...cur,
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
  toDraft: (v: JsonValue, a: AttributeSchema) => JsonValue,
  initialDraft: (a: AttributeSchema) => JsonValue,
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
