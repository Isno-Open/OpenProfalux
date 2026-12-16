<script setup lang="ts">
// Etape « tester » : le pave du nouvel appareil, d'apres les boutons de son profil ou de son type (DevicePad), pilote par la methode.
import { computed } from 'vue';
import { state } from '../../../store';
import { typeView, type ProfileView } from '../../../profiles';
import type { ProcedureStep } from '../../../lib/procedure';
import DevicePad from '../../../components/domain/DevicePad.vue';
import type { AddDriver } from './driver';

const props = defineProps<{ profile: ProfileView; step: ProcedureStep; driver: AddDriver }>();
const type = computed(() => typeView(props.profile.type, props.profile.id));
</script>

<template>
  <p class="hint">{{ step.text || 'Si le moteur a bien appris, ces boutons doivent le piloter. S\'il ne répond pas tout de suite, réessaie : ne recommence pas l\'ajout.' }}</p>
  <DevicePad class="test-pad" :type="type" :sending="driver.sending.value" :disabled="state.radioBusy" @command="(cmd, button) => driver.command(cmd, button)" />
</template>

<style scoped>
.test-pad{max-width:360px}
</style>
