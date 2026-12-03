import { createEffect, createSignal, onCleanup, Show, type Component } from 'solid-js';
import { t, tf } from '../i18n';
import { TabShell } from '../components/layout/TabShell';
import { PageHeader } from '../components/ui/PageHeader';
import { Section } from '../components/ui/Section';
import { Button } from '../components/ui/Button';
import { Switch } from '../components/ui/Switch';

const QUALITY_OPTIONS = [30, 60, 80, 90];
const AUTO_REFRESH_MS = 2000;

export const ScreenPage: Component = () => {
  const [quality, setQuality] = createSignal(60);
  const [auto, setAuto] = createSignal(false);
  const [nonce, setNonce] = createSignal(Date.now());
  const [failed, setFailed] = createSignal(false);
  const [capturedAt, setCapturedAt] = createSignal<Date | null>(null);
  const [capturing, setCapturing] = createSignal(false);

  const src = () => `/api/screen.jpg?q=${quality()}&t=${nonce()}`;

  const refresh = () => {
    if (capturing()) return;
    const next = Date.now();
    setFailed(false);
    setCapturing(true);
    setNonce(next === nonce() ? next + 1 : next);
  };

  createEffect(() => {
    if (!auto()) return;
    const timer = window.setInterval(refresh, AUTO_REFRESH_MS);
    onCleanup(() => window.clearInterval(timer));
  });

  return (
    <TabShell>
      <PageHeader
        title={t('navScreen') as string}
        description={t('screenSubtitle') as string}
        actions={
          <>
            <Button size="sm" variant="secondary" onClick={refresh} disabled={capturing()}>
              {capturing() ? t('screenCapturing') : t('screenRefresh')}
            </Button>
            <Button
              size="sm"
              variant="secondary"
              onClick={() => window.open(src(), '_blank', 'noopener')}
            >
              {t('screenOpen')}
            </Button>
          </>
        }
      />
      <Section title={t('navScreen')} note={t('screenHint')}>
        <div class="flex flex-wrap items-center gap-4 pb-3">
          <label class="flex items-center gap-2 text-[0.82rem] text-[var(--color-text-secondary)]">
            <span>{t('screenQuality')}</span>
            <select
              class="rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)] bg-white/5 px-2 py-1 text-[0.82rem] text-[var(--color-text-primary)]"
              value={quality()}
              onChange={(event) => {
                setQuality(Number(event.currentTarget.value));
                refresh();
              }}
            >
              {QUALITY_OPTIONS.map((value) => (
                <option value={value}>{value}</option>
              ))}
            </select>
          </label>
          <Switch
            checked={auto()}
            onChange={(checked) => {
              setAuto(checked);
              if (checked) refresh();
            }}
            label={t('screenAuto') as string}
            hint={t('screenAutoHint') as string}
          />
        </div>
        <div class="rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-black/50 p-2">
          <Show
            when={!failed()}
            fallback={
              <div class="py-16 text-center text-[0.85rem] text-[var(--color-text-muted)]">
                {t('screenUnavailable')}
              </div>
            }
          >
            <img
              src={src()}
              alt={t('navScreen') as string}
              class="w-full h-auto rounded-[var(--radius-sm)]"
              onLoad={() => {
                setFailed(false);
                setCapturing(false);
                setCapturedAt(new Date());
              }}
              onError={() => {
                setCapturing(false);
                setFailed(true);
              }}
            />
          </Show>
        </div>
        <Show when={capturedAt()}>
          {(time) => (
            <p class="mt-2 mb-0 text-[0.72rem] text-[var(--color-text-muted)]">
              {tf('screenCapturedAt', { time: time().toLocaleTimeString() })}
            </p>
          )}
        </Show>
      </Section>
    </TabShell>
  );
};
