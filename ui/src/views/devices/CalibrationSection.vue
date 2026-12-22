<script lang="ts">
// Calibrer la position : le moteur ne renvoie pas sa position, on mesure le temps de course pour estimer le
// pourcentage. Au chronometre (demarrer, puis « arrive ») ou a la main. Le chronometre part AU CLIC, et « Arrive »
// envoie STOP : comme l'interface d'avant, sans attendre la radio (un STOP ne doit pas etre avale).
import { reactive, ref, watch } from 'vue';
import { state } from '../../store';
import { COMMAND } from '../../domain';

type Direction = typeof COMMAND.up | typeof COMMAND.down;
/* Le chronometre en cours vit hors de l'ecran, qui est demonte a chaque changement d'onglet : le volet roule, et
   « Arrive » doit encore pouvoir arreter le chrono et envoyer STOP au retour, comme dans l'ancienne interface, ou le
   panneau restait dans la page. Il garde le volet mesure : STOP et le temps vont toujours a celui-la. */
const stopwatch = ref<{ direction: Direction; start: number; id: string } | null>(null);
/* Les temps mesures ou saisis et pas encore enregistres, par volet, vivent aussi hors de l'ecran : au retour, une
   remesure en cours ne doit pas retrouver l'ancien temps de l'autre direction (l'enregistrement melerait les deux).
   Un temps absent montre celui du boitier ; ils s'effacent une fois l'enregistrement relu. Des Map, pas des objets : le
   nom d'un volet est libre (« __proto__ » compris), et ne doit pas toucher aux proprietes heritees. */
const drafts = reactive(new Map<string, Partial<Record<Direction, string>>>());
/* Temps envoyes et pas encore confirmes par une relecture du statut, par volet (voir reconcile). */
const pending = new Map<string, Record<Direction, string>>();
/* Brouillons, envois en attente et chronometre sont ranges par NOM de volet, qu'un autre volet peut reprendre (supprime
   puis recree, renomme). Des que le statut ne rapporte plus un volet, tout ce qui le concerne s'efface : ses temps ne
   partiront jamais vers un autre moteur du meme nom. Surveille ici, au niveau du module, pour que cela vaille aussi
   ecran de calibration ferme (suppression depuis Mes appareils, Home Assistant ou une restauration). */
watch(() => state.status?.volets, shutters => {
  if (!shutters) return;   // statut pas encore lu : on ne sait rien
  const ids = new Set(shutters.map(d => d.id));
  for (const id of [...drafts.keys()]) if (!ids.has(id)) drafts.delete(id);
  for (const id of [...pending.keys()]) if (!ids.has(id)) pending.delete(id);
  if (stopwatch.value && !ids.has(stopwatch.value.id)) stopwatch.value = null;
});
</script>

<script setup lang="ts">
import { computed, onMounted, onUnmounted } from 'vue';   // watch et state : importes par le bloc du module
import { refresh, toast, typeOf } from '../../store';
import { navigate } from '../../router';
import api from '../../api/index';
import type { Device } from '../../api/types';
import { BUTTON, SECTION, TAB, TONE } from '../../domain';
import OpCard from '#isno-ui/components/OpCard.vue';
import OpField from '#isno-ui/components/OpField.vue';
import OpSelect from '#isno-ui/components/OpSelect.vue';
import OpButton from '#isno-ui/components/OpButton.vue';
import OpStatline from '#isno-ui/components/OpStatline.vue';
import { decimal, t } from '../../i18n/index';
import RichText from '../../components/RichText.vue';

const DEFAULT_TRAVEL_S = { min: 1, max: 180 };
const TICK_MS = 100;
const shutters = computed(() => (state.status?.volets ?? []).filter(d => !d.central && !d.zone && typeOf(d).positional));
const id = ref<string | number>(stopwatch.value?.id ?? '');
watch(shutters, list => { const first = list[0]; if (!id.value && first) id.value = first.id; }, { immediate: true });
const shutter = computed(() => shutters.value.find(x => x.id === id.value) ?? null);
/* Temps d'une direction, en secondes (texte des champs) : le brouillon du volet, sinon le temps enregistre. Les
   millisecondes sont ecrites sans arrondi (20050 : « 20.05 », 20000 : « 20.0 ») : sinon, une fois le brouillon efface,
   un nouvel enregistrement renverrait un temps arrondi que personne n'a saisi. */
const msText = (ms: number): string => {
  const frac = String(ms % 1000).padStart(3, '0').replace(/0+$/, '');
  return `${Math.floor(ms / 1000)}.${frac || '0'}`;
};
const savedTime = (x: Device | null, direction: Direction): string => {
  const ms = x ? (direction === COMMAND.up ? x.travel_up_ms : x.travel_down_ms) : 0;
  return ms ? msText(ms) : '';
};
const timeOf = (direction: Direction): string => drafts.get(String(id.value))?.[direction] ?? savedTime(shutter.value, direction);
function setTime(shutterId: string, direction: Direction, value: string): void {
  const draft = drafts.get(shutterId);
  if (draft) draft[direction] = value; else drafts.set(shutterId, { [direction]: value });
}
/* Un brouillon enregistre ne s'efface que lorsqu'une relecture du statut rapporte les temps envoyes (refresh() ne relit
   rien s'il tourne deja, et une relecture peut echouer), et seulement pour les valeurs restees egales a celles envoyees :
   une saisie faite pendant l'enregistrement est gardee. */
const toMs = (t: string): number => Math.round(Number(t) * 1000);
function reconcile(): void {
  for (const [shutterId, sent] of pending) {
    const x = (state.status?.volets ?? []).find(d => d.id === shutterId);
    if (!x || x.travel_up_ms !== toMs(sent.up) || x.travel_down_ms !== toMs(sent.down)) continue;
    const draft = drafts.get(shutterId);
    if (draft?.up === sent.up) delete draft.up;
    if (draft?.down === sent.down) delete draft.down;
    if (draft && draft.up === undefined && draft.down === undefined) drafts.delete(shutterId);
    pending.delete(shutterId);
  }
}
watch(() => state.status, reconcile, { immediate: true });
const upTime = computed(() => timeOf(COMMAND.up));
const downTime = computed(() => timeOf(COMMAND.down));
/* Le brouillon garde le texte du champ tel qu'il est tape. Un v-model sur ce champ numerique donne un nombre : remis en
   texte, « 1.0 » devenait « 1 », Vue reecrivait le champ, et le point disparaissait pendant la frappe (1.05 donnait 15). */
function onTimeInput(direction: Direction, e: Event): void {
  if (e.target instanceof HTMLInputElement) setTime(String(id.value), direction, e.target.value);
}

const elapsed = ref(0);
let timer: ReturnType<typeof setInterval> | undefined;
function follow(start: number): void {
  clearInterval(timer);
  elapsed.value = (performance.now() - start) / 1000;
  timer = setInterval(() => { elapsed.value = (performance.now() - start) / 1000; }, TICK_MS);
}
onMounted(() => { if (stopwatch.value) follow(stopwatch.value.start); });   // chrono lance avant un changement d'onglet
onUnmounted(() => clearInterval(timer));
function start(direction: Direction): void {
  const run = { direction, start: performance.now(), id: String(id.value) };
  stopwatch.value = run;
  follow(run.start);
  /* Le chronometre part au clic (comme l'interface d'avant). Si le boitier refuse l'ordre (radio occupee : HTTP 200
     {"ok":0,"busy":1}, ou un echec), le volet n'est pas parti : on arrete ce chronometre, sinon il mesurerait un
     mouvement qui n'a pas eu lieu. */
  const abort = (text: string): void => {
    /* Ce chronometre-ci seulement (un autre a pu partir depuis). Compare par son depart : la ref rend un objet observe
       par Vue, jamais egal a run lui-meme. */
    if (stopwatch.value?.start === run.start) { stopwatch.value = null; clearInterval(timer); }
    toast(text);
  };
  api.sendShutter({ id: run.id, cmd: direction }).then(
    r => { if (!r || r.ok === 0) abort(r?.busy ? t('Émission déjà en cours sur une autre carte, réessaie') : t('Refusé : le volet n\'est pas parti')); },
    () => abort(t('Radio occupée, réessaie dans un instant')));
}
function arrived(): void {
  clearInterval(timer);
  const run = stopwatch.value;
  if (!run) return;
  setTime(run.id, run.direction, ((performance.now() - run.start) / 1000).toFixed(1));   // au volet mesure, meme si on en a choisi un autre
  stopwatch.value = null;
  api.sendShutter({ id: run.id, cmd: COMMAND.stop }).catch(() => {});
}
/* Bornes du temps de course, declarees par le type dans profiles.json (travel_s). */
const bounds = computed(() => (shutter.value ? typeOf(shutter.value).travel_s : undefined) ?? DEFAULT_TRAVEL_S);
const valid = computed(() => Number(upTime.value) > 0 && Number(downTime.value) > 0);
async function save(): Promise<void> {
  const { min, max } = bounds.value;
  const target = String(id.value), up = upTime.value, down = downTime.value;
  if ([up, down].some(t => Number(t) < min || Number(t) > max)) { toast(t('Temps de course entre {0} et {1} s', min, max)); return; }
  try {
    await api.calibrate({ id: target, travel_up_ms: toMs(up), travel_down_ms: toMs(down) });
    toast(t('Calibration enregistrée'));
  } catch { toast(t('Refusé : calibration non enregistrée')); refresh(); return; }
  pending.set(target, { up, down });
  refresh();   // la relecture qui rapporte ces temps efface le brouillon (reconcile)
}
const seconds = (x: number): string => `${decimal(x.toFixed(1))} s`;
const stopwatches = computed<{ direction: Direction; symbol: string; go: string; stop: string }[]>(() => [
  { direction: COMMAND.down, symbol: '▼', go: t('Démarrer la descente'), stop: t('Arrivé en bas') },
  { direction: COMMAND.up, symbol: '▲', go: t('Démarrer la montée'), stop: t('Arrivé en haut') },
]);
const shown = (direction: Direction): string => (stopwatch.value?.direction === direction ? seconds(elapsed.value)
  : (timeOf(direction) ? `${decimal(timeOf(direction))} s` : seconds(0)));
</script>

<template>
  <OpCard :title="t('Calibrer la position')" :sub="t('Le moteur ne renvoie pas sa position : on mesure le temps de course pour estimer le pourcentage.')">
    <div class="calibration">
      <OpStatline v-if="state.status && !state.status.listening" :tone="TONE.warning"><RichText :text="t('<b>Suivi de position inactif.</b> Active « Écoute RF permanente » dans <link>Système › Appareil</link> : sans elle, la calibration ne sert à rien.')">
        <template #link="{ text }"><button type="button" class="back-link" @click="navigate(`${TAB.system}/${SECTION.device}`)">{{ text }}</button></template></RichText></OpStatline>
      <OpField :label="t('Volet')" control="calib-shutter">
        <OpSelect id="calib-shutter" v-model="id" :options="shutters.map(x => ({ value: x.id, label: x.id }))" :disabled="!!stopwatch" />
      </OpField>
      <ol class="steps">
        <li><RichText :text="t('Volet en <b>butée haute</b> : <b>Démarrer la descente</b>, puis <b>Arrivé en bas</b> quand il s\'arrête.')" /></li>
        <li>{{ t('Pareil pour la montée, depuis la butée basse.') }}</li>
      </ol>
      <div class="stopwatches">
        <div v-for="c in stopwatches" :key="c.direction" class="stopwatch" :class="{ running: stopwatch?.direction === c.direction }">
          <OpButton :disabled="!!stopwatch || state.radioBusy || !shutter" @click="start(c.direction)">{{ c.symbol }} {{ c.go }}</OpButton>
          <OpButton :variant="stopwatch?.direction === c.direction ? BUTTON.primary : BUTTON.normal" :disabled="stopwatch?.direction !== c.direction" @click="arrived">
            {{ c.stop }} · <b class="mono">{{ shown(c.direction) }}</b></OpButton>
        </div>
      </div>
      <OpField :label="t('Ou saisis les temps à la main (secondes)')">
        <div class="grid two">
          <input :value="upTime" class="op-input mono" type="number" step="0.1" min="0" :placeholder="t('Montée (s)')" :aria-label="t('Temps de montée en secondes')"
                 @input="e => onTimeInput(COMMAND.up, e)">
          <input :value="downTime" class="op-input mono" type="number" step="0.1" min="0" :placeholder="t('Descente (s)')" :aria-label="t('Temps de descente en secondes')"
                 @input="e => onTimeInput(COMMAND.down, e)">
        </div>
      </OpField>
      <div class="row end"><OpButton :variant="BUTTON.primary" :disabled="!valid || !!stopwatch" @click="save">{{ t('Enregistrer la calibration') }}</OpButton></div>
    </div>
  </OpCard>
</template>

<style scoped>
.calibration{display:grid;gap:14px}
.steps{margin:0;padding-left:1.3em;display:grid;gap:4px;font-size:.88rem;color:var(--muted)}
.stopwatches{display:grid;gap:9px}
.stopwatch{display:flex;flex-wrap:wrap;gap:9px}
.mono{font-family:var(--mono);font-variant-numeric:tabular-nums}
</style>
