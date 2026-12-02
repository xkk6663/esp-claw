import { createSignal, Show, type Component } from 'solid-js';
import { t } from '../i18n';
import type { AppConfig } from '../api/client';
import { createConfigTab } from '../state/configTab';
import { TabShell } from '../components/layout/TabShell';
import { PageHeader } from '../components/ui/PageHeader';
import { StaticConfigBlock } from '../components/ui/ConfigBlocks';
import { TextInput } from '../components/ui/FormField';
import { SavePanel } from '../components/ui/SavePanel';
import { Banner } from '../components/ui/Banner';
import { Switch } from '../components/ui/Switch';

type VoiceForm = {
  asr_enabled: boolean;
  asr_api_key: string;
  asr_base_url: string;
  asr_model: string;
  asr_language: string;
  tts_enabled: boolean;
  tts_api_key: string;
  tts_base_url: string;
  tts_model: string;
  tts_voice: string;
  tts_format: string;
  tts_sample_rate: string;
};

const parseBool = (value: string | undefined) => (value ?? '1') !== '0' && (value ?? '1') !== 'false';

export const VoicePage: Component = () => {
  const [validationError, setValidationError] = createSignal<string | null>(null);

  const tab = createConfigTab<VoiceForm>({
    tab: 'voice',
    groups: ['asr', 'tts'],
    toForm: (config: Partial<AppConfig>) => ({
      asr_enabled: parseBool(config.asr_enabled),
      asr_api_key: config.asr_api_key ?? '',
      asr_base_url: config.asr_base_url ?? 'https://api.siliconflow.cn/v1',
      asr_model: config.asr_model ?? 'FunAudioLLM/SenseVoiceSmall',
      asr_language: config.asr_language ?? 'zh',
      tts_enabled: parseBool(config.tts_enabled),
      tts_api_key: config.tts_api_key ?? '',
      tts_base_url: config.tts_base_url ?? 'https://dashscope.aliyuncs.com',
      tts_model: config.tts_model ?? 'qwen-audio-3.1-tts-flash',
      tts_voice: config.tts_voice ?? '',
      tts_format: config.tts_format ?? 'mp3',
      tts_sample_rate: config.tts_sample_rate ?? '24000',
    }),
    fromForm: (form) => ({
      asr_enabled: String(form.asr_enabled),
      asr_api_key: form.asr_api_key.trim(),
      asr_base_url: form.asr_base_url.trim(),
      asr_model: form.asr_model.trim(),
      asr_language: form.asr_language.trim(),
      tts_enabled: String(form.tts_enabled),
      tts_api_key: form.tts_api_key.trim(),
      tts_base_url: form.tts_base_url.trim(),
      tts_model: form.tts_model.trim(),
      tts_voice: form.tts_voice.trim(),
      tts_format: form.tts_format.trim(),
      tts_sample_rate: form.tts_sample_rate.trim(),
    }),
  });

  const handleSave = async () => {
    const missing: string[] = [];
    if (tab.form.asr_enabled) {
      if (!tab.form.asr_api_key.trim()) missing.push(t('voiceAsrKey') as string);
      if (!tab.form.asr_base_url.trim()) missing.push(t('voiceAsrBaseUrl') as string);
      if (!tab.form.asr_model.trim()) missing.push(t('voiceAsrModel') as string);
    }
    if (tab.form.tts_enabled) {
      if (!tab.form.tts_api_key.trim()) missing.push(t('voiceTtsKey') as string);
      if (!tab.form.tts_base_url.trim()) missing.push(t('voiceTtsBaseUrl') as string);
      if (!tab.form.tts_model.trim()) missing.push(t('voiceTtsModel') as string);
    }
    if (missing.length > 0) {
      const message = (t('voiceValidationRequired') as string).replace('{fields}', missing.join(' / '));
      setValidationError(message);
      return;
    }
    setValidationError(null);
    await tab.save();
  };

  return (
    <TabShell>
      <PageHeader title={t('navVoice') as string} description={t('sectionVoice') as string} />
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
        <StaticConfigBlock title={t('voiceAsrSection') as string}>
          <div class="flex flex-col gap-3 pt-2">
            <div class="flex items-start">
              <Switch
                checked={tab.form.asr_enabled}
                onChange={(checked) => tab.setForm('asr_enabled', checked)}
                label={t('voiceEnabled') as string}
              />
            </div>
            <div class="grid gap-3 sm:grid-cols-2">
              <TextInput
                type="password"
                label={t('voiceAsrKey')}
                value={tab.form.asr_api_key}
                onInput={(event) => tab.setForm('asr_api_key', event.currentTarget.value)}
              />
              <TextInput
                label={t('voiceAsrModel')}
                value={tab.form.asr_model}
                onInput={(event) => tab.setForm('asr_model', event.currentTarget.value)}
              />
              <TextInput
                type="url"
                label={t('voiceAsrBaseUrl')}
                value={tab.form.asr_base_url}
                onInput={(event) => tab.setForm('asr_base_url', event.currentTarget.value)}
              />
              <TextInput
                label={t('voiceAsrLanguage')}
                placeholder="zh"
                value={tab.form.asr_language}
                onInput={(event) => tab.setForm('asr_language', event.currentTarget.value)}
              />
            </div>
          </div>
        </StaticConfigBlock>

        <StaticConfigBlock title={t('voiceTtsSection') as string}>
          <div class="flex flex-col gap-3 pt-2">
            <div class="flex items-start">
              <Switch
                checked={tab.form.tts_enabled}
                onChange={(checked) => tab.setForm('tts_enabled', checked)}
                label={t('voiceEnabled') as string}
              />
            </div>
            <div class="grid gap-3 sm:grid-cols-2">
              <TextInput
                type="password"
                label={t('voiceTtsKey')}
                value={tab.form.tts_api_key}
                onInput={(event) => tab.setForm('tts_api_key', event.currentTarget.value)}
              />
              <TextInput
                label={t('voiceTtsModel')}
                value={tab.form.tts_model}
                onInput={(event) => tab.setForm('tts_model', event.currentTarget.value)}
              />
              <TextInput
                type="url"
                label={t('voiceTtsBaseUrl')}
                value={tab.form.tts_base_url}
                onInput={(event) => tab.setForm('tts_base_url', event.currentTarget.value)}
              />
              <TextInput
                label={t('voiceTtsVoice')}
                value={tab.form.tts_voice}
                onInput={(event) => tab.setForm('tts_voice', event.currentTarget.value)}
              />
              <TextInput
                label={t('voiceTtsFormat')}
                placeholder="mp3"
                value={tab.form.tts_format}
                onInput={(event) => tab.setForm('tts_format', event.currentTarget.value)}
              />
              <TextInput
                label={t('voiceTtsSampleRate')}
                placeholder="24000"
                value={tab.form.tts_sample_rate}
                onInput={(event) => tab.setForm('tts_sample_rate', event.currentTarget.value)}
              />
            </div>
          </div>
        </StaticConfigBlock>
      </fieldset>
      <SavePanel
        dirty={tab.dirty()}
        saving={tab.saving()}
        onSave={() => handleSave().catch(() => undefined)}
        onDiscard={tab.discard}
        note={t('voiceRestartHint') as string}
      />
    </TabShell>
  );
};
