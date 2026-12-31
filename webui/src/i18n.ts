export type Locale = 'en' | 'zh';

export const DICTS: Record<Locale, Record<string, string>> = {
  en: {
    'app.title': 'ESP-Cockpit',
    'app.subtitle': 'Local Device Management Console',
    'app.loading': 'Connecting to device...',
    'app.logout': 'Sign Out',
    'app.refresh': 'Refresh',
    'app.retry': 'Retry',
    'app.cancel': 'Cancel',
    'app.close': 'Close',
    'app.copy': 'Copy',
    'app.copied': 'Copied to clipboard',
    'app.download': 'Download',
    'app.lang': 'Language',
    'nav.clusters': 'Device Clusters',
    'nav.security': 'Security',
    'nav.noClusters': 'No clusters reported by device.',
    'diag.title': 'Read-Only Diagnostic Mode',
    'diag.desc': 'Protocol major version mismatch between WebUI and device. All write and invoke actions are disabled.',
    'auth.initWaitTitle': 'Physical Initialization Required',
    'auth.initWaitDesc': 'No administrator password is configured. Press the physical initialization button on the device to open the 10-minute setup window, then refresh this page.',
    'auth.initTitle': 'Create Administrator Password',
    'auth.initDesc': 'Set the local administrator password. Derivation on the device may take several seconds.',
    'auth.loginTitle': 'Administrator Sign In',
    'auth.loginDesc': 'Enter your local administrator password to manage this device.',
    'auth.password': 'Password',
    'auth.confirmPassword': 'Confirm Password',
    'auth.currentPassword': 'Current Password',
    'auth.newPassword': 'New Password',
    'auth.submitInit': 'Initialize Device',
    'auth.submitLogin': 'Sign In',
    'auth.submitting': 'Verifying on device (may take up to 45 s)...',
    'auth.passwordMismatch': 'Passwords do not match.',
    'auth.passwordPolicyHint': '12-128 printable ASCII characters (common weak passwords are rejected).',
    'auth.passwordPolicyLength': 'Password must be between 12 and 128 characters after trimming outer spaces.',
    'auth.passwordPolicyAscii': 'Password must contain printable ASCII characters only.',
    'auth.weakPassword': 'Password is too weak or does not meet policy requirements.',
    'auth.invalidCredentials': 'Incorrect password.',
    'auth.rateLimited': 'Too many attempts. Please wait before trying again.',
    'auth.initUnavailable': 'Initialization window is closed or device is already initialized.',
    'auth.sessionExpired': 'Your session has expired. Please sign in again.',
    'auth.timeout': 'Request timed out waiting for device response.',
    'auth.networkError': 'Unable to communicate with device.',
    'cluster.loading': 'Loading cluster schema...',
    'cluster.isolated': 'This cluster uses an unsupported schema definition and has been isolated.',
    'cluster.loadError': 'Failed to load cluster schema.',
    'cluster.attributes': 'Attributes',
    'cluster.commands': 'Commands & Methods',
    'cluster.saveChanges': 'Save Changes',
    'cluster.saving': 'Saving...',
    'cluster.discardDrafts': 'Discard Drafts',
    'cluster.dirtyCount': 'unsaved change(s)',
    'cluster.liveSync': 'Live sync active',
    'cluster.staticMode': 'Live updates unavailable (static snapshot)',
    'cluster.resubscribe': 'Resubscribe',
    'cluster.writeOnlyHint': 'Write-only attribute (current value hidden)',
    'cluster.setNull': 'Set to Null',
    'cluster.fillDefault': 'Use suggested value',
    'cluster.utf8Bytes': 'UTF-8 bytes',
    'cluster.bgUpdate': 'Updated on device in background to:',
    'cluster.conflictTitle': 'Version conflict (-32003)',
    'cluster.conflictReadable': 'This attribute changed on the device since you opened it.',
    'cluster.conflictWriteOnly': 'This write-only security attribute cannot display its current value, but it was modified after you opened this page.',
    'cluster.deviceValue': 'Device value',
    'cluster.yourDraft': 'Your draft',
    'cluster.useDevice': 'Use Device Value',
    'cluster.keepDraft': 'Keep Draft & Prepare Overwrite',
    'cluster.confirmOverwrite': 'Fetch Latest Version & Confirm Overwrite',
    'cluster.partialSuccess': 'Save summary:',
    'cluster.savedOk': 'saved',
    'cluster.savedErr': 'failed',
    'cluster.persistWarning': 'Pending persistence: changes may be lost on sudden power loss until persisted.',
    'cluster.unknownOutcome': 'Request outcome unknown due to network error or timeout. Refresh device state before retrying.',
    'cluster.invoke': 'Run',
    'cluster.running': 'Running...',
    'cluster.includeParam': 'Include parameter',
    'cluster.omitted': 'Omitted from request',
    'cluster.result': 'Result',
    'cluster.voidResult': 'Completed (no return value)',
    'value.bytes': 'bytes',
    'value.hexMode': 'Hex',
    'value.base64Mode': 'Base64',
    'value.loadFile': 'Load file',
    'value.fileTooLarge': 'Selected file exceeds maximum byte limit.',
    'value.expandAll': 'Show all',
    'value.collapse': 'Collapse',
    'value.addItem': 'Add item',
    'value.removeItem': 'Remove',
    'value.moveUp': 'Move up',
    'value.moveDown': 'Move down',
    'value.emptyList': 'Empty list',
    'value.noneMask': 'None (0x0)',
    'value.decrement': 'Decrease',
    'value.increment': 'Increase',
    'value.invalidHex': 'Invalid hexadecimal bytes.',
    'value.invalidBase64': 'Invalid Base64 string.',
    'ops.title': 'Active Operations',
    'ops.queued': 'Queued',
    'ops.running': 'Running',
    'ops.succeeded': 'Succeeded',
    'ops.failed': 'Failed',
    'ops.lostOnReboot': 'Task record was cleared by a device reboot. Please refresh device state.',
    'sec.passwordTitle': 'Change Administrator Password',
    'sec.passwordSubmit': 'Change Password',
    'sec.passwordChanged': 'Password updated. Please sign in again with your new password.',
    'sec.passwordBusy': 'Updating password (two key derivations, may take up to 60 s)...',
    'sec.certTitle': 'Device TLS Certificate',
    'sec.certSubject': 'Subject CN',
    'sec.certSan': 'SAN DNS',
    'sec.certValidFrom': 'Valid From',
    'sec.certValidTo': 'Valid To',
    'sec.certTimeUntrusted': 'Device clock is untrusted (UTC not synced); expiration enforcement is deferred.',
    'sec.certExpired': 'Certificate is expired under trusted UTC.',
    'sec.certWarning': 'Certificate expires soon.',
    'sec.certPendingCsr': 'A pending CSR key pair is stored on device.',
    'sec.genCsr': 'Generate CSR',
    'sec.importCert': 'Import Signed Certificate (PEM)',
    'sec.importSubmit': 'Import Certificate',
    'sec.importOk': 'Certificate imported. Device reloaded TLS while keeping your session.',
    'sec.importReloading': 'Waiting for device TLS reload...',
    'sec.importPollTimeout': 'Certificate imported, but post-reload verification timed out. Please refresh to confirm.',
    'sec.importError': 'Certificate import failed.',
    'sec.copyFailed': 'Could not access clipboard. Select and copy the CSR text manually.',
    'sec.auditTitle': 'Security Audit Log',
    'sec.auditRefresh': 'Reload Log',
    'sec.auditDropped': 'Dropped entries due to ring rollover:',
    'sec.auditEmpty': 'No audit events recorded.',
    'sec.auditSeq': 'Seq',
    'sec.auditEvent': 'Event',
    'sec.auditActor': 'Actor',
    'sec.auditTime': 'Time / Uptime',
    'sec.auditCount': 'Count',
  },
  zh: {
    'app.title': 'ESP-Cockpit',
    'app.subtitle': '设备本地管理控制台',
    'app.loading': '正在连接设备...',
    'app.logout': '退出登录',
    'app.refresh': '刷新',
    'app.retry': '重试',
    'app.cancel': '取消',
    'app.close': '关闭',
    'app.copy': '复制',
    'app.copied': '已复制到剪贴板',
    'app.download': '下载',
    'app.lang': '语言',
    'nav.clusters': '设备功能簇',
    'nav.security': '安全与证书',
    'nav.noClusters': '设备未上报任何功能簇。',
    'diag.title': '只读诊断模式',
    'diag.desc': '前端与设备的协议主版本不兼容，已禁用全部写入与调用操作。',
    'auth.initWaitTitle': '需要物理初始化确认',
    'auth.initWaitDesc': '设备尚未设置管理员密码。请按压设备上的物理初始化按键开启 10 分钟初始化窗口，然后点击刷新。',
    'auth.initTitle': '创建管理员密码',
    'auth.initDesc': '设置本地管理员密码。设备端密钥派生可能需要数秒。',
    'auth.loginTitle': '管理员登录',
    'auth.loginDesc': '请输入本地管理员密码以管理设备。',
    'auth.password': '密码',
    'auth.confirmPassword': '确认密码',
    'auth.currentPassword': '当前密码',
    'auth.newPassword': '新密码',
    'auth.submitInit': '完成初始化',
    'auth.submitLogin': '登录',
    'auth.submitting': '正在设备端验证（最多可能需要 45 秒）...',
    'auth.passwordMismatch': '两次输入的密码不一致。',
    'auth.passwordPolicyHint': '12–128 个可打印 ASCII 字符（拒绝常见弱密码）。',
    'auth.passwordPolicyLength': '去除首尾空格后，密码长度须为 12 至 128 个字符。',
    'auth.passwordPolicyAscii': '密码仅允许可打印 ASCII 字符。',
    'auth.weakPassword': '密码过弱或不符合安全策略。',
    'auth.invalidCredentials': '密码错误。',
    'auth.rateLimited': '尝试次数过多，请稍后再试。',
    'auth.initUnavailable': '初始化窗口未开启或设备已完成初始化。',
    'auth.sessionExpired': '会话已过期，请重新登录。',
    'auth.timeout': '等待设备响应超时。',
    'auth.networkError': '无法与设备通信。',
    'cluster.loading': '正在加载功能簇 Schema...',
    'cluster.isolated': '该功能簇包含未知的 Schema 定义，已被单独隔离。',
    'cluster.loadError': '加载功能簇 Schema 失败。',
    'cluster.attributes': '属性设置',
    'cluster.commands': '命令与方法',
    'cluster.saveChanges': '保存更改',
    'cluster.saving': '保存中...',
    'cluster.discardDrafts': '放弃草稿',
    'cluster.dirtyCount': '项未保存修改',
    'cluster.liveSync': '实时同步中',
    'cluster.staticMode': '实时更新不可用（当前为静态快照）',
    'cluster.resubscribe': '重新订阅',
    'cluster.writeOnlyHint': '只写安全属性（不回显旧值）',
    'cluster.setNull': '设为空值 (null)',
    'cluster.fillDefault': '填入建议值',
    'cluster.utf8Bytes': 'UTF-8 字节',
    'cluster.bgUpdate': '设备值已在后台更新为：',
    'cluster.conflictTitle': '版本冲突 (-32003)',
    'cluster.conflictReadable': '自您打开页面后，该属性已在设备端被修改。',
    'cluster.conflictWriteOnly': '该属性为只写安全属性，无法展示设备当前值，但自您打开页面后该值已被修改。',
    'cluster.deviceValue': '设备当前值',
    'cluster.yourDraft': '您的草稿',
    'cluster.useDevice': '采用设备值（放弃草稿）',
    'cluster.keepDraft': '保留草稿并准备覆盖',
    'cluster.confirmOverwrite': '获取最新版本并确认覆盖',
    'cluster.partialSuccess': '保存结果汇总：',
    'cluster.savedOk': '成功',
    'cluster.savedErr': '失败',
    'cluster.persistWarning': '等待持久化：在落盘完成前掉电可能导致修改丢失。',
    'cluster.unknownOutcome': '因网络异常或超时，操作结果未知。请先刷新设备状态再决定是否重试。',
    'cluster.invoke': '执行',
    'cluster.running': '执行中...',
    'cluster.includeParam': '启用此参数',
    'cluster.omitted': '请求中省略',
    'cluster.result': '返回结果',
    'cluster.voidResult': '执行完成（无返回值）',
    'value.bytes': '字节',
    'value.hexMode': '十六进制',
    'value.base64Mode': 'Base64',
    'value.loadFile': '载入文件',
    'value.fileTooLarge': '所选文件超出最大字节数限制。',
    'value.expandAll': '展开全部',
    'value.collapse': '收起',
    'value.addItem': '新增一项',
    'value.removeItem': '删除',
    'value.moveUp': '上移',
    'value.moveDown': '下移',
    'value.emptyList': '空列表',
    'value.noneMask': '无 (0x0)',
    'value.decrement': '减少',
    'value.increment': '增加',
    'value.invalidHex': '无效的十六进制字节序列。',
    'value.invalidBase64': '无效的 Base64 字符串。',
    'ops.title': '异步任务',
    'ops.queued': '排队中',
    'ops.running': '执行中',
    'ops.succeeded': '已完成',
    'ops.failed': '失败',
    'ops.lostOnReboot': '任务记录已随设备重启清除，请刷新设备当前状态。',
    'sec.passwordTitle': '修改管理员密码',
    'sec.passwordSubmit': '修改密码',
    'sec.passwordChanged': '密码已更新，请使用新密码重新登录。',
    'sec.passwordBusy': '正在修改密码（需两次密钥派生，最多 60 秒）...',
    'sec.certTitle': '设备 TLS 证书',
    'sec.certSubject': '主题 CN',
    'sec.certSan': 'SAN DNS',
    'sec.certValidFrom': '生效时间',
    'sec.certValidTo': '到期时间',
    'sec.certTimeUntrusted': '设备时钟尚未授信（UTC 未同步），暂不强制校验到期状态。',
    'sec.certExpired': '在可信 UTC 下当前证书已过期。',
    'sec.certWarning': '当前证书即将过期。',
    'sec.certPendingCsr': '设备端已保存待签发 CSR 私钥。',
    'sec.genCsr': '生成 CSR',
    'sec.importCert': '导入已签发证书 (PEM)',
    'sec.importSubmit': '导入证书',
    'sec.importOk': '证书已导入，设备已完成 TLS 重载并保留当前会话。',
    'sec.importReloading': '等待设备重载 TLS...',
    'sec.importPollTimeout': '证书已导入，但重载后自动确认超时，请手动刷新页面以核验状态。',
    'sec.importError': '证书导入失败。',
    'sec.copyFailed': '无法访问剪贴板，请手动选中并复制 CSR 内容。',
    'sec.auditTitle': '安全审计日志',
    'sec.auditRefresh': '重新加载',
    'sec.auditDropped': '因环形覆盖已丢弃条数：',
    'sec.auditEmpty': '暂无审计事件。',
    'sec.auditSeq': '序号',
    'sec.auditEvent': '事件',
    'sec.auditActor': '主体',
    'sec.auditTime': '时间 / 运行时长',
    'sec.auditCount': '次数',
  },
};

export function detectLocale(languages?: readonly string[]): Locale {
  const list = languages ?? (typeof navigator !== 'undefined' ? navigator.languages : ['en']);
  for (const tag of list) {
    const lower = tag.toLowerCase();
    if (lower === 'zh' || lower.startsWith('zh-')) {
      return 'zh';
    }
    if (lower === 'en' || lower.startsWith('en-')) {
      return 'en';
    }
  }
  return 'en';
}

export function translate(locale: Locale, key: string): string {
  return DICTS[locale][key] ?? DICTS.en[key] ?? key;
}

function lookup5(
  locale: Locale,
  epKey: string,
  clKey: string,
  rawLabel: string | undefined,
  fallback: string,
): string {
  const dict = DICTS[locale];
  const enDict = DICTS.en;
  if (dict[epKey]) return dict[epKey];
  if (enDict[epKey]) return enDict[epKey];
  if (dict[clKey]) return dict[clKey];
  if (enDict[clKey]) return enDict[clKey];
  if (rawLabel) {
    if (dict[rawLabel]) return dict[rawLabel];
    if (enDict[rawLabel]) return enDict[rawLabel];
    return rawLabel;
  }
  return fallback;
}

/**
 * Resolve schema label using the 5-level fallback priority defined in docs/04-spec-webui.md 6.1:
 * (1) schema.<ep>.<cl>.<id>.label -> (2) schema.<cl>.<id>.label -> (3) rawLabel dict key -> (4) rawLabel -> (5) id.
 */
export function resolveSchemaLabel(
  locale: Locale,
  endpointId: string,
  clusterId: string,
  id: string,
  rawLabel?: string,
): string {
  return lookup5(
    locale,
    `schema.${endpointId}.${clusterId}.${id}.label`,
    `schema.${clusterId}.${id}.label`,
    rawLabel,
    id,
  );
}

export function resolveEnumLabel(
  locale: Locale,
  endpointId: string,
  clusterId: string,
  id: string,
  enumValue: string,
  rawEnumLabel?: string,
): string {
  return lookup5(
    locale,
    `schema.${endpointId}.${clusterId}.${id}.enum.${enumValue}`,
    `schema.${clusterId}.${id}.enum.${enumValue}`,
    rawEnumLabel,
    enumValue,
  );
}

export function resolveBitLabel(
  locale: Locale,
  endpointId: string,
  clusterId: string,
  id: string,
  bitId: string,
  rawBitLabel?: string,
): string {
  return lookup5(
    locale,
    `schema.${endpointId}.${clusterId}.${id}.bit.${bitId}`,
    `schema.${clusterId}.${id}.bit.${bitId}`,
    rawBitLabel,
    bitId,
  );
}

export function resolveFieldLabel(
  locale: Locale,
  endpointId: string,
  clusterId: string,
  id: string,
  fieldId: string,
  rawFieldLabel?: string,
): string {
  return lookup5(
    locale,
    `schema.${endpointId}.${clusterId}.${id}.field.${fieldId}`,
    `schema.${clusterId}.${id}.field.${fieldId}`,
    rawFieldLabel,
    fieldId,
  );
}

export function resolveEndpointLabel(
  locale: Locale,
  endpointId: string,
  rawLabel?: string,
): string {
  const dict = DICTS[locale];
  const enDict = DICTS.en;
  const key = `endpoint.${endpointId}.label`;
  if (dict[key]) return dict[key];
  if (enDict[key]) return enDict[key];
  return rawLabel || endpointId;
}

export function resolveClusterLabel(
  locale: Locale,
  endpointId: string,
  clusterId: string,
  rawLabel?: string,
): string {
  return lookup5(
    locale,
    `cluster.${endpointId}.${clusterId}.label`,
    `cluster.${clusterId}.label`,
    rawLabel,
    clusterId,
  );
}
