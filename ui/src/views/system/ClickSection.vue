<script setup lang="ts">
// Systeme › Carte Click : la carte branchee sur le mikroBUS. Une seule place, donc un seul choix : la reconnaissance
// automatique, une Click publiee, l'ecran, ou rien. Le pilote d'une Click se telecharge tout seul.
import { computed, onMounted, onUnmounted, ref } from 'vue';
import { useConfig } from '../../config';
import { toast } from '../../store';
import api from '../../api/index';
import type { ClickStatus } from '../../api/types';
import { BUTTON, CLICK_CHOICE, CLICK_STATE, TONE, isFlagOn, type ClickState } from '../../domain';
import OpCard from '#isno-ui/components/OpCard.vue';
import OpField from '#isno-ui/components/OpField.vue';
import OpSelect, { type SelectOption } from '#isno-ui/components/OpSelect.vue';
import OpButton from '#isno-ui/components/OpButton.vue';
import OpStatline from '#isno-ui/components/OpStatline.vue';

const REFRESH_MS = 5000;
const choice = ref<string | number>(CLICK_CHOICE.auto);   // le type d'OpSelect
const saved = ref<string>(CLICK_CHOICE.auto);
const status = ref<ClickStatus | null>(null);
const published = ref<SelectOption[]>([]);
const listFailed = ref(false);
const saving = ref(false);
const { config, load } = useConfig(readStatus);

const STATE_TEXT = {
  [CLICK_STATE.off]: 'Aucune carte utilisée.',
  [CLICK_STATE.missing]: 'Aucune carte reconnue. Si elle est branchée, vérifie son sens et qu\'elle est bien enfoncée.',
  [CLICK_STATE.waiting]: 'En attente du réseau pour chercher le pilote de la carte.',
  [CLICK_STATE.noRoom]: 'Pas assez de place dans la mémoire du boîtier pour un pilote.',
  [CLICK_STATE.fetching]: 'Téléchargement du pilote…',
  [CLICK_STATE.running]: '',
} as const satisfies Record<ClickState, string>;

const screenOn = computed(() => saved.value === CLICK_CHOICE.screen);
const options = computed<SelectOption[]>(() => {
  const list: SelectOption[] = [
    { value: CLICK_CHOICE.auto, label: 'Automatique' },
    ...published.value,
    { value: CLICK_CHOICE.screen, label: 'OLED C Click (écran)' },
    { value: CLICK_CHOICE.none, label: 'Aucune' },
  ];
  /* Le choix enregistre reste visible meme si la liste n'a pas pu etre lue. */
  return list.some(o => o.value === saved.value) ? list : [{ value: saved.value, label: saved.value }, ...list];
});

async function readStatus(): Promise<void> {
  if (!config.value) { load(); return; }   /* premiere lecture ratee : on la refait, elle rappelle readStatus */
  const s = await api.click().catch(() => null);
  if (!s) return;
  status.value = s;
  const now = isFlagOn(config.value.display, false) ? CLICK_CHOICE.screen : s.choice;
  if (choice.value === saved.value) choice.value = now;   /* un choix pas encore enregistre n'est pas ecrase */
  saved.value = now;
}
async function readList(): Promise<void> {
  listFailed.value = false;
  try { published.value = (await api.clickCatalog()).clicks.map(c => ({ value: c.id, label: c.name })); }
  catch { listFailed.value = true; }
}
async function save(): Promise<void> {
  const screen = choice.value === CLICK_CHOICE.screen;
  saving.value = true;
  try { await api.saveConfig(screen ? { display: true } : { display: false, click: String(choice.value) }); toast('Enregistré'); }
  catch { toast('Échec de l\'enregistrement'); }
  saving.value = false;
  load();
}
let timer: ReturnType<typeof setInterval> | undefined;
onMounted(() => { readList(); timer = setInterval(() => { if (!document.hidden && !saving.value) readStatus(); }, REFRESH_MS); });
onUnmounted(() => clearInterval(timer));
</script>

<template>
  <OpCard v-if="config && isFlagOn(config.display_available, false)" title="Carte sur le mikroBUS"
          sub="Une carte Click de MikroElektronika. Ses mesures arrivent aussi dans Home Assistant.">
    <div class="form">
      <OpField label="Carte" control="sys-click"
               hint="Automatique : le boîtier reconnaît la carte et télécharge son pilote. L'écran ne se reconnaît pas : choisis-le s'il est branché.">
        <OpSelect id="sys-click" v-model="choice" :options="options" />
      </OpField>
      <OpStatline v-if="listFailed" :tone="TONE.warning">La liste des cartes n'a pas pu être lue.
        <OpButton small @click="readList">Réessayer</OpButton></OpStatline>
      <OpStatline v-if="screenOn" :tone="TONE.ok"><b>Écran activé</b> : Wi-Fi, adresse et dernier ordre de volet.</OpStatline>
      <template v-else-if="status">
        <OpStatline v-if="status.state === CLICK_STATE.running" :tone="TONE.ok"><b>{{ status.name }}</b>
          <span v-for="v in status.values" :key="v.label" class="value">{{ v.label }} : {{ v.value }} {{ v.unit }}</span></OpStatline>
        <OpStatline v-else>{{ STATE_TEXT[status.state] }}</OpStatline>
      </template>
      <div class="row end">
        <OpButton :variant="BUTTON.primary" :disabled="saving || choice === saved" @click="save">Enregistrer</OpButton>
      </div>
    </div>
  </OpCard>
</template>

<style scoped>
.form{display:grid;gap:14px}
.value{margin-left:12px;white-space:nowrap}
</style>
