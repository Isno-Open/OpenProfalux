<script setup lang="ts">
// Systeme › Carte Click : la carte branchee sur le mikroBUS. Une seule place, donc un seul choix : la reconnaissance
// automatique, une Click publiee, ou rien. Le pilote d'une Click se telecharge tout seul.
import { computed, onMounted, onUnmounted, ref } from 'vue';
import { useConfig } from '../../config';
import { toast } from '../../store';
import api from '../../api/index';
import type { ClickStatus, ClickValue } from '../../api/types';
import { BUTTON, CLICK_CHOICE, CLICK_KIND, CLICK_ORDER, CLICK_SEND, CLICK_SEND_EVERY, CLICK_STATE, LANG, TONE, isFlagOn, type ClickState } from '../../domain';
import OpCard from '#isno-ui/components/OpCard.vue';
import OpField from '#isno-ui/components/OpField.vue';
import OpSelect, { type SelectOption } from '#isno-ui/components/OpSelect.vue';
import OpButton from '#isno-ui/components/OpButton.vue';
import OpSwitch from '#isno-ui/components/OpSwitch.vue';
import OpStatline from '#isno-ui/components/OpStatline.vue';
import { i18n, t } from '../../i18n/index';

const REFRESH_MS = 2000;   // le boitier relit la carte au meme rythme tant que la page est ouverte
const ORDER_SETTLE_MS = 400;
/* Une lumiere donne sa luminosite sans unite ; un reglage d'ecran, la sienne (min, %). */
const unitOf = (v: ClickValue): string => v.unit || '%';
const choice = ref<string | number>(CLICK_CHOICE.auto);   // le type d'OpSelect
const saved = ref<string>(CLICK_CHOICE.auto);
const status = ref<ClickStatus | null>(null);
const published = ref<SelectOption[]>([]);
const listFailed = ref(false);
const listReading = ref(false);
const saving = ref(false);
const { config, load } = useConfig(readStatus);

const stateTexts = () => ({
  [CLICK_STATE.off]: t('Aucune carte utilisée.'),
  [CLICK_STATE.missing]: t('Aucune carte reconnue. Si elle est branchée, vérifie son sens et qu\'elle est bien enfoncée.'),
  [CLICK_STATE.waiting]: t('En attente du réseau pour chercher le pilote de la carte.'),
  [CLICK_STATE.noRoom]: t('Pas assez de place dans la mémoire du boîtier pour un pilote.'),
  [CLICK_STATE.fetching]: t('Téléchargement du pilote…'),
  [CLICK_STATE.running]: '',
}) satisfies Record<ClickState, string>;

/* Le nom du choix enregistre, tant que la liste n'est pas la : le boitier le donne si cette carte est en marche. */
const savedName = computed(() => (status.value?.id === saved.value && status.value.name) || saved.value);
const options = computed<SelectOption[]>(() => {
  const list: SelectOption[] = [
    { value: CLICK_CHOICE.auto, label: t('Automatique') },
    ...published.value,
    { value: CLICK_CHOICE.none, label: t('Aucune') },
  ];
  /* Le choix enregistre reste visible meme si la liste n'a pas pu etre lue. */
  return list.some(o => o.value === saved.value) ? list : [{ value: saved.value, label: savedName.value }, ...list];
});

async function readStatus(): Promise<void> {
  if (!config.value) { load(); return; }   /* premiere lecture ratee : on la refait, elle rappelle readStatus */
  const s = await api.click().catch(() => null);
  if (!s) return;
  if (s.id) { if (s.id !== draftsFor) drafts.value = {}; draftsFor = s.id; }   /* une autre carte, et non la meme perdue un instant */
  status.value = s;
  if (choice.value === saved.value) choice.value = s.choice;   /* un choix pas encore enregistre n'est pas ecrase */
  saved.value = s.choice;
}
/* Ce qui se lit, et ce qui se commande (relais, lumiere, niveau). */
const readings = computed(() => (status.value?.values ?? []).filter(v => !v.order));
const controls = computed(() => (status.value?.values ?? []).filter(v => v.order));
const labelOf = (v: ClickValue): string => (i18n.lang === LANG.fr ? v.label : v.label_en || v.label);
/* Les reglages d'envoi saisis, pas encore enregistres : CLICK_SEND_EVERY, ou le nom de la mesure. */
const drafts = ref<Record<string, string>>({});
let draftsFor = '';   // la carte a laquelle ils s'adressent
const thresholds = computed(() => readings.value.flatMap(v => (v.slug && v.send_change !== undefined ? [{ slug: v.slug, change: v.send_change, reading: v }] : [])));
const keptSend = (name: string): string | undefined => (name === CLICK_SEND_EVERY ? status.value?.send_every : thresholds.value.find(x => x.slug === name)?.change);
const sendOf = (name: string): string => drafts.value[name] ?? keptSend(name) ?? '';
/* Comme le boitier l'ecrit : au millieme, sans exposant. */
const plain = (value: string): string => (value === '' ? '' : String(Number(Number(value).toFixed(3))));
/* La carte perdue, ses champs ne se voient plus : sa saisie attend son retour, sans bloquer le reste. */
const changedSends = computed(() => (status.value?.send_every === undefined ? [] : Object.entries(drafts.value)).filter(([name, value]) => plain(value) !== keptSend(name)));
const validSend = ([name, value]: [string, string]): boolean => {
  const n = Number(value);
  if (value === '' || !Number.isFinite(n)) return false;
  return name === CLICK_SEND_EVERY ? Number.isInteger(n) && n >= CLICK_SEND.everyMin && n <= CLICK_SEND.everyMax : n === 0 || (n >= CLICK_SEND.changeMin && n <= CLICK_SEND.changeMax);
};
const draft = (name: string, e: Event): void => { if (e.target instanceof HTMLInputElement) drafts.value = { ...drafts.value, [name]: e.target.value }; };
const canSave = computed(() => !saving.value && (choice.value !== saved.value || changedSends.value.length > 0) && changedSends.value.every(validSend));
const ordering = ref(false);
const levelOf = (e: Event): string => (e.target instanceof HTMLInputElement ? e.target.value : '0');
async function order(v: ClickValue, value: string): Promise<void> {
  if (!v.order) return;
  ordering.value = true;
  try { await api.orderClick(v.order, value); } catch { toast(t('Ordre refusé')); }
  /* L'ordre s'execute dans la tache de la carte : l'etat relu est celui qu'elle annonce, pas celui qu'on espere. */
  await new Promise(resolve => setTimeout(resolve, ORDER_SETTLE_MS));
  ordering.value = false;
  await readStatus();
}
async function readList(refresh: boolean): Promise<void> {
  listFailed.value = false;
  listReading.value = true;
  try { published.value = (await api.clickCatalog(refresh)).clicks.map(c => ({ value: c.id, label: c.name })); }
  catch { listFailed.value = true; }
  listReading.value = false;
}
async function save(): Promise<void> {
  saving.value = true;
  try {
    for (const [name, value] of changedSends.value) await api.setClickSend(name, plain(value));
    if (changedSends.value.length) drafts.value = {};
    if (choice.value !== saved.value) await api.saveConfig({ click: String(choice.value) });
    toast(t('Enregistré'));
  }
  catch { toast(t('Échec de l\'enregistrement')); }
  saving.value = false;
  load();
}
let timer: ReturnType<typeof setInterval> | undefined;
onMounted(() => { readList(false); timer = setInterval(() => { if (!document.hidden && !saving.value) readStatus(); }, REFRESH_MS); });
onUnmounted(() => clearInterval(timer));
</script>

<template>
  <OpCard v-if="config && isFlagOn(config.display_available, false)" :title="t('Carte sur le mikroBUS')"
          :sub="t('Une carte Click de MikroElektronika. Ses mesures arrivent aussi dans Home Assistant.')">
    <div class="form">
      <OpField :label="t('Carte')" control="sys-click"
               :hint="t('Automatique : le boîtier reconnaît un capteur et télécharge son pilote. Un écran, un relais ou une lumière se choisit ici.')">
        <OpSelect id="sys-click" v-model="choice" :options="options" />
      </OpField>
      <OpStatline v-if="listReading">{{ t('Lecture de la liste des cartes…') }}</OpStatline>
      <OpStatline v-else-if="listFailed" :tone="TONE.warning">{{ t('La liste des cartes n\'a pas pu être lue.') }}
        <OpButton small @click="readList(true)">{{ t('Réessayer') }}</OpButton></OpStatline>
      <template v-if="status">
        <OpStatline v-if="status.state === CLICK_STATE.running" :tone="TONE.ok"><b>{{ status.name }}</b>
          <span v-for="v in readings" :key="v.label" class="value">{{ t('{0} : {1} {2}', labelOf(v), v.value, v.unit) }}</span></OpStatline>
        <template v-if="status.state === CLICK_STATE.running">
          <div v-for="v in controls" :key="v.order" class="control">
            <OpSwitch v-if="v.kind === CLICK_KIND.switch" :model-value="v.value === CLICK_ORDER.on" :disabled="ordering" @update:model-value="on => order(v, on ? CLICK_ORDER.on : CLICK_ORDER.off)">{{ labelOf(v) }}</OpSwitch>
            <label v-else class="level"><span>{{ t('{0} : {1} {2}', labelOf(v), v.value, unitOf(v)) }}</span>
              <input type="range" min="0" max="100" step="1" :value="Number(v.value) || 0" :disabled="ordering" @change="e => order(v, levelOf(e))"></label>
          </div>
        </template>
        <OpStatline v-else>{{ stateTexts()[status.state] }}</OpStatline>
      </template>
      <fieldset v-if="status?.send_every !== undefined" class="send">
        <legend>{{ t('Envoi à Home Assistant') }}</legend>
        <OpField :label="t('Au moins toutes les (secondes)')" control="click-every">
          <input id="click-every" class="op-input mono" type="number" :min="CLICK_SEND.everyMin" :max="CLICK_SEND.everyMax" step="1"
                 :value="sendOf(CLICK_SEND_EVERY)" @input="e => draft(CLICK_SEND_EVERY, e)">
        </OpField>
        <OpField v-for="x in thresholds" :key="x.slug" :control="`click-change-${x.slug}`"
                 :label="x.reading.unit ? t('Dès que « {0} » change de ({1})', labelOf(x.reading), x.reading.unit) : t('Dès que « {0} » change de', labelOf(x.reading))">
          <input :id="`click-change-${x.slug}`" class="op-input mono" type="number" min="0" :max="CLICK_SEND.changeMax" step="any"
                 :value="sendOf(x.slug)" @input="e => draft(x.slug, e)">
        </OpField>
        <p class="hint">{{ t('0 : pas d\'envoi anticipé, seulement le rythme. L\'affichage de cette page ne change rien à l\'envoi.') }}</p>
      </fieldset>
      <div class="row end">
        <OpButton :disabled="listReading" @click="readList(true)">{{ t('Actualiser la liste') }}</OpButton>
        <OpButton :variant="BUTTON.primary" :disabled="!canSave" @click="save">{{ t('Enregistrer') }}</OpButton>
      </div>
    </div>
  </OpCard>
</template>

<style scoped>
.form{display:grid;gap:14px}
.send{display:grid;gap:14px;grid-template-columns:repeat(auto-fit,minmax(min(100%,240px),1fr));border:0;margin:0;padding:0;min-width:0}
.send legend{font-weight:600;padding:0;margin-bottom:10px}
.send .hint{grid-column:1/-1;font-size:.8rem;margin:0}
.value{margin-left:12px;white-space:nowrap}
.level{display:grid;gap:4px;font-size:.9rem}
.level input{width:100%;accent-color:var(--accent)}
</style>
