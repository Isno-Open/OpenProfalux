<script setup lang="ts">
// Etape « capturer » de la copie : l'ecran de capture commun, avec le profil choisi. Toutes les commandes captees,
// l'etape est faite ; l'appareil devient celui que l'etape « tester » pilote.
import type { ProfileView } from '../../../profiles';
import type { ProcedureStep } from '../../../lib/procedure';
import CaptureStep from '../../../components/domain/CaptureStep.vue';
import { device } from './copy-session';

defineProps<{ profile: ProfileView; step: ProcedureStep }>();
const emit = defineEmits<{ started: []; done: []; resumed: [] }>();
function complete(id: string): void { device.value = id; emit('done'); }
</script>

<template>
  <p v-if="step.text" class="hint">{{ step.text }}</p>
  <CaptureStep :profile="profile" @complete="complete" @incomplete="emit('started')" />
</template>
