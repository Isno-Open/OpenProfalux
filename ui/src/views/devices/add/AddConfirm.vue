<script setup lang="ts">
// Etape « confirmer » : le moteur confirme, parfois par un va-et-vient, parfois sans bouger. On attend d'abord le delai
// que le protocole declare (une echeance, qui court aussi pendant un passage sur un autre onglet). Avec une question,
// l'utilisateur repond ; sans question, l'etape se valide seule a l'echeance.
import { computed, onMounted, onUnmounted, ref, watch } from 'vue';
import { BUTTON, TONE } from '../../../domain';
import type { ProcedureStep } from '../../../lib/procedure';
import OpButton from '../../../components/base/OpButton.vue';
import OpStatline from '../../../components/base/OpStatline.vue';

const props = defineProps<{ step: ProcedureStep; deadline: number; current: boolean; canRetry: boolean }>();
const emit = defineEmits<{ done: []; retry: [] }>();
const TICK_MS = 250;
const now = ref(Date.now());
let clock: ReturnType<typeof setInterval> | undefined;
onMounted(() => { clock = setInterval(() => { now.value = Date.now(); }, TICK_MS); });
onUnmounted(() => clearInterval(clock));
const left = computed(() => Math.max(0, Math.ceil((props.deadline - now.value) / 1000)));
watch(left, l => { if (l === 0 && !props.step.text && props.current) emit('done'); }, { immediate: true });
</script>

<template>
  <OpStatline v-if="left > 0" :tone="TONE.neutral">Le moteur confirme, patiente… {{ left }} s</OpStatline>
  <template v-else-if="step.text">
    <p class="hint"><b>{{ step.text }}</b></p>
    <div v-if="current" class="row">
      <OpButton :variant="BUTTON.primary" @click="emit('done')">Oui, tester</OpButton>
      <OpButton v-if="canRetry" @click="emit('retry')">Non, recommencer</OpButton>
    </div>
  </template>
  <OpStatline v-else :tone="TONE.ok">Tu peux tester maintenant.</OpStatline>
</template>
