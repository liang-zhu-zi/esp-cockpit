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

declare module 'node:fs' {
  const fs: {
    existsSync(path: string): boolean;
    readFileSync(path: string): unknown;
  };
  export default fs;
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
