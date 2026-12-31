export type JsonPrimitive = string | number | boolean | null;
export type JsonObject = { [key: string]: JsonValue };
export type JsonValue = JsonPrimitive | JsonObject | JsonValue[];

export interface ProtocolVersion {
  major: number;
  minor: number;
}

export interface ClusterSummary {
  endpointId: string;
  clusterId: string;
  endpointLabel?: string;
  clusterLabel?: string;
  schemaVersion: number;
}

export interface LimitsConfig {
  maxHttpConnections: number;
  maxWebSocketConnections: number;
  maxRequestBytes: number;
  maxResponseBytes: number;
  maxQueuedParameterBytes: number;
  maxIdBytes: number;
  maxStringBytes: number;
  maxRawBytes: number;
  maxErrorMessageBytes: number;
  maxValueVersionBytes: number;
  maxStructFields: number;
  maxArrayItems: number;
  maxValueArenaBytes: number;
  maxSchemaPageItems: number;
  maxMultiPathItems: number;
  maxQueuedRequests: number;
  maxQueueWaitMs: number;
  maxSubscriptionsPerConnection: number;
  maxSubscriptionsPerInstance: number;
  maxSubscriptionPaths: number;
  maxUpdatesPerSecondPerSubscription: number;
  maxPendingNotificationBytesPerSubscription: number;
  maxPendingNotificationBytesPerConnection: number;
  maxPendingNotificationBytesPerInstance: number;
  maxOperations: number;
  operationRetentionMs: number;
  maxOperationDurationMs: number;
  maxConcurrentPasswordVerifications: number;
  maxQueuedPasswordVerifications: number;
  maxLoginAttemptsPerMinute: number;
  loginFailureWindowMs: number;
  maxLoginDelayMs: number;
  maxSessions: number;
  maxClusters: number;
  maxAttributesPerCluster: number;
  maxCommandsPerCluster: number;
  maxApplicationMethods: number;
  maxCapabilities: number;
}

export interface CapabilitiesResult {
  protocolVersion: ProtocolVersion;
  methods: string[];
  capabilities: string[];
  clusters: ClusterSummary[];
  limits: LimitsConfig;
}

export type WireType =
  | 'boolean'
  | 'integer'
  | 'number'
  | 'int64'
  | 'uint64'
  | 'enum'
  | 'string'
  | 'bitmap'
  | 'raw'
  | 'struct'
  | 'array'
  | 'null';
export type AccessMode = 'read' | 'write';

export interface BitmapBitDescriptor {
  bit: number;
  id: string;
  label?: string;
}

export interface ParamConstraints {
  id?: string;
  required?: boolean;
  type: string;
  nullable: boolean;
  minimum?: number | string;
  maximum?: number | string;
  step?: number | string;
  precision?: number;
  maxBytes?: number;
  enumValues?: string[];
  enumLabels?: string[];
  bitWidth?: number;
  validMask?: string;
  bits?: BitmapBitDescriptor[];
  fields?: ParamConstraints[];
  element?: ParamConstraints;
  minItems?: number;
  maxItems?: number;
  label?: string;
  unit?: string;
  default?: JsonValue;
}

export interface AttributeSchema extends ParamConstraints {
  kind: 'attribute';
  id: string;
  access: string[];
}

export interface CommandSchema {
  kind: 'command' | 'method';
  id: string;
  arguments: ParamConstraints[];
  result: ParamConstraints;
  retrySafe: boolean;
}

export type SchemaItem = AttributeSchema | CommandSchema;

export interface SchemaPageResult {
  endpointId: string;
  clusterId: string;
  schemaVersion: number;
  items: SchemaItem[];
  nextCursor: string | null;
}

export interface AttrPath {
  endpointId: string;
  clusterId: string;
  attributeId: string;
}

export interface RpcErrorObject {
  code: number;
  message: string;
}

export interface ReadItemResult {
  path: AttrPath;
  status: 'ok' | 'error';
  value?: JsonValue;
  version?: string;
  error?: RpcErrorObject;
}

export interface ReadResult {
  items: ReadItemResult[];
}

export interface WriteItemRequest {
  path: AttrPath;
  value: JsonValue;
  expectedVersion: string;
}

export interface WriteItemResult {
  path: AttrPath;
  status: 'ok' | 'error';
  version?: string;
  error?: RpcErrorObject;
}

export interface WriteResult {
  items: WriteItemResult[];
}

export type InvokeResult =
  | { status: 'completed'; result: JsonValue }
  | { status: 'accepted'; operationId: string };

export interface OperationProgress {
  completed: number;
  total: number;
}

export interface OperationResult {
  operationId: string;
  state: 'queued' | 'running' | 'succeeded' | 'failed';
  progress: OperationProgress | null;
  result: JsonValue;
  error: RpcErrorObject | null;
}

export interface AuthStatusResult {
  initialized: boolean;
  initializationAvailable: boolean;
}

export interface AuthSessionResult {
  authenticated: boolean;
  csrfToken: string;
}

export interface AuthInitOrLoginResult {
  csrfToken: string;
}

export interface CertInfoResult {
  subjectCn: string;
  sanDns: string;
  notBeforeUnix: string;
  notAfterUnix: string;
  timeTrusted: boolean;
  isExpired: boolean;
  expiryWarning: boolean;
  hasPendingCsr: boolean;
}

export interface CsrResult {
  csrPem: string;
  hasPendingCsr: boolean;
}

export interface CertImportResult {
  imported: boolean;
  notBeforeUnix: string;
  notAfterUnix: string;
}

export interface AuditEntry {
  recordSeq: string;
  bootId: string;
  uptimeMs: string;
  utcTimestamp: string | null;
  timeValid: boolean;
  actor: string;
  eventType: string;
  count: number;
}

export interface AuditListResult {
  items: AuditEntry[];
  nextStartSeq: string | null;
  droppedCount: string;
}

export interface SubscriptionUpdate {
  path: AttrPath;
  value: JsonValue;
  version: string;
  sequence: string;
}

export interface SubscriptionReportParams {
  subscriptionId: string;
  updates: SubscriptionUpdate[];
}

export interface SubscriptionTerminatedParams {
  subscriptionId: string;
  reason?: string;
}

export interface SubscribeAckItem {
  path: AttrPath;
  status?: 'ok' | 'error';
  value?: JsonValue;
  version?: string;
  sequence?: string;
  error?: RpcErrorObject;
}

export interface SubscribeResult {
  subscriptionId: string;
  items: SubscribeAckItem[];
}

export function clusterKey(endpointId: string, clusterId: string): string {
  return `${endpointId}/${clusterId}`;
}
