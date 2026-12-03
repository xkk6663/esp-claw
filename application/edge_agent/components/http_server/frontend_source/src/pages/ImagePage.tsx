import { createSignal, Show, type Component } from 'solid-js';
import { t } from '../i18n';
import type { AppConfig } from '../api/client';
import { createConfigTab } from '../state/configTab';
import { TabShell } from '../components/layout/TabShell';
import { PageHeader } from '../components/ui/PageHeader';
import { StaticConfigBlock } from '../components/ui/ConfigBlocks';
import { SelectInput, TextInput } from '../components/ui/FormField';
import { SavePanel } from '../components/ui/SavePanel';
import { Banner } from '../components/ui/Banner';
import { Switch } from '../components/ui/Switch';

type ImageForm = {
  image_vision_mode: 'main' | 'api';
  image_vision_api_key: string;
  image_vision_base_url: string;
  image_vision_model: string;
  image_vision_timeout_ms: string;
  image_vision_max_tokens: string;
  image_gen_enabled: boolean;
  image_gen_api_key: string;
  image_gen_base_url: string;
  image_gen_model: string;
  image_gen_size: string;
  image_gen_timeout_ms: string;
};

const parseBool = (value: string | undefined) => (value ?? '0') !== '0' && (value ?? '0') !== 'false';

export const ImagePage: Component = () => {
  const [validationError, setValidationError] = createSignal<string | null>(null);

  const tab = createConfigTab<ImageForm>({
    tab: 'image',
    groups: ['image'],
    toForm: (config: Partial<AppConfig>) => ({
      image_vision_mode: config.image_vision_mode === 'api' ? 'api' : 'main',
      image_vision_api_key: config.image_vision_api_key ?? '',
      image_vision_base_url: config.image_vision_base_url ?? '',
      image_vision_model: config.image_vision_model ?? '',
      image_vision_timeout_ms: config.image_vision_timeout_ms ?? '120000',
      image_vision_max_tokens: config.image_vision_max_tokens ?? '1024',
      image_gen_enabled: parseBool(config.image_gen_enabled),
      image_gen_api_key: config.image_gen_api_key ?? '',
      image_gen_base_url: config.image_gen_base_url ?? 'https://api.siliconflow.cn/v1',
      image_gen_model: config.image_gen_model ?? 'Kwai-Kolors/Kolors',
      image_gen_size: config.image_gen_size ?? '1024x1024',
      image_gen_timeout_ms: config.image_gen_timeout_ms ?? '120000',
    }),
    fromForm: (form) => ({
      image_vision_mode: form.image_vision_mode,
      image_vision_api_key: form.image_vision_api_key.trim(),
      image_vision_base_url: form.image_vision_base_url.trim(),
      image_vision_model: form.image_vision_model.trim(),
      image_vision_timeout_ms: form.image_vision_timeout_ms.trim(),
      image_vision_max_tokens: form.image_vision_max_tokens.trim(),
      image_gen_enabled: String(form.image_gen_enabled),
      image_gen_api_key: form.image_gen_api_key.trim(),
      image_gen_base_url: form.image_gen_base_url.trim(),
      image_gen_model: form.image_gen_model.trim(),
      image_gen_size: form.image_gen_size.trim(),
      image_gen_timeout_ms: form.image_gen_timeout_ms.trim(),
    }),
  });

  const handleSave = async () => {
    const missing: string[] = [];
    if (tab.form.image_vision_mode === 'api') {
      if (!tab.form.image_vision_api_key.trim()) missing.push(t('imageVisionKey') as string);
      if (!tab.form.image_vision_base_url.trim()) missing.push(t('imageVisionBaseUrl') as string);
      if (!tab.form.image_vision_model.trim()) missing.push(t('imageVisionModel') as string);
    }
    if (tab.form.image_gen_enabled) {
      if (!tab.form.image_gen_api_key.trim()) missing.push(t('imageGenKey') as string);
      if (!tab.form.image_gen_base_url.trim()) missing.push(t('imageGenBaseUrl') as string);
      if (!tab.form.image_gen_model.trim()) missing.push(t('imageGenModel') as string);
    }
    if (missing.length > 0) {
      const message = (t('imageValidationRequired') as string).replace('{fields}', missing.join(' / '));
      setValidationError(message);
      return;
    }
    setValidationError(null);
    await tab.save();
  };

  return (
    <TabShell>
      <PageHeader title={t('navImage') as string} description={t('sectionImage') as string} />
      <Show when={tab.loading()}>
        <div class="px-5 pt-4">
          <Banner kind="info" message={t('statusLoading') as string} />
        </div>
      </Show>
      <Show when={validationError() ?? tab.error()}>
        <div class="px-5 pt-4">
          <Banner kind="error" message={validationError() ?? tab.error() ?? undefined} />
        </div>
      </Show>
      <fieldset
        class="min-w-0 border-0 p-0 m-0 mt-2 divide-y divide-[var(--color-border-subtle)]"
        disabled={tab.loading()}
        aria-busy={tab.loading()}
      >
        <StaticConfigBlock title={t('imageVisionSection') as string}>
          <div class="flex flex-col gap-3 pt-2">
            <SelectInput
              label={t('imageVisionMode')}
              value={tab.form.image_vision_mode}
              hint={t('imageVisionHint')}
              onChange={(event) =>
                tab.setForm(
                  'image_vision_mode',
                  event.currentTarget.value === 'api' ? 'api' : 'main',
                )
              }
            >
              <option value="main">{t('imageVisionFollowMain') as string}</option>
              <option value="api">{t('imageVisionIndependent') as string}</option>
            </SelectInput>
            <Show when={tab.form.image_vision_mode === 'main'}>
              <Banner kind="info" message={t('imageVisionMainHint') as string} />
            </Show>
            <Show when={tab.form.image_vision_mode === 'api'}>
              <div class="grid gap-3 sm:grid-cols-2">
                <TextInput
                  type="password"
                  label={t('imageVisionKey')}
                  value={tab.form.image_vision_api_key}
                  onInput={(event) =>
                    tab.setForm('image_vision_api_key', event.currentTarget.value)
                  }
                />
                <TextInput
                  label={t('imageVisionModel')}
                  value={tab.form.image_vision_model}
                  onInput={(event) => tab.setForm('image_vision_model', event.currentTarget.value)}
                />
                <TextInput
                  type="url"
                  label={t('imageVisionBaseUrl')}
                  value={tab.form.image_vision_base_url}
                  onInput={(event) =>
                    tab.setForm('image_vision_base_url', event.currentTarget.value)
                  }
                />
                <TextInput
                  label={t('imageVisionTimeout')}
                  placeholder="120000"
                  value={tab.form.image_vision_timeout_ms}
                  onInput={(event) =>
                    tab.setForm('image_vision_timeout_ms', event.currentTarget.value)
                  }
                />
                <TextInput
                  label={t('imageVisionMaxTokens')}
                  placeholder="1024"
                  value={tab.form.image_vision_max_tokens}
                  onInput={(event) =>
                    tab.setForm('image_vision_max_tokens', event.currentTarget.value)
                  }
                />
              </div>
            </Show>
          </div>
        </StaticConfigBlock>

        <StaticConfigBlock title={t('imageGenSection') as string}>
          <div class="flex flex-col gap-3 pt-2">
            <div class="flex items-start">
              <Switch
                checked={tab.form.image_gen_enabled}
                onChange={(checked) => tab.setForm('image_gen_enabled', checked)}
                label={t('imageGenEnabled') as string}
              />
            </div>
            <Show when={tab.form.image_gen_enabled}>
              <div class="grid gap-3 sm:grid-cols-2">
                <TextInput
                  type="password"
                  label={t('imageGenKey')}
                  value={tab.form.image_gen_api_key}
                  onInput={(event) => tab.setForm('image_gen_api_key', event.currentTarget.value)}
                />
                <TextInput
                  label={t('imageGenModel')}
                  value={tab.form.image_gen_model}
                  onInput={(event) => tab.setForm('image_gen_model', event.currentTarget.value)}
                />
                <TextInput
                  type="url"
                  label={t('imageGenBaseUrl')}
                  value={tab.form.image_gen_base_url}
                  onInput={(event) => tab.setForm('image_gen_base_url', event.currentTarget.value)}
                />
                <TextInput
                  label={t('imageGenSize')}
                  placeholder="1024x1024"
                  value={tab.form.image_gen_size}
                  onInput={(event) => tab.setForm('image_gen_size', event.currentTarget.value)}
                />
                <TextInput
                  label={t('imageGenTimeout')}
                  placeholder="120000"
                  value={tab.form.image_gen_timeout_ms}
                  onInput={(event) => tab.setForm('image_gen_timeout_ms', event.currentTarget.value)}
                />
              </div>
              <p class="text-[0.72rem] leading-snug text-[var(--color-text-secondary)]/85">
                {t('imageGenHint')}
              </p>
            </Show>
          </div>
        </StaticConfigBlock>
      </fieldset>
      <SavePanel
        dirty={tab.dirty()}
        saving={tab.saving()}
        onSave={() => handleSave().catch(() => undefined)}
        onDiscard={tab.discard}
        note={t('imageRestartHint') as string}
      />
    </TabShell>
  );
};
