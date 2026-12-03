import {
  AlertTriangle,
  Download,
  ExternalLink,
  Package,
  RefreshCw,
  Search,
  Trash2,
} from 'lucide-solid';
import {
  createEffect,
  createMemo,
  createSignal,
  For,
  onCleanup,
  onMount,
  Show,
  type Component,
} from 'solid-js';

import { t, tf } from '../i18n';
import {
  fetchAppCatalog,
  fetchAppInstallStatus,
  fetchInstalledApps,
  removeApp,
  startAppInstall,
  type AppCatalogEntry,
  type InstalledApp,
} from '../api/client';
import { TabShell } from '../components/layout/TabShell';
import { Banner } from '../components/ui/Banner';
import { Button } from '../components/ui/Button';
import { Modal } from '../components/ui/Modal';
import { PageHeader } from '../components/ui/PageHeader';
import { pushToast } from '../state/toast';

const APPSTORE_RAW_BASE = 'https://skills-lab.esp-claw.com/raw/apps';
const SIMULATOR_BASE = 'https://simulator.esp-claw.com/';
const SKILLS_LAB_BASE = 'https://skills-lab.esp-claw.com/';

type FilterMode = 'all' | 'previewable' | 'installed';
type InstallPhase = 'idle' | 'starting' | 'running' | 'done' | 'failed';

function appTitle(app: AppCatalogEntry) {
  return app.title || app.name || app.id;
}

function appDescription(app: AppCatalogEntry) {
  return app.description || '';
}

function appCategories(app: AppCatalogEntry) {
  return (app.metadata?.category ?? []).map((item) => item.toLowerCase());
}

function categoryLabel(category: string) {
  switch (category) {
    case 'game':
      return t('appsCategoryGame');
    case 'tool':
      return t('appsCategoryTool');
    case 'utility':
      return t('appsCategoryUtility');
    case 'media':
      return t('appsCategoryMedia');
    case 'ai':
      return t('appsCategoryAI');
    case 'ui':
      return t('appsCategoryUI');
    case 'hardware':
      return t('appsCategoryHardware');
    default:
      return category || t('appsCategoryOther');
  }
}

function formatSize(bytes?: number) {
  if (!bytes || bytes <= 0) return '';
  if (bytes < 1024) return `${bytes} B`;
  if (bytes < 1024 * 1024) return `${(bytes / 1024).toFixed(1)} KB`;
  return `${(bytes / (1024 * 1024)).toFixed(1)} MB`;
}

function iconUrl(app: AppCatalogEntry) {
  const icon = app.icon?.replace(/^\/+/, '');
  if (!icon) return null;
  const path = icon.split('/').map((part) => encodeURIComponent(part)).join('/');
  return `${APPSTORE_RAW_BASE}/${encodeURIComponent(app.id)}/${path}`;
}

function previewUrl(app: AppCatalogEntry) {
  return `${SIMULATOR_BASE}?repo=skills-lab&ref=main&app=apps/${encodeURIComponent(app.id)}/launcher.json`;
}

function externalUrl(app: AppCatalogEntry) {
  return `${SKILLS_LAB_BASE}zh-cn/app/${encodeURIComponent(app.id)}`;
}

const AppsPage: Component = () => {
  const [catalog, setCatalog] = createSignal<AppCatalogEntry[]>([]);
  const [installed, setInstalled] = createSignal<InstalledApp[]>([]);
  const [catalogLoading, setCatalogLoading] = createSignal(true);
  const [catalogError, setCatalogError] = createSignal<string | null>(null);
  const [filter, setFilter] = createSignal<FilterMode>('all');
  const [category, setCategory] = createSignal('all');
  const [query, setQuery] = createSignal('');
  const [selected, setSelected] = createSignal<AppCatalogEntry | null>(null);
  const [failedIcons, setFailedIcons] = createSignal<Record<string, boolean>>({});
  const [removing, setRemoving] = createSignal<string | null>(null);
  const [installJob, setInstallJob] = createSignal<string | null>(null);
  const [installTarget, setInstallTarget] = createSignal<string | null>(null);
  const [installPhase, setInstallPhase] = createSignal<InstallPhase>('idle');
  const [installError, setInstallError] = createSignal<string | null>(null);

  const installedById = createMemo(() => {
    const map: Record<string, InstalledApp> = {};
    for (const app of installed()) map[app.id] = app;
    return map;
  });

  const categories = createMemo(() => {
    const values = new Set<string>();
    for (const app of catalog()) {
      for (const item of appCategories(app)) values.add(item);
    }
    return Array.from(values).sort();
  });

  const filtered = createMemo(() => {
    const needle = query().trim().toLowerCase();
    const selectedCategory = category();
    return catalog()
      .filter((app) => {
        if (filter() === 'previewable' && !app.simulator) return false;
        if (filter() === 'installed' && !installedById()[app.id]) return false;
        if (selectedCategory !== 'all' && !appCategories(app).includes(selectedCategory)) {
          return false;
        }
        if (!needle) return true;
        const haystack = [
          app.id,
          app.title,
          app.name,
          app.description,
          app.author,
          ...(app.metadata?.tags ?? []),
          ...(app.metadata?.category ?? []),
        ]
          .filter(Boolean)
          .join(' ')
          .toLowerCase();
        return haystack.includes(needle);
      })
      .sort((a, b) => {
        if (Boolean(b.featured) !== Boolean(a.featured)) {
          return Number(Boolean(b.featured)) - Number(Boolean(a.featured));
        }
        return appTitle(a).localeCompare(appTitle(b));
      });
  });

  const installBusy = () =>
    installPhase() === 'starting' || installPhase() === 'running';

  const loadCatalog = async (refresh = false) => {
    setCatalogLoading(true);
    setCatalogError(null);
    try {
      const data = await fetchAppCatalog(refresh);
      if (!Array.isArray(data)) throw new Error(t('appsLoadError'));
      setCatalog(data);
    } catch (err) {
      setCatalogError((err as Error).message || t('appsLoadError'));
    } finally {
      setCatalogLoading(false);
    }
  };

  const loadInstalled = async () => {
    try {
      const data = await fetchInstalledApps();
      setInstalled(data.items ?? []);
    } catch {
      /* The catalog is still usable when the registry is not ready. */
    }
  };

  onMount(() => {
    void loadCatalog();
    void loadInstalled();
  });

  createEffect(() => {
    const job = installJob();
    if (!job) return;
    let active = true;
    let inFlight = false;

    const stop = (error?: string) => {
      if (error) {
        setInstallPhase('failed');
        setInstallError(error);
      }
      setInstallJob(null);
    };

    const tick = async () => {
      if (!active || inFlight) return;
      inFlight = true;
      try {
        const status = await fetchAppInstallStatus(job);
        if (!active) return;
        if (status.status === 'done') {
          setInstallPhase('done');
          setInstallError(null);
          setInstallJob(null);
          setInstallTarget(null);
          pushToast(t('appsInstallDone'), 'success');
          void loadInstalled();
        } else if (
          status.status === 'failed' ||
          status.status === 'timeout' ||
          status.status === 'stopped'
        ) {
          stop(status.error || t('appsInstallFailed'));
          pushToast(status.error || t('appsInstallFailed'), 'error', 4500);
        } else if (status.status === 'queued' || status.status === 'running') {
          setInstallPhase('running');
        }
      } catch (err) {
        if (!active) return;
        const message = (err as Error).message || '';
        if (message.includes('404') || message.toLowerCase().includes('not found')) {
          stop(t('appsJobLost'));
        }
      } finally {
        inFlight = false;
      }
    };

    void tick();
    const timer = window.setInterval(tick, 1000);
    onCleanup(() => {
      active = false;
      window.clearInterval(timer);
    });
  });

  const beginInstall = async (app: AppCatalogEntry) => {
    if (installBusy()) return;
    setInstallTarget(app.id);
    setInstallPhase('starting');
    setInstallError(null);
    try {
      const result = await startAppInstall(app.id, Math.max(0, Math.round(app.totalSize ?? 0)));
      setInstallJob(result.job);
      setInstallPhase('running');
    } catch (err) {
      setInstallPhase('failed');
      setInstallError((err as Error).message || t('appsInstallFailed'));
    }
  };

  const handleRemove = async (app: AppCatalogEntry) => {
    const name = appTitle(app);
    if (!window.confirm(tf('appsUninstallConfirm', { name }))) return;
    setRemoving(app.id);
    try {
      await removeApp(app.id);
      pushToast(t('appsRemoveDone'), 'success');
      await loadInstalled();
    } catch (err) {
      pushToast((err as Error).message || t('appsRemoveFailed'), 'error', 4500);
    } finally {
      setRemoving(null);
    }
  };

  const markIconFailed = (id: string) => {
    setFailedIcons((current) => ({ ...current, [id]: true }));
  };

  const renderIcon = (app: AppCatalogEntry, sizeClass = 'w-12 h-12') => (
    <div
      class={`${sizeClass} shrink-0 rounded-[var(--radius-md)] overflow-hidden bg-white/[0.04] border border-[var(--color-border-subtle)] flex items-center justify-center text-[var(--color-text-muted)] font-semibold`}
    >
      <Show
        when={!failedIcons()[app.id] && iconUrl(app)}
        fallback={<span>{appTitle(app).slice(0, 1).toUpperCase()}</span>}
      >
        {(src) => (
          <img
            src={src()}
            alt=""
            class="w-full h-full object-cover"
            loading="lazy"
            onError={() => markIconFailed(app.id)}
          />
        )}
      </Show>
    </div>
  );

  const renderInstallControl = (app: AppCatalogEntry) => {
    const entry = installedById()[app.id];
    if (entry?.builtin) {
      return (
        <Button size="sm" disabled>
          <Package class="w-3.5 h-3.5" />
          {t('appsBuiltin')}
        </Button>
      );
    }
    if (entry?.installed) {
      return (
        <Button
          size="sm"
          variant="danger-ghost"
          disabled={removing() === app.id}
          onClick={() => void handleRemove(app)}
        >
          <Trash2 class="w-3.5 h-3.5" />
          {removing() === app.id ? t('appsInstalling') : t('appsUninstall')}
        </Button>
      );
    }
    return (
      <Button
        size="sm"
        variant="primary"
        disabled={installBusy()}
        onClick={() => void beginInstall(app)}
      >
        <Download class="w-3.5 h-3.5" />
        {installTarget() === app.id && installBusy() ? t('appsInstalling') : t('appsInstall')}
      </Button>
    );
  };

  const detailApp = () => selected();

  return (
    <TabShell>
      <PageHeader
        title={t('navApps')}
        description={t('appsSubtitle')}
        actions={
          <Button
            size="sm"
            disabled={catalogLoading()}
            onClick={() => {
              void loadCatalog(true);
              void loadInstalled();
            }}
          >
            <RefreshCw class={`w-3.5 h-3.5 ${catalogLoading() ? 'animate-spin' : ''}`} />
            {catalogLoading() ? t('appsRefreshing') : t('appsRefresh')}
          </Button>
        }
      />
      <div class="p-5 flex flex-col gap-4">
        <Show when={catalogError()}>
          <Banner kind="error">
            <div class="flex flex-col gap-1">
              <span>{catalogError()}</span>
              <span class="text-[0.75rem] opacity-80">{t('appsCatalogHint')}</span>
            </div>
          </Banner>
        </Show>

        <div class="flex flex-wrap items-center gap-2">
          <label class="relative flex-1 min-w-[220px] max-w-md">
            <Search class="absolute left-3 top-1/2 -translate-y-1/2 w-3.5 h-3.5 text-[var(--color-text-muted)]" />
            <input
              value={query()}
              onInput={(event) => setQuery(event.currentTarget.value)}
              placeholder={t('appsSearchPlaceholder')}
              class="w-full pl-8 pr-3 py-2 rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)] bg-black/10 text-sm text-[var(--color-text-primary)] outline-none focus:border-[var(--color-border-accent)]"
            />
          </label>
          <div class="flex flex-wrap gap-1.5">
            <Button size="xs" active={filter() === 'all'} onClick={() => setFilter('all')}>
              {t('appsFilterAll')}
            </Button>
            <Button
              size="xs"
              active={filter() === 'previewable'}
              onClick={() => setFilter('previewable')}
            >
              {t('appsFilterPreviewable')}
            </Button>
            <Button
              size="xs"
              active={filter() === 'installed'}
              onClick={() => setFilter('installed')}
            >
              {t('appsFilterInstalled')}
            </Button>
          </div>
          <select
            value={category()}
            onChange={(event) => setCategory(event.currentTarget.value)}
            class="px-3 py-2 rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-card)] text-sm text-[var(--color-text-primary)] outline-none"
          >
            <option value="all">{t('appsCategoryAll')}</option>
            <For each={categories()}>
              {(item) => <option value={item}>{categoryLabel(item)}</option>}
            </For>
          </select>
          <span class="text-[0.75rem] text-[var(--color-text-muted)] ml-auto">
            {tf('appsCount', { count: filtered().length })}
          </span>
        </div>

        <Show when={catalogLoading() && catalog().length === 0}>
          <div class="py-12 text-center text-[var(--color-text-muted)]">{t('appsLoading')}</div>
        </Show>

        <Show when={!catalogLoading() && filtered().length === 0}>
          <div class="py-12 text-center text-[var(--color-text-muted)]">{t('appsEmpty')}</div>
        </Show>

        <div class="grid grid-cols-1 md:grid-cols-2 xl:grid-cols-3 gap-3">
          <For each={filtered()}>
            {(app) => {
              const entry = () => installedById()[app.id];
              return (
                <article class="rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-white/[0.02] p-4 flex flex-col gap-3 hover:border-[var(--color-border-strong)] transition">
                  <div class="flex items-start gap-3 min-w-0">
                    {renderIcon(app)}
                    <div class="min-w-0 flex-1">
                      <div class="flex items-start justify-between gap-2">
                        <h3 class="text-sm font-semibold text-[var(--color-text-primary)] m-0 truncate">
                          {appTitle(app)}
                        </h3>
                        <Show when={app.simulator}>
                          <span class="shrink-0 text-[0.65rem] px-1.5 py-0.5 rounded bg-[var(--color-green-dim)] text-[var(--color-green)]">
                            {t('appsPreview')}
                          </span>
                        </Show>
                      </div>
                      <p class="text-[0.78rem] text-[var(--color-text-muted)] m-0 mt-1 line-clamp-2 min-h-[2.4em]">
                        {appDescription(app)}
                      </p>
                    </div>
                  </div>
                  <div class="flex flex-wrap items-center gap-1.5 text-[0.68rem] text-[var(--color-text-muted)]">
                    <For each={appCategories(app)}>
                      {(item) => (
                        <span class="px-1.5 py-0.5 rounded bg-white/[0.04]">
                          {categoryLabel(item)}
                        </span>
                      )}
                    </For>
                    <Show when={formatSize(app.totalSize)}>
                      <span>{formatSize(app.totalSize)}</span>
                    </Show>
                    <Show when={entry()?.builtin}>
                      <span class="text-[var(--color-text-secondary)]">{t('appsBuiltin')}</span>
                    </Show>
                    <Show when={entry()?.installed}>
                      <span class="text-[var(--color-green)]">{t('appsInstalled')}</span>
                    </Show>
                  </div>
                  <div class="flex items-center gap-2 mt-auto">
                    <Button size="sm" onClick={() => setSelected(app)}>
                      {app.simulator ? t('appsPreview') : t('appsDetails')}
                    </Button>
                    {renderInstallControl(app)}
                  </div>
                  <Show when={installTarget() === app.id && installError()}>
                    <p class="text-[0.72rem] text-[var(--color-danger)] m-0">
                      {installError()}
                    </p>
                  </Show>
                </article>
              );
            }}
          </For>
        </div>

        <p class="text-[0.72rem] text-[var(--color-text-muted)] m-0">{t('appsCatalogHint')}</p>
      </div>

      <Modal
        open={Boolean(detailApp())}
        onClose={() => setSelected(null)}
        title={detailApp() ? appTitle(detailApp()!) : ''}
        subtitle={
          detailApp()
            ? appCategories(detailApp()!).map(categoryLabel).join(' · ')
            : undefined
        }
        widthClass="w-full max-w-5xl max-h-[calc(100vh-2rem)]"
        actions={
          <>
            <Show when={detailApp()}>
              {(app) => (
                <>
                  <a
                    href={externalUrl(app())}
                    target="_blank"
                    rel="noreferrer"
                    class="inline-flex items-center gap-1.5 text-[0.8rem] text-[var(--color-text-secondary)] hover:text-[var(--color-text-primary)] px-2"
                  >
                    <ExternalLink class="w-3.5 h-3.5" />
                    {t('appsOpenSkillsLab')}
                  </a>
                  <Button size="sm" onClick={() => setSelected(null)}>
                    {t('appsClose')}
                  </Button>
                </>
              )}
            </Show>
          </>
        }
      >
        <Show when={detailApp()}>
          {(app) => {
            const entry = () => installedById()[app().id];
            return (
              <div class="p-5 flex flex-col gap-5">
                <div class="flex flex-col sm:flex-row sm:items-start gap-4">
                  {renderIcon(app(), 'w-16 h-16')}
                  <div class="flex-1 min-w-0">
                    <div class="flex flex-wrap items-center gap-2">
                      <h3 class="text-lg font-semibold text-[var(--color-text-primary)] m-0">
                        {appTitle(app())}
                      </h3>
                      <Show when={app().simulator}>
                        <span class="text-[0.7rem] px-2 py-0.5 rounded bg-[var(--color-green-dim)] text-[var(--color-green)]">
                          {t('appsPreview')}
                        </span>
                      </Show>
                      <Show when={entry()?.builtin}>
                        <span class="text-[0.7rem] px-2 py-0.5 rounded bg-white/[0.06] text-[var(--color-text-secondary)]">
                          {t('appsBuiltin')}
                        </span>
                      </Show>
                      <Show when={entry()?.installed}>
                        <span class="text-[0.7rem] px-2 py-0.5 rounded bg-[var(--color-green-dim)] text-[var(--color-green)]">
                          {t('appsInstalled')}
                        </span>
                      </Show>
                    </div>
                    <p class="text-[0.85rem] text-[var(--color-text-muted)] m-0 mt-2">
                      {appDescription(app())}
                    </p>
                    <div class="flex flex-wrap gap-x-4 gap-y-1 mt-3 text-[0.75rem] text-[var(--color-text-muted)]">
                      <Show when={formatSize(app().totalSize)}>
                        <span>
                          {t('appsSize')}: {formatSize(app().totalSize)}
                        </span>
                      </Show>
                      <Show when={app().files?.length}>
                        <span>
                          {t('appsFiles')}: {app().files?.length}
                        </span>
                      </Show>
                      <Show when={app().metadata?.peripherals?.length}>
                        <span>
                          {t('appsPeripherals')}: {app().metadata?.peripherals?.join(', ')}
                        </span>
                      </Show>
                      <Show when={app().author}>
                        <span>{app().author}</span>
                      </Show>
                    </div>
                  </div>
                  <div class="flex flex-wrap items-center gap-2">
                    {renderInstallControl(app())}
                  </div>
                </div>

                <Show when={installTarget() === app().id && installError()}>
                  <Banner kind="error">{installError()}</Banner>
                </Show>
                <Show when={installTarget() === app().id && installBusy()}>
                  <Banner kind="info">
                    {installPhase() === 'starting' ? t('appsInstallStarting') : t('appsInstallStage')}
                  </Banner>
                </Show>

                <Show
                  when={app().simulator}
                  fallback={
                    <div class="rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-white/[0.02] p-6 flex flex-col items-center gap-3 text-center">
                      <AlertTriangle class="w-8 h-8 text-[var(--color-text-muted)]" />
                      <div class="text-sm font-semibold text-[var(--color-text-primary)]">
                        {t('appsNoPreview')}
                      </div>
                      <p class="text-[0.8rem] text-[var(--color-text-muted)] max-w-lg m-0">
                        {t('appsNoPreviewHint')}
                      </p>
                    </div>
                  }
                >
                  <div class="rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-black/20 overflow-hidden">
                    <div class="flex items-center justify-between px-3 py-2 border-b border-[var(--color-border-subtle)]">
                      <span class="text-[0.78rem] font-medium text-[var(--color-text-secondary)]">
                        {t('appsPreviewTitle')}
                      </span>
                      <a
                        href={previewUrl(app())}
                        target="_blank"
                        rel="noreferrer"
                        class="text-[0.72rem] text-[var(--color-text-muted)] hover:text-[var(--color-text-primary)] inline-flex items-center gap-1"
                      >
                        <ExternalLink class="w-3 h-3" />
                        {t('appsOpenSkillsLab')}
                      </a>
                    </div>
                    <iframe
                      src={previewUrl(app())}
                      title={`${appTitle(app())} preview`}
                      loading="lazy"
                      class="w-full h-[52vh] max-h-[480px] min-h-[320px] border-0 bg-black"
                      allow="autoplay; fullscreen; clipboard-write"
                    />
                  </div>
                </Show>

                <p class="text-[0.72rem] text-[var(--color-text-muted)] m-0">
                  {t('appsInstallWarning')}
                </p>
              </div>
            );
          }}
        </Show>
      </Modal>
    </TabShell>
  );
};

export { AppsPage };
