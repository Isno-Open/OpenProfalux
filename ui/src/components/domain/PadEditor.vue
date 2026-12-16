<script setup lang="ts">
// L'editeur du pave d'un profil : la grille EST l'editeur (docs/PROFILES.md, section 5.1). Chaque bouton a sa case,
// comme sur la tuile ; une case vide offre « + » pour en poser un ; un bouton se deplace en le glissant sur une autre
// case (echange s'il y en a deja un), ou au clavier, fleches, une fois choisi. Le bouton choisi s'edite en dessous :
// son nom, ce qu'il fait. Ce que le profil permet (behaviours) vient de l'appelant, qui connait le protocole ; une
// commande deja portee par un autre bouton ne se propose pas (le boitier refuse « deux boutons pour la meme commande »).
import { computed, ref } from 'vue';
import OpChip from '#isno-ui/components/OpChip.vue';
import OpButton from '#isno-ui/components/OpButton.vue';
import { BUTTON, COMMAND, COMMAND_SYMBOL } from '../../domain';
import { PAD_COLUMNS, nextButtonId } from '../../lib/pad';
import type { Button } from '../../api/catalog.generated';

export interface Behaviour { value: Button['command']; label: string }
const props = defineProps<{
  buttons: Button[];
  behaviours: Behaviour[];                                     // ce que le protocole et le type permettent
  step: Pick<Button, 'cycle' | 'press_gap_ms'> | null;          // le gabarit d'un pas a pas (stepTemplate)
  editable: boolean;                                           // false : le pave herite, montre sans y toucher
  max: number;                                                 // PAD_LIMITS.buttons
}>();
const emit = defineEmits<{ 'update:buttons': [list: Button[]] }>();

const selected = ref('');
const current = computed(() => props.buttons.find(b => b.id === selected.value));
/* Des rangees jusqu'a la derniere occupee, plus une vide pour ajouter, dans la limite du nombre de boutons. */
const maxRows = Math.ceil(props.max / PAD_COLUMNS);
const rows = computed(() => Math.min(maxRows, Math.max(1, ...props.buttons.map(b => b.position.row + 1)) + (props.editable ? 1 : 0)));
const at = (row: number, col: number): Button | undefined => props.buttons.find(b => b.position.row === row && b.position.col === col);
const cells = computed(() => Array.from({ length: rows.value * PAD_COLUMNS }, (_, i) => {
  const row = Math.floor(i / PAD_COLUMNS), col = i % PAD_COLUMNS;
  return { row, col, b: at(row, col) };
}));

const behaviourLabel = (command: Button['command']): string => props.behaviours.find(x => x.value === command)?.label ?? command;
const nameOf = (b: Button): string => b.label || behaviourLabel(b.command);
const takenElsewhere = (id: string, command: Button['command']): boolean =>
  command !== COMMAND.pulse && props.buttons.some(b => b.id !== id && b.command === command);
/* Le comportement d'un bouton pose : le dernier encore libre (l'appui, quand le protocole le permet). */
const freeBehaviour = computed(() => props.behaviours.filter(x => !takenElsewhere('', x.value)).at(-1));
const canAdd = computed(() => props.editable && props.buttons.length < props.max && !!freeBehaviour.value);

const update = (list: Button[]): void => emit('update:buttons', list);
const patch = (id: string, change: (b: Button) => Button): void => update(props.buttons.map(b => (b.id === id ? change(b) : b)));

function add(row: number, col: number): void {
  const free = freeBehaviour.value;
  if (!canAdd.value || !free) return;
  const id = nextButtonId(props.buttons);
  update([...props.buttons, { id, command: free.value, label: `Bouton ${props.buttons.length + 1}`, position: { row, col } }]);
  selected.value = id;
}
/* Poser un bouton sur une case : s'il y en a deja un, les deux echangent leur place. */
function moveTo(id: string, row: number, col: number): void {
  const moving = props.buttons.find(b => b.id === id), there = at(row, col);
  if (!moving || !props.editable || there?.id === id) return;
  const from = moving.position;
  update(props.buttons.map(b => (b.id === id ? { ...b, position: { row, col } } : there && b.id === there.id ? { ...b, position: from } : b)));
}
const STEP_KEYS: Record<string, [number, number]> = { ArrowUp: [-1, 0], ArrowDown: [1, 0], ArrowLeft: [0, -1], ArrowRight: [0, 1] };
function onKey(b: Button, e: KeyboardEvent): void {
  const step = STEP_KEYS[e.key];
  if (!step || !props.editable) return;
  e.preventDefault();
  const row = b.position.row + step[0], col = b.position.col + step[1];
  if (row >= 0 && row < maxRows && col >= 0 && col < PAD_COLUMNS) moveTo(b.id, row, col);
}
const dragged = ref('');
function drop(row: number, col: number): void { if (dragged.value) moveTo(dragged.value, row, col); dragged.value = ''; }

function rename(e: Event): void {
  const id = selected.value, label = e.target instanceof HTMLInputElement ? e.target.value : '';
  patch(id, b => ({ ...b, label: label || undefined }));
}
/* Changer ce que fait le bouton : un pas a pas prend le cycle et le delai du gabarit, les autres les perdent. */
function setBehaviour(command: Button['command']): void {
  patch(selected.value, ({ cycle: _c, press_gap_ms: _g, ...b }) => (command === COMMAND.step && props.step ? { ...b, command, ...props.step } : { ...b, command }));
}
function remove(): void {
  update(props.buttons.filter(b => b.id !== selected.value));
  selected.value = '';
}
</script>

<template>
  <div class="pad-editor">
    <div class="grid" role="grid" :aria-label="editable ? 'Pavé : choisis un bouton, ou + pour en poser un' : 'Pavé hérité'">
      <template v-for="c in cells" :key="`${c.row}:${c.col}`">
        <button v-if="c.b" type="button" class="key" :class="{ on: selected === c.b.id }"
                :draggable="editable" :aria-pressed="selected === c.b.id" :disabled="!editable"
                :style="{ gridRow: c.row + 1, gridColumn: c.col + 1 }"
                @click="selected = c.b.id" @keydown="onKey(c.b, $event)"
                @dragstart="dragged = c.b.id" @dragover.prevent @drop.prevent="drop(c.row, c.col)">
          <span v-if="COMMAND_SYMBOL[c.b.command]" class="sym" aria-hidden="true">{{ COMMAND_SYMBOL[c.b.command] }}</span>
          <span class="lbl">{{ nameOf(c.b) }}</span>
        </button>
        <button v-else-if="editable" type="button" class="key empty" :disabled="!canAdd" :aria-label="`Poser un bouton rangée ${c.row + 1}, colonne ${c.col + 1}`"
                :style="{ gridRow: c.row + 1, gridColumn: c.col + 1 }" @click="add(c.row, c.col)" @dragover.prevent @drop.prevent="drop(c.row, c.col)">+</button>
      </template>
    </div>
    <p v-if="editable" class="hint">Glisse un bouton pour le déplacer, ou choisis-le et utilise les flèches.</p>

    <div v-if="editable && current" class="detail">
      <label class="field"><span>Nom</span>
        <input class="op-input" :value="current.label ?? ''" :placeholder="behaviourLabel(current.command)" @input="rename">
      </label>
      <div class="field"><span>Ce qu'il fait</span>
        <div class="chips" role="group" aria-label="Ce que fait le bouton">
          <OpChip v-for="b in behaviours" :key="b.value" :on="current.command === b.value" :disabled="takenElsewhere(current.id, b.value)"
                  @click="setBehaviour(b.value)">{{ COMMAND_SYMBOL[b.value] }} {{ b.label }}</OpChip>
        </div>
      </div>
      <div class="row"><OpButton :variant="BUTTON.ghost" :disabled="buttons.length === 1" @click="remove">Retirer ce bouton</OpButton></div>
    </div>
  </div>
</template>

<style scoped>
.pad-editor{display:grid;gap:10px}
.grid{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:8px;max-width:420px}
.key{display:flex;flex-direction:column;align-items:center;justify-content:center;gap:2px;min-height:62px;padding:9px 6px;font-size:1.1rem;border:1px solid transparent;background:color-mix(in srgb,var(--muted) 12%,transparent);color:var(--text);border-radius:14px;cursor:pointer;transition:.12s;min-width:0}
.key:hover:not(:disabled){border-color:var(--accent-line);color:var(--accent)}
.key.on{border-color:var(--accent);background:var(--accent-weak)}
.key:disabled{cursor:default}
.key.empty{background:transparent;border:1px dashed var(--border);color:var(--muted)}
.key.empty:disabled{opacity:.4}
.key:focus-visible{outline:2px solid var(--accent);outline-offset:2px}
.lbl{display:block;max-width:100%;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;font-size:.72rem;font-weight:600;color:var(--muted)}
.key.on .lbl{color:var(--text)}
.detail{display:grid;gap:10px;padding:12px;border:1px solid var(--border);border-radius:var(--radius-sm);background:var(--surface-2)}
.field{display:grid;gap:6px;font-size:.85rem;color:var(--muted)}
.chips{display:flex;flex-wrap:wrap;gap:7px}
.row{display:flex;gap:8px}
.hint{margin:0;font-size:.85rem;color:var(--muted)}
</style>
