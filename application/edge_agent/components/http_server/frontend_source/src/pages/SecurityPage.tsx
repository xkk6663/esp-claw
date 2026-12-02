import { createSignal, type Component } from 'solid-js';
import { changeConsolePassword } from '../api/client';
import { TabShell } from '../components/layout/TabShell';
import { Banner } from '../components/ui/Banner';
import { Button } from '../components/ui/Button';
import { TextInput } from '../components/ui/FormField';
import { PageHeader } from '../components/ui/PageHeader';
import { t } from '../i18n';
import { pushToast } from '../state/toast';

export const SecurityPage: Component = () => {
  const [current, setCurrent] = createSignal('');
  const [next, setNext] = createSignal('');
  const [confirm, setConfirm] = createSignal('');
  const [error, setError] = createSignal<string | null>(null);
  const [saving, setSaving] = createSignal(false);

  const secure = () => window.location.protocol === 'https:';

  const submit = async () => {
    setError(null);
    if (!current().trim()) {
      setError(t('securityCurrentRequired') as string);
      return;
    }
    if (next().length < 8) {
      setError(t('securityMinLength') as string);
      return;
    }
    if (next() !== confirm()) {
      setError(t('securityMismatch') as string);
      return;
    }
    setSaving(true);
    try {
      const result = await changeConsolePassword(current(), next());
      if (!result.ok) throw new Error(result.error || 'Failed');
      setCurrent('');
      setNext('');
      setConfirm('');
      pushToast(t('securityUpdated') as string, 'success', 4000);
    } catch (err) {
      setError((err as Error).message);
    } finally {
      setSaving(false);
    }
  };

  return (
    <TabShell>
      <PageHeader title={t('securityTitle') as string} description={t('securityDesc') as string} />
      <div class="p-6 flex flex-col gap-5 max-w-xl">
        <Banner kind={secure() ? 'success' : 'info'}>
          {secure() ? t('securityHttpsOn') : t('securityHttpsOff')}
        </Banner>

        <TextInput
          type="password"
          label={t('securityCurrent') as string}
          value={current()}
          autocomplete="current-password"
          onInput={(e) => setCurrent(e.currentTarget.value)}
        />
        <TextInput
          type="password"
          label={t('securityNew') as string}
          hint={t('securityNewHint') as string}
          value={next()}
          autocomplete="new-password"
          onInput={(e) => setNext(e.currentTarget.value)}
        />
        <TextInput
          type="password"
          label={t('securityConfirm') as string}
          value={confirm()}
          autocomplete="new-password"
          onInput={(e) => setConfirm(e.currentTarget.value)}
        />

        <ShowError error={error()} />

        <div class="flex items-center gap-3">
          <Button onClick={() => void submit()} disabled={saving()}>
            {saving() ? t('securitySaving') : t('securitySave')}
          </Button>
        </div>
      </div>
    </TabShell>
  );
};

const ShowError: Component<{ error: string | null }> = (props) => (
  <>{props.error && <Banner kind="error">{props.error}</Banner>}</>
);
