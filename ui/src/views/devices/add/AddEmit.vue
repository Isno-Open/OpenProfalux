<script setup lang="ts">
// Etape « emettre » : la trame d'apprentissage, par le pilote de la methode. Pendant l'emission, on ne touche a rien ;
// l'etape peut se refaire (une emission ratee), ce qui remet les suivantes a faire.
import { computed, ref } from 'vue';
import { state, toast } from '../../../store';
import { BUTTON, TONE, type Tone } from '../../../domain';
import { ICON } from '../../../icons';
import type { ProcedureStep } from '../../../lib/procedure';
import OpButton from '../../../components/base/OpButton.vue';
import OpStatline from '../../../components/base/OpStatline.vue';
import OpProgress from '../../../components/base/OpProgress.vue';
import type { AddDriver } from './driver';

const props = defineProps<{ step: ProcedureStep; emission: NonNullable<AddDriver['emit']>; current: boolean }>();
const emit = defineEmits<{ started: []; done: [] }>();
const message = ref<{ tone: Tone; text: string; running?: boolean } | null>(null);
/* Une etape faite (on l'a depassee) sans "retry" ne se reemet pas : la batterie d'un moteur solaire (PROFILES.md 3.2). */
const once = computed(() => !props.current && !props.step.retry);

async function run(): Promise<void> {
  if (state.radioBusy || message.value?.running) { toast('Radio occupée, réessaie dans un instant'); return; }
  emit('started');
  let n = props.emission.seconds;
  const text = (): string => `Émission${n ? ` ~${props.emission.seconds} s` : ''} : ne touche à rien…${n ? ` ${n} s` : ''}`;
  message.value = { tone: TONE.neutral, text: text(), running: true };
  const ticker = setInterval(() => { n = Math.max(0, n - 1); if (message.value?.running) message.value = { ...message.value, text: text() }; }, 1000);
  /* Le pilote prend la radio lui-meme (l'emission Somfy passe par sendCommand, qui la reserve) : on ne la reserve pas ici. */
  try {
    const r = await props.emission.run();
    message.value = { tone: r.tone, text: r.text };
    if (r.ok) emit('done');
  } finally { clearInterval(ticker); }
}
</script>

<template>
  <p v-if="step.text" class="hint">{{ step.text }}</p>
  <p v-else-if="emission.seconds" class="hint">L'émission dure ~{{ emission.seconds }} s. <b>Ne touche à rien</b> pendant.</p>
  <div class="row">
    <OpButton :variant="current ? BUTTON.primary : BUTTON.normal" :icon="ICON.remote" :disabled="state.radioBusy || !!message?.running || !emission.allowed.value || once"
              :title="once ? 'Cette émission ne se refait pas' : emission.allowed.value ? '' : 'Fais d\'abord l\'étape précédente'" @click="run">📡 Émettre la trame d'apprentissage{{ emission.seconds ? ` (~${emission.seconds} s)` : '' }}</OpButton>
  </div>
  <OpProgress v-if="message?.running" label="Émission en cours" />
  <OpStatline v-if="message && !message.running" :tone="message.tone">{{ message.text }}</OpStatline>
</template>
