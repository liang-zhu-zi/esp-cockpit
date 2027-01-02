import { useState } from 'preact/hooks';
import { translate, type Locale } from '../i18n';
import { RpcClient, RpcClientError } from '../rpc';
import type { AuthInitOrLoginResult } from '../types';
import { validatePasswordPolicy } from '../validation';

interface InitWaitingProps {
  locale: Locale;
  notice?: string | null;
  onRefresh: () => void;
}

export function InitWaitingView({ locale, notice, onRefresh }: InitWaitingProps) {
  const t = (k: string) => translate(locale, k);
  return (
    <section class="card auth-card" aria-labelledby="init-wait-title">
      <h2 id="init-wait-title">{t('auth.initWaitTitle')}</h2>
      <p class="muted">{t('auth.initWaitDesc')}</p>
      {notice && <div class="alert alert-warn" role="status">{notice}</div>}
      <div class="actions">
        <button type="button" class="btn btn-primary" onClick={onRefresh}>
          {t('app.refresh')}
        </button>
      </div>
    </section>
  );
}

interface AuthFormProps {
  locale: Locale;
  rpc: RpcClient;
  notice?: string | null;
  onAuthenticated: (csrfToken: string) => Promise<void>;
  onInitUnavailable?: (notice?: string) => void;
}

export function InitFormView({
  locale,
  rpc,
  notice,
  onAuthenticated,
  onInitUnavailable,
}: AuthFormProps) {
  const t = (k: string) => translate(locale, k);
  const [password, setPassword] = useState('');
  const [confirm, setConfirm] = useState('');
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState<string | null>(null);

  const handleSubmit = async (ev: Event) => {
    ev.preventDefault();
    setError(null);
    if (password.length === 0 || password !== confirm) {
      setError(t('auth.passwordMismatch'));
      return;
    }
    const policy = validatePasswordPolicy(password);
    if (policy === 'ascii') {
      setError(t('auth.passwordPolicyAscii'));
      return;
    }
    if (policy === 'length') {
      setError(t('auth.passwordPolicyLength'));
      return;
    }
    setBusy(true);
    try {
      const res = await rpc.call<AuthInitOrLoginResult>(
        'esp_cockpit.auth.initialize',
        { password },
        { suppressUnauthorized: true },
      );
      await onAuthenticated(res.csrfToken);
      setPassword('');
      setConfirm('');
    } catch (err) {
      if (err instanceof RpcClientError) {
        if (err.httpStatus === 429 || err.code === -32007) {
          setError(t('auth.rateLimited'));
        } else if (err.code === -32602) {
          setError(t('auth.weakPassword'));
        } else if (err.code === -32008) {
          const msg = t('auth.initUnavailable');
          setError(msg);
          onInitUnavailable?.(msg);
        } else if (err.isTimeout) {
          setError(t('auth.timeout'));
        } else {
          setError(err.message || t('auth.networkError'));
        }
      } else {
        setError(t('auth.networkError'));
      }
    } finally {
      setBusy(false);
    }
  };

  return (
    <section class="card auth-card" aria-labelledby="init-form-title">
      <h2 id="init-form-title">{t('auth.initTitle')}</h2>
      <p class="muted">{t('auth.initDesc')}</p>
      {notice && <div class="alert alert-warn" role="status">{notice}</div>}
      {error && <div class="alert alert-error" role="alert" id="init-error">{error}</div>}
      <form onSubmit={handleSubmit} class="stack">
        <div class="field">
          <label for="init-pw">{t('auth.password')}</label>
          <input
            id="init-pw"
            type="password"
            autocomplete="new-password"
            required
            value={password}
            disabled={busy}
            aria-invalid={error ? 'true' : undefined}
            aria-describedby={error ? 'init-pw-hint init-error' : 'init-pw-hint'}
            onInput={(e) => setPassword((e.target as HTMLInputElement).value)}
          />
          <p class="small muted" id="init-pw-hint">{t('auth.passwordPolicyHint')}</p>
        </div>
        <div class="field">
          <label for="init-pw-confirm">{t('auth.confirmPassword')}</label>
          <input
            id="init-pw-confirm"
            type="password"
            autocomplete="new-password"
            required
            value={confirm}
            disabled={busy}
            aria-invalid={error ? 'true' : undefined}
            aria-describedby={error ? 'init-error' : undefined}
            onInput={(e) => setConfirm((e.target as HTMLInputElement).value)}
          />
        </div>
        <div class="actions">
          <button type="submit" class="btn btn-primary" disabled={busy}>
            {busy ? t('auth.submitting') : t('auth.submitInit')}
          </button>
        </div>
      </form>
    </section>
  );
}

export function LoginView({ locale, rpc, notice, onAuthenticated, onInitUnavailable }: AuthFormProps) {
  const t = (k: string) => translate(locale, k);
  const [password, setPassword] = useState('');
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState<string | null>(null);

  const handleSubmit = async (ev: Event) => {
    ev.preventDefault();
    setError(null);
    setBusy(true);
    try {
      const res = await rpc.call<AuthInitOrLoginResult>(
        'esp_cockpit.auth.login',
        { password },
        { suppressUnauthorized: true },
      );
      await onAuthenticated(res.csrfToken);
      setPassword('');
    } catch (err) {
      if (err instanceof RpcClientError) {
        if (err.httpStatus === 429 || err.code === -32007) {
          setError(t('auth.rateLimited'));
        } else if (err.code === -32001) {
          setError(t('auth.invalidCredentials'));
        } else if (err.code === -32008) {
          onInitUnavailable?.();
        } else if (err.isTimeout) {
          setError(t('auth.timeout'));
        } else {
          setError(err.message || t('auth.networkError'));
        }
      } else {
        setError(t('auth.networkError'));
      }
    } finally {
      setBusy(false);
    }
  };

  return (
    <section class="card auth-card" aria-labelledby="login-title">
      <h2 id="login-title">{t('auth.loginTitle')}</h2>
      <p class="muted">{t('auth.loginDesc')}</p>
      {notice && <div class="alert alert-warn" role="status">{notice}</div>}
      {error && <div class="alert alert-error" role="alert" id="login-error">{error}</div>}
      <form onSubmit={handleSubmit} class="stack">
        <div class="field">
          <label for="login-pw">{t('auth.password')}</label>
          <input
            id="login-pw"
            type="password"
            autocomplete="current-password"
            required
            value={password}
            disabled={busy}
            aria-invalid={error ? 'true' : undefined}
            aria-describedby={error ? 'login-error' : undefined}
            onInput={(e) => setPassword((e.target as HTMLInputElement).value)}
          />
        </div>
        <div class="actions">
          <button type="submit" class="btn btn-primary" disabled={busy}>
            {busy ? t('auth.submitting') : t('auth.submitLogin')}
          </button>
        </div>
      </form>
    </section>
  );
}
