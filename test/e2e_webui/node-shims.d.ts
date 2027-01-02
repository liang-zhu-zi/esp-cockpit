// Minimal ambient declarations so `tsc --noEmit` checks L3 Playwright specs
// without requiring `@types/node` as an extra dependency.
declare const process: {
  env: Record<string, string | undefined>;
};

declare module 'node:child_process' {
  export function execFileSync(
    file: string,
    args?: readonly string[],
    options?: { input?: string; encoding?: string; timeout?: number },
  ): string;
}

declare const Buffer: {
  from(data: readonly number[] | string, encoding?: string): { toString(enc?: string): string };
  concat(list: readonly unknown[]): { toString(enc?: string): string };
};

declare module 'node:crypto' {
  export function createHash(alg: string): {
    update(data: string, enc?: string): { digest(enc: string): string };
  };
}

declare module 'node:fs' {
  export function readFileSync(path: string, enc: 'utf8'): string;
  const fs: {
    existsSync(path: string): boolean;
    readFileSync(path: string): unknown;
  };
  export default fs;
}

declare module 'node:http' {
  export interface IncomingMessage {
    method?: string;
    url?: string;
    on(event: string, listener: (arg: unknown) => void): this;
  }
  export interface ServerResponse {
    writeHead(status: number, headers?: Record<string, string>): this;
    end(body?: string): void;
  }
  export interface Server {
    listen(port: number, host: string, cb?: () => void): this;
    address(): unknown;
    close(cb?: () => void): void;
  }
  export function createServer(
    handler: (req: IncomingMessage, res: ServerResponse) => void | Promise<void>,
  ): Server;
}

declare module 'node:net' {
  export interface AddressInfo {
    port: number;
  }
}

declare module 'node:path' {
  const path: {
    join(...paths: string[]): string;
    resolve(...paths: string[]): string;
    dirname(p: string): string;
  };
  export default path;
}

declare module 'node:tls' {
  interface TlsSocket {
    authorized: boolean;
    authorizationError: Error;
    getPeerCertificate(): { serialNumber: string; subject?: { CN?: string } };
    end(): void;
    destroy(): void;
    on(event: 'error', listener: (err: Error) => void): this;
  }
  const tls: {
    connect(
      options: {
        host: string;
        port: number;
        servername: string;
        ca: unknown;
        rejectUnauthorized: boolean;
        timeout: number;
      },
      cb: () => void,
    ): TlsSocket;
  };
  export default tls;
}

declare module 'node:url' {
  export function fileURLToPath(url: string): string;
}
