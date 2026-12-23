<script setup lang="ts">
// Capture brute et rejeu, radio par radio : enregistre le signal d'une telecommande a code fixe que le firmware ne
// decode pas (portail, capteur), et le rejoue a l'identique. Multi : chaque pression distincte est gardee pendant
// 15 s (le rapport Support s'en sert).
import { onMounted, ref } from 'vue';
import { withRadio, radios } from '../../store';
import { mhz } from '../../profiles';
import api from '../../api/index';
import type { CaptureLast, RadioSummary } from '../../api/types';
import { BUTTON, FAILURE, TONE, type Tone } from '../../domain';
import { ICON } from '../../icons';
import OpButton from '#isno-ui/components/OpButton.vue';
import OpStatline from '#isno-ui/components/OpStatline.vue';
import OpProgress from '#isno-ui/components/OpProgress.vue';
import { t } from '../../i18n/index';
import RichText from '../../components/RichText.vue';
const props = defineProps<{ multi?: boolean; replay?: boolean }>();
const emit = defineEmits<{ capture: [count: number] }>();
interface Message { tone: Tone; text: string; running?: boolean }
const list = ref<RadioSummary[]>([]);
const message = ref<Message | null>(null);
const last = ref<CaptureLast | null>(null);
onMounted(async () => {
  list.value = (await radios()) || [{ idx: 0, band: '' }];
  if (props.replay) { const c = await api.lastCapture().catch(() => null); if (c && c.n > 0) last.value = c; }
});
async function capture(r: RadioSummary): Promise<void> {
  message.value = { tone: TONE.neutral, running: true, text: props.multi
    ? t('Presse ta télécommande {0} MHz plusieurs fois pendant 15 s (chaque pression distincte est gardée)…', r.band)
    : t('Presse ta télécommande {0} MHz maintenant (15 s au plus)…', r.band) };
  try {
    const count = await withRadio(async () => (props.multi ? (await api.multiCapture(r.idx)).nframes : (await api.rawCapture(r.idx)).n));
    /* Un nombre strictement positif : le firmware rend un code negatif quand rien n'a ete recu (-3), et la
       capture precedente ne doit pas passer pour la nouvelle. */
    if (!(typeof count === 'number' && count > 0)) throw FAILURE.nothing;
    if (props.replay) last.value = await api.lastCapture();
    /* En mode rejeu, la ligne « Derniere capture » dit deja tout. */
    message.value = props.replay ? null : { tone: TONE.ok, text: !props.multi ? t('Capturé.')
      : count > 1 ? t('{0} trames captées. Toutes seront jointes au rapport.', count) : t('{0} trame captée. Elle sera jointe au rapport.', count) };
    emit('capture', count);
  } catch (e) {
    message.value = e === FAILURE.busy ? null : { tone: TONE.danger, text: t('Rien capté en 15 s sur la radio {0} MHz. Vérifie la bande, l\'antenne et la distance (moins d\'un mètre).', r.band) };
  }
}
async function replayLast(): Promise<void> {
  const r = await withRadio(() => api.replayCapture()).catch(() => null);
  message.value = r && r.ok ? { tone: TONE.ok, text: t('Rejoué. Ton récepteur a-t-il réagi ?') } : { tone: TONE.danger, text: t('Rejeu échoué (radio occupée ?).') };
}
</script>

<template>
  <div class="capture">
    <div class="row">
      <OpButton v-for="r in list" :key="r.idx" :icon="ICON.remote" :disabled="!!message?.running" @click="capture(r)">{{ r.band ? t('Capturer {0} MHz', r.band) : t('Capturer') }}</OpButton>
    </div>
    <OpProgress v-if="message?.running" :label="t('Capture en cours')" />
    <OpStatline v-if="message" :tone="message.tone">{{ message.text }}</OpStatline>
    <OpStatline v-if="replay && last" :tone="TONE.ok"><RichText :text="t('Dernière capture : <b>{0} impulsions</b> sur la radio {1} MHz à {2}, RSSI {3} dBm.')" :args="[last.n, last.band ?? '', mhz(last.freq_khz ?? 0), last.rssi ?? '']" />{{ ' ' }}
      <OpButton small :variant="BUTTON.primary" @click="replayLast">{{ t('▶ Rejouer') }}</OpButton></OpStatline>
  </div>
</template>

<style scoped>
.capture{display:grid;gap:10px}
</style>
