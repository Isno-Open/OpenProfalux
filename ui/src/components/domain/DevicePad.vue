<script setup lang="ts">
// Le pave d'un appareil : les boutons que son profil declare, sinon ceux de son type (profiles.json, buttons), dans
// l'ordre de leur place, en grille. Un volet a ▲ ■ ▼, un portail le bouton unique de sa telecommande, une telecommande
// copiee ses boutons nommes (appuis press). La tuile de l'onglet Volets et l'etape « tester » de l'ajout montrent ainsi le meme
// pave. `directional` donne ▲ ■ ▼ quel que soit le type : une centrale ou une zone diffuse ces trois commandes a ses
// membres, meme si sa fiche a garde le type d'un portail.
import { computed } from 'vue';
import { COMMAND, MOVE_COMMANDS, padKey, type Command } from '../../domain';
import type { PadButton, TypeView } from '../../profiles';
import { PAD_COLUMNS } from '../../lib/pad';

const props = withDefaults(defineProps<{ type: TypeView; sending?: string; disabled?: boolean; directional?: boolean }>(), { sending: '' });
defineEmits<{ command: [cmd: Command, button?: string] }>();
const buttons = computed<PadButton[]>(() => (props.directional ? MOVE_COMMANDS.map(cmd => ({ id: cmd, cmd, label: props.type.dpad[cmd], key: cmd })) : props.type.buttons));
/* PAD_COLUMNS colonnes au plus : au-dela, les boutons passent a la ligne (une telecommande de dix boutons tient sur
   quatre rangees). */
const columns = computed(() => Math.min(buttons.value.length, PAD_COLUMNS));
const keyOf = (b: PadButton): string => padKey(b.cmd, b.id);
/* Le symbole de chaque commande ; une commande sans symbole n'a que son libelle. */
const SYMBOL: Partial<Record<Command, string>> = { [COMMAND.up]: '▲', [COMMAND.stop]: '■', [COMMAND.down]: '▼', [COMMAND.step]: '⏻', [COMMAND.prog]: 'PROG' };
</script>

<template>
  <div class="pad" :style="{ '--n': columns }">
    <button v-for="b in buttons" :key="keyOf(b)" type="button" :class="{ sending: sending === keyOf(b) }" :disabled="disabled && sending !== keyOf(b)"
            :title="b.label" :aria-label="b.label" @click="$emit('command', b.cmd, b.id)">
      <span v-if="SYMBOL[b.cmd]" class="sym" aria-hidden="true">{{ SYMBOL[b.cmd] }}</span><span class="lbl">{{ b.label }}</span>
    </button>
  </div>
</template>

<style scoped>
.pad{display:grid;grid-template-columns:repeat(var(--n),1fr);gap:8px}
button{display:flex;flex-direction:column;align-items:center;gap:2px;padding:11px 0 9px;font-size:1.1rem;border:1px solid transparent;background:color-mix(in srgb,var(--muted) 12%,transparent);color:var(--text);border-radius:14px;cursor:pointer;transition:.12s;min-width:0}
button:hover:not(:disabled){border-color:var(--accent-line);color:var(--accent)}
button:active:not(:disabled){background:var(--accent-weak)}
button:disabled{opacity:.45;cursor:not-allowed;filter:grayscale(.35)}
button.sending{background:var(--accent);color:var(--accent-fg);border-color:var(--accent);animation:pulse 1s ease-in-out infinite}
.lbl{display:block;max-width:100%;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;font-size:.72rem;font-weight:600;color:var(--muted)}
button.sending .lbl{color:inherit}
@keyframes pulse{0%,100%{opacity:1}50%{opacity:.55}}
</style>
