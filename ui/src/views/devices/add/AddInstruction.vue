<script setup lang="ts">
// Etape « consigne » : un texte, ou une liste de gestes, que l'utilisateur fait puis valide. Le texte vient du
// protocole ou du profil (lib/procedure.ts).
import { BUTTON, TONE } from '../../../domain';
import type { ProcedureStep } from '../../../lib/procedure';
import OpButton from '../../../components/base/OpButton.vue';
import OpStatline from '../../../components/base/OpStatline.vue';

defineProps<{ step: ProcedureStep; current: boolean }>();
defineEmits<{ done: [] }>();
</script>

<template>
  <template v-if="step.list.length">
    <p class="hint"><b>Fais MAINTENANT sur ta télécommande d'origine :</b></p>
    <ol class="gestures"><li v-for="g in step.list" :key="g">{{ g }}</li></ol>
  </template>
  <OpStatline v-else :tone="TONE.warning"><b>{{ step.text }}</b></OpStatline>
  <div v-if="current" class="row">
    <OpButton :variant="BUTTON.primary" @click="$emit('done')">{{ step.list.length ? '✅ J\'ai fait les gestes' : '✅ C\'est fait' }}</OpButton>
  </div>
</template>

<style scoped>
.gestures{margin:0;padding-left:1.3em;display:grid;gap:6px;font-size:.9rem}
</style>
