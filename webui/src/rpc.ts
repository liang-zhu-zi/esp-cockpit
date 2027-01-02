import type {
  SubscriptionReportParams,
  SubscriptionTerminatedParams,
} from './types';

export const DEFAULT_RPC_TIMEOUT_MS = 15_000;
export const AUTH_LOGIN_TIMEOUT_MS = 45_000;
export const AUTH_PW_CHANGE_TIMEOUT_MS = 60_000;

export class RpcClientError extends Error {
  readonly code: number;
  readonly httpStatus: number;
  readonly isTimeout: boolean;
  readonly isNetwork: boolean;

  constructor(
    message: string,
    opts: { code?: number; httpStatus?: number; isTimeout?: boolean; isNetwork?: boolean } = {},
  ) {
    super(message);
    this.name = 'RpcClientError';
    this.code = opts.code ?? -32000;
    this.httpStatus = opts.httpStatus ?? 200;
    this.isTimeout = opts.isTimeout ?? false;
    this.isNetwork = opts.isNetwork ?? false;
  }
}

export function getMethodTimeoutMs(method: string): number {
  if (method === 'esp_cockpit.auth.password.change') {
    return AUTH_PW_CHANGE_TIMEOUT_MS;
  }
  if (method === 'esp_cockpit.auth.login' || method === 'esp_cockpit.auth.initialize') {
    return AUTH_LOGIN_TIMEOUT_MS;
  }
  return DEFAULT_RPC_TIMEOUT_MS;
}

export interface RpcSessionHandlers {
  onUnauthorized?: () => void;
}

/**
 * Memory-only JSON-RPC 2.0 client.
 * Session cookies are HttpOnly/Secure/SameSite=Strict; csrfToken lives strictly in JS memory.
 */
export class RpcClient {
  private csrfToken: string | null = null;
  private nextId = 1;
  private handlers: RpcSessionHandlers = {};

  setHandlers(handlers: RpcSessionHandlers): void {
    this.handlers = handlers;
  }

  setCsrfToken(token: string | null): void {
    this.csrfToken = token && token.length > 0 ? token : null;
  }

  getCsrfToken(): string | null {
    return this.csrfToken;
  }

  clearSession(): void {
    this.csrfToken = null;
  }

  async call<T>(
    method: string,
    params?: Record<string, unknown>,
    opts: { timeoutMs?: number; suppressUnauthorized?: boolean } = {},
  ): Promise<T> {
    const id = String(this.nextId++);
    const bodyObj: Record<string, unknown> = {
      jsonrpc: '2.0',
      id,
      method,
    };
    if (params !== undefined) {
      bodyObj.params = params;
    }

    const headers: Record<string, string> = {
      'Content-Type': 'application/json',
    };
    if (this.csrfToken !== null) {
      headers['X-CSRF-Token'] = this.csrfToken;
    }

    const timeoutMs = opts.timeoutMs ?? getMethodTimeoutMs(method);
    const controller = new AbortController();
    const timer = setTimeout(() => controller.abort(), timeoutMs);

    let resp: Response;
    try {
      resp = await fetch('/rpc', {
        method: 'POST',
        credentials: 'same-origin',
        headers,
        body: JSON.stringify(bodyObj),
        signal: controller.signal,
      });
    } catch (err) {
      clearTimeout(timer);
      if (err instanceof DOMException && err.name === 'AbortError') {
        throw new RpcClientError('Request timed out', { isTimeout: true });
      }
      throw new RpcClientError('Network error', { isNetwork: true });
    }
    clearTimeout(timer);

    if (resp.status === 401) {
      this.clearSession();
      if (!opts.suppressUnauthorized) {
        this.handlers.onUnauthorized?.();
      }
      throw new RpcClientError('Unauthorized', { httpStatus: 401, code: 401 });
    }

    if (!resp.ok) {
      let msg = `HTTP ${resp.status}`;
      try {
        const text = await resp.text();
        if (text) {
          const parsed = JSON.parse(text) as { error?: { message?: string; code?: number } };
          if (parsed.error?.message) {
            msg = parsed.error.message;
          }
          throw new RpcClientError(msg, { httpStatus: resp.status, code: parsed.error?.code ?? resp.status });
        }
      } catch (e) {
        if (e instanceof RpcClientError) throw e;
      }
      throw new RpcClientError(msg, { httpStatus: resp.status, code: resp.status });
    }

    const payload = (await resp.json()) as {
      result?: T;
      error?: { code: number; message: string };
    };
    if (payload.error) {
      throw new RpcClientError(payload.error.message || 'RPC error', {
        code: payload.error.code,
        httpStatus: 200,
      });
    }
    return payload.result as T;
  }
}

export interface WsClientHandlers {
  onOpen?: (isReconnect: boolean) => void;
  onClose?: (code: number) => void;
  onAuthRevoked?: () => void;
  onReport?: (params: SubscriptionReportParams) => void;
  onTerminated?: (params: SubscriptionTerminatedParams) => void;
}

interface PendingWsReq {
  resolve: (val: unknown) => void;
  reject: (err: RpcClientError) => void;
  timer: ReturnType<typeof setTimeout>;
}

/**
 * WebSocket JSON-RPC client handling 4401 (no reconnect), 1012 (TLS reload reconnect),
 * and bounded exponential backoff.
 */
export class WsClient {
  private ws: WebSocket | null = null;
  private closedByApp = false;
  private hasConnectedOnce = false;
  private backoffMs = 500;
  private reconnectTimer: ReturnType<typeof setTimeout> | null = null;
  private nextId = 1;
  private pending = new Map<string, PendingWsReq>();
  private handlers: WsClientHandlers;

  constructor(handlers: WsClientHandlers) {
    this.handlers = handlers;
  }

  connect(): void {
    this.closedByApp = false;
    this.clearReconnectTimer();
    this.openSocket();
  }

  disconnect(): void {
    this.closedByApp = true;
    this.hasConnectedOnce = false;
    this.backoffMs = 500;
    this.clearReconnectTimer();
    this.rejectAllPending(new RpcClientError('WebSocket disconnected', { isNetwork: true }));
    if (this.ws) {
      try {
        this.ws.close(1000, 'client_disconnect');
      } catch {
        // Ignore close errors on torn-down sockets.
      }
      this.ws = null;
    }
  }

  isOpen(): boolean {
    return this.ws !== null && this.ws.readyState === WebSocket.OPEN;
  }

  call<T>(method: string, params?: Record<string, unknown>, timeoutMs = DEFAULT_RPC_TIMEOUT_MS): Promise<T> {
    if (!this.ws || this.ws.readyState !== WebSocket.OPEN) {
      return Promise.reject(new RpcClientError('WebSocket not connected', { isNetwork: true }));
    }
    const id = `ws-${this.nextId++}`;
    const frame: Record<string, unknown> = {
      jsonrpc: '2.0',
      id,
      method,
    };
    if (params !== undefined) {
      frame.params = params;
    }
    return new Promise<T>((resolve, reject) => {
      const timer = setTimeout(() => {
        this.pending.delete(id);
        reject(new RpcClientError('WebSocket RPC timed out', { isTimeout: true }));
      }, timeoutMs);
      this.pending.set(id, {
        resolve: (v) => resolve(v as T),
        reject,
        timer,
      });
      this.ws!.send(JSON.stringify(frame));
    });
  }

  private openSocket(): void {
    /* Close and detach any previous socket so its late events cannot race with the new one. */
    if (this.ws) {
      const prev = this.ws;
      this.ws = null;
      try {
        prev.close(1000, 'reconnect');
      } catch {
        // Ignore close errors on torn-down sockets.
      }
    }
    const proto = window.location.protocol === 'https:' ? 'wss:' : 'ws:';
    const url = `${proto}//${window.location.host}/rpc/ws`;
    let socket: WebSocket;
    try {
      socket = new WebSocket(url);
    } catch {
      this.scheduleReconnect();
      return;
    }
    this.ws = socket;

    socket.addEventListener('open', () => {
      if (this.ws !== socket) return;
      const isReconnect = this.hasConnectedOnce;
      this.hasConnectedOnce = true;
      this.backoffMs = 500;
      this.handlers.onOpen?.(isReconnect);
    });

    socket.addEventListener('message', (ev) => {
      if (this.ws !== socket) return;
      if (typeof ev.data !== 'string') return;
      let msg: Record<string, unknown>;
      try {
        msg = JSON.parse(ev.data) as Record<string, unknown>;
      } catch {
        return;
      }

      if (typeof msg.id === 'string' && this.pending.has(msg.id)) {
        const entry = this.pending.get(msg.id)!;
        this.pending.delete(msg.id);
        clearTimeout(entry.timer);
        if (msg.error && typeof msg.error === 'object') {
          const eo = msg.error as { code?: number; message?: string };
          entry.reject(new RpcClientError(eo.message ?? 'WS RPC error', { code: eo.code ?? -32000 }));
        } else {
          entry.resolve(msg.result);
        }
        return;
      }

      if (msg.method === 'esp_cockpit.subscription.report' && msg.params) {
        this.handlers.onReport?.(msg.params as SubscriptionReportParams);
      } else if (msg.method === 'esp_cockpit.subscription.terminated' && msg.params) {
        this.handlers.onTerminated?.(msg.params as SubscriptionTerminatedParams);
      }
    });

    socket.addEventListener('close', (ev) => {
      if (this.ws !== socket) return;
      this.ws = null;
      this.rejectAllPending(new RpcClientError(`WebSocket closed (${ev.code})`, { isNetwork: true }));
      this.handlers.onClose?.(ev.code);

      // Close code 4401 indicates session revocation/logout/factory reset: never auto-reconnect.
      if (ev.code === 4401) {
        this.closedByApp = true;
        this.clearReconnectTimer();
        this.handlers.onAuthRevoked?.();
        return;
      }
      if (!this.closedByApp) {
        this.scheduleReconnect();
      }
    });

    socket.addEventListener('error', () => {
      // Close event handles teardown and reconnection.
    });
  }

  private scheduleReconnect(): void {
    this.clearReconnectTimer();
    const delay = this.backoffMs;
    this.backoffMs = Math.min(5000, this.backoffMs * 2);
    this.reconnectTimer = setTimeout(() => {
      if (!this.closedByApp) {
        this.openSocket();
      }
    }, delay);
  }

  private clearReconnectTimer(): void {
    if (this.reconnectTimer !== null) {
      clearTimeout(this.reconnectTimer);
      this.reconnectTimer = null;
    }
  }

  private rejectAllPending(err: RpcClientError): void {
    for (const entry of this.pending.values()) {
      clearTimeout(entry.timer);
      entry.reject(err);
    }
    this.pending.clear();
  }
}
