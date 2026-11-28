<script setup lang="ts">
// Le pave d'un appareil, choisi d'apres les boutons de son type (profiles.json, types[].buttons) : un type qui porte
// un bouton pas a pas (portail) a le bouton unique de sa telecommande, les autres ▲ ■ ▼. La tuile de l'onglet Volets
// et l'etape « Tester » de l'ajout montrent ainsi le meme pave. `directional` force ▲ ■ ▼ : une centrale ou une zone
// diffuse ces trois commandes a ses membres, quel que soit le type que sa fiche a garde.
import { computed } from 'vue';
import { COMMAND, type Command } from '../../domain';
import type { TypeView } from '../../profiles';
import ShutterControl from './ShutterControl.vue';
import GateControl from './GateControl.vue';

const props = withDefaults(defineProps<{ type: TypeView; sending?: Command | ''; disabled?: boolean; directional?: boolean }>(), { sending: '' });
defineEmits<{ command: [cmd: Command] }>();
const step = computed(() => (props.directional ? null : props.type.stepLabel));
</script>

<template>
  <GateControl v-if="step !== null" :label="step" :sending="sending === COMMAND.step" :disabled="disabled" @command="cmd => $emit('command', cmd)" />
  <ShutterControl v-else :labels="type.dpad" :sending="sending" :disabled="disabled" @command="cmd => $emit('command', cmd)" />
</template>
