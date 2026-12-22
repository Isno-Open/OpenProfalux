<script setup lang="ts">
// Programmations : les horaires executes par le boitier (sched_task.c), meme sans Home Assistant. La liste se
// modifie ici, puis part en entier (POST /api/sched) : le boitier la controle (sched_check) et dit pourquoi il
// refuse. Elle est copiee une fois dans un brouillon ; l'etat du boitier (heure, prochain declenchement, fait)
// est relu regulierement a cote, sans toucher a la saisie en cours.
import { computed, onMounted, onUnmounted, ref } from 'vue';
import { state, toast } from '../store';
import api from '../api/index';
import { isIntIn, targetKindOf } from '../schedules';
import type { SchedProgram, SchedProgramStatus, SchedStatus, SchedUpdate } from '../api/types';
import {
  BUTTON, SCHED_ACTION, SCHED_LIMITS, TARGET_KIND, TONE, WEEKDAYS_MASK,
  type SchedAction, type TargetKind, type Tone,
} from '../domain';
import OpCard from '#isno-ui/components/OpCard.vue';
import OpField from '#isno-ui/components/OpField.vue';
import OpSwitch from '#isno-ui/components/OpSwitch.vue';
import OpButton from '#isno-ui/components/OpButton.vue';
import OpStatline from '#isno-ui/components/OpStatline.vue';
import OpChip from '#isno-ui/components/OpChip.vue';
import { firmwareText, locale, t } from '../i18n/index';

/* Les jours, du lundi au dimanche, dans la langue choisie : « L » et « lundi ». Le 1er janvier 2024 est un lundi. */
const MONDAY = Date.UTC(2024, 0, 1), DAY_MS = 86400000;
const dayNames = (weekday: 'narrow' | 'long'): string[] => {
  const format = new Intl.DateTimeFormat(locale(), { weekday, timeZone: 'UTC' });
  return [0, 1, 2, 3, 4, 5, 6].map(d => format.format(MONDAY + d * DAY_MS));
};
const dayLetters = computed(() => dayNames('narrow'));
const dayTitles = computed(() => dayNames('long'));
const actionChoices = computed<{ value: SchedAction; label: string }[]>(() => [
  { value: SCHED_ACTION.up, label: t('Ouvrir') },
  { value: SCHED_ACTION.down, label: t('Fermer') },
  { value: SCHED_ACTION.stop, label: t('Stop') },
  { value: SCHED_ACTION.position, label: t('Position') },
]);
/* Une position par defaut, pour un nouveau programme (utilisee seulement si on choisit Position). */
const DEFAULT_POSITION = 50;
/* Relecture de l'etat des horaires : l'heure du boitier, le prochain declenchement et « fait » avancent seuls. */
const REFRESH_MS = 15000;

const info = ref<SchedStatus | null>(null);   // derniere reponse du boitier : heure, prochain, programmes enregistres
const presence = ref(false);
/* Generation de la liste sur laquelle le brouillon est compose (pas celle des relectures) : elle part avec la liste,
   et le boitier refuse si ses horaires ont change entre-temps. */
const draftGeneration = ref<number | null>(null);
const jitter = ref<number | ''>(SCHED_LIMITS.jitterDefault);   // '' : champ vide (v-model.number)
/* Les bornes du boitier (champ limites), sinon celles de domain.ts. */
const limits = computed(() => {
  const l = info.value?.limites;
  return {
    programs: l?.programmes || SCHED_LIMITS.programs,
    jitterMin: l?.ecart_min || SCHED_LIMITS.jitterMin,
    jitterMax: l?.ecart_max || SCHED_LIMITS.jitterMax,
    positionMax: l?.position_max || SCHED_LIMITS.positionMax,
  };
});
const programs = ref<SchedProgram[]>([]);   // le brouillon, seul modifie par la saisie
const loaded = ref(false);                   // brouillon rempli depuis le boitier : avant, rien ne se saisit
const stale = ref(false);                    // derniere relecture ratee : l'etat affiche peut etre depasse
const refusal = ref('');
const sending = ref(false);

/* Les cibles possibles, d'apres le statut : volets, centrales et zones. Jamais un portail, ni une centrale ou une
   zone qui en ferait bouger un (le boitier refuserait : un horaire ne doit pas ouvrir le portail en ton absence). */
const devices = computed(() => state.status?.volets ?? []);
/* Le statut des volets pas encore lu (ouverture directe de l'onglet) : on ne sait rien des cibles, et aucune ne doit
   passer pour introuvable en attendant. */
const statusKnown = computed(() => !!state.status);
const byId = computed(() => new Map(devices.value.map(d => [d.id, d])));
/* Comme sched_target_kind (sched.c) : la regle partagee avec les fausses donnees (schedules.ts). */
const targetKind = (id: string): TargetKind => targetKindOf(i => byId.value.get(i), id);
const PROGRAMMABLE: readonly TargetKind[] = [TARGET_KIND.shutter, TARGET_KIND.central, TARGET_KIND.zone];
const groups = computed(() => [
  { label: t('Volets'), kind: TARGET_KIND.shutter },
  { label: t('Centrales'), kind: TARGET_KIND.central },
  { label: t('Zones'), kind: TARGET_KIND.zone },
].map(g => ({ label: g.label, ids: devices.value.filter(d => targetKind(d.id) === g.kind).map(d => d.id) }))
  .filter(g => g.ids.length));
const isValidTarget = (id: string): boolean => PROGRAMMABLE.includes(targetKind(id));
const isCalibrated = (id: string): boolean => {
  const d = byId.value.get(id);
  return !!d && (d.travel_up_ms ?? 0) > 0 && (d.travel_down_ms ?? 0) > 0;
};

/* Les champs d'un programme qui s'enregistrent (sans l'etat du jour) : la copie mise dans le brouillon. */
const editable = (p: SchedProgram): SchedProgram => ({
  actif: p.actif, jours: p.jours, heure: p.heure, cible: p.cible, action: p.action, position: p.position, varier: p.varier,
});
/* Lectures numerotees : une reponse partie avant une lecture deja appliquee (celle qui suit un enregistrement)
   arrive trop tard et ne doit pas la remplacer. */
let requested = 0;
let applied = 0;
/* Lit l'etat des horaires. withDraft : remplit aussi le brouillon (ouverture, apres un enregistrement, Reessayer) ;
   sinon, seul l'etat du boitier change, et la saisie en cours reste. Tant que les horaires ne sont pas lus, rien ne
   s'enregistre : la liste encore vide, envoyee, effacerait les programmes du boitier. */
async function read(withDraft: boolean): Promise<void> {
  const ticket = ++requested;
  const d = await api.schedules().catch(() => null);
  if (ticket < applied) return;
  if (!d) {
    if (!loaded.value) refusal.value = t('Lecture des horaires impossible : le boîtier répond-il ?');
    else stale.value = true;
    return;
  }
  applied = ticket;
  info.value = d;
  stale.value = false;
  if (!withDraft && loaded.value) return;
  if (!loaded.value) refusal.value = '';
  presence.value = !!d.presence;
  jitter.value = d.ecart || SCHED_LIMITS.jitterDefault;
  programs.value = d.programmes.map(editable);
  draftGeneration.value = d.generation;
  loaded.value = true;
}
const load = (): Promise<void> => read(true);
let refreshTimer: ReturnType<typeof setInterval> | undefined;
onMounted(() => {
  load();
  refreshTimer = setInterval(() => { if (!sending.value) read(false); }, REFRESH_MS);
});
onUnmounted(() => clearInterval(refreshTimer));

const header = computed<{ tone: Tone; text: string }>(() => {
  const d = info.value;
  if (!d) return { tone: TONE.neutral, text: t('Lecture des horaires…') };
  if (!d.synchro) return { tone: TONE.danger, text: t('Heure inconnue : rien ne s\'exécute tant que le boîtier n\'a pas pris l\'heure sur Internet.') };
  const next = d.prochain;
  const when = next ? (next.dans_jours === 0 ? t('aujourd\'hui') : next.dans_jours === 1 ? t('demain') : firmwareText(next.jour)) : '';
  /* « jeu. 14:32 » : le jour abrege vient du firmware. */
  const clock = (d.maintenant ?? '').split(' ').map(word => firmwareText(word)).join(' ');
  const text = [t('Heure du boîtier : {0}', clock), next ? t('prochain : programme {0}, {1} à {2}', next.programme, when, next.heure) : t('aucun programme à venir')].join(' · ');
  /* Relecture ratee : l'heure et le prochain declenchement datent de la derniere lecture reussie, on le dit. */
  return stale.value ? { tone: TONE.warning, text: t('{0} · boîtier injoignable, état peut-être dépassé', text) } : { tone: TONE.ok, text };
});

/* L'etat du jour d'un programme du brouillon : ce que le boitier fait aujourd'hui avec la liste enregistree, relu
   avec lui. Il ne s'affiche que si ce programme n'a pas ete modifie depuis : sinon il decrirait un autre programme
   que celui de la carte, jusqu'a l'enregistrement. */
const sameProgram = (a: SchedProgram, b: SchedProgram): boolean =>
  a.actif === b.actif && a.jours === b.jours && a.heure === b.heure && a.cible === b.cible && a.action === b.action
  && a.position === b.position && a.varier === b.varier;
function todayOf(i: number): SchedProgramStatus | null {
  const d = info.value, saved = d?.programmes[i], p = programs.value[i];
  if (!d || !saved || !p) return null;
  return sameProgram(p, saved) ? saved : null;
}
/* La ligne sous un programme : ce qui ne va pas, sinon ce qu'il fait aujourd'hui. */
interface Hint { alert: boolean; text: string }
function programHint(p: SchedProgram, i: number): Hint | null {
  const kind = targetKind(p.cible);
  const isPosition = p.action === SCHED_ACTION.position;
  const today = todayOf(i);
  const todayText = !today?.aujourdhui ? '' : today.fait ? t('Aujourd\'hui à {0} · fait', today.aujourdhui) : t('Aujourd\'hui à {0}', today.aujourdhui);
  if (!statusKnown.value) return todayText ? { alert: false, text: todayText } : null;   // cibles pas encore connues
  if (kind === TARGET_KIND.none) return { alert: true, text: t('Cible introuvable (volet renommé ou supprimé ?) : choisis-en une autre.') };
  if (kind === TARGET_KIND.notShutter) return { alert: true, text: t('Un portail ne se programme pas : choisis un volet, une centrale ou une zone.') };
  if (kind === TARGET_KIND.centralMixed) return { alert: true, text: t('Cette centrale contient un portail : elle ne se programme pas.') };
  if (kind === TARGET_KIND.zoneMixed) return { alert: true, text: t('Cette zone fait suivre un portail : elle ne se programme pas.') };
  if (isPosition && kind === TARGET_KIND.central) return { alert: true, text: t('Position impossible vers une centrale.') };
  if (isPosition && kind === TARGET_KIND.zone) return { alert: true, text: t('Position impossible vers une zone.') };
  const parts: string[] = [];
  if (todayText) parts.push(todayText);
  if (isPosition && !isCalibrated(p.cible)) parts.push(t('position approximative : volet non calibré'));
  return parts.length ? { alert: false, text: parts.join(' · ') } : null;
}
const hints = computed(() => programs.value.map((p, i) => programHint(p, i)));

function toggleDay(p: SchedProgram, bit: number): void { p.jours ^= 1 << bit; }
function addProgram(): void {
  const max = limits.value.programs;
  if (programs.value.length >= max) { toast(t('{0} programmes au plus', max)); return; }
  const first = groups.value[0];
  /* « heure variable » cochee d'office seulement si la simulation est active. */
  programs.value.push({
    actif: true, jours: WEEKDAYS_MASK, heure: '07:30', cible: first?.ids[0] ?? '', action: SCHED_ACTION.up,
    position: DEFAULT_POSITION, varier: presence.value,
  });
}
/* Une valeur hors bornes (isIntIn, comme sched_int_in) est signalee, avec le texte du boitier, et rien ne part. */
function inputProblem(): string {
  const l = limits.value;
  if (!isIntIn(jitter.value, l.jitterMin, l.jitterMax)) return t('écart de présence absent ou hors de {0} à {1} min', l.jitterMin, l.jitterMax);
  for (const [i, p] of programs.value.entries()) {
    if (p.action === SCHED_ACTION.position && !isIntIn(p.position, 0, l.positionMax)) return t('programme {0} : position hors de 0 à {1} %', i + 1, l.positionMax);
  }
  return '';
}
async function save(): Promise<void> {
  refusal.value = '';
  const problem = inputProblem();
  if (problem) { refusal.value = t('À corriger : {0}', problem); return; }
  if (draftGeneration.value === null) { refusal.value = t('Horaires du boîtier pas encore lus : rien à enregistrer.'); return; }
  const body: SchedUpdate = {
    generation: draftGeneration.value,
    presence: presence.value,
    ecart: Number(jitter.value),
    programmes: programs.value.map(p => ({
      actif: !!p.actif, jours: p.jours, heure: p.heure, cible: p.cible, action: p.action,
      /* La position ne sert qu'a l'action position (controlee plus haut) : ailleurs, sa valeur n'a pas d'effet. */
      position: isIntIn(p.position, 0, limits.value.positionMax) ? p.position : 0, varier: !!p.varier,
    })),
  };
  /* Le formulaire est grise pendant l'envoi et la relecture qui suit : une saisie faite entre-temps serait effacee
     par cette relecture. */
  sending.value = true;
  try { await api.saveSchedules(body); toast(t('Programmations enregistrées')); await load(); }
  catch (e) { refusal.value = t('Refusé : {0}', firmwareText(String(e))); }
  finally { sending.value = false; }
}
</script>

<template>
  <OpCard :title="t('Programmations')" :sub="t('Le boîtier ouvre et ferme tout seul, même sans Home Assistant (ou quand il est en panne).')">
    <fieldset class="stack" :disabled="sending || !loaded">
      <OpStatline :tone="header.tone"><b>{{ header.text }}</b></OpStatline>

      <div class="option">
        <OpSwitch v-model="presence">{{ t('Simulation de présence') }}</OpSwitch>
        <p class="hint">{{ t('Quand tu pars : l\'heure des programmes à « heure variable » change chaque jour au hasard dans l\'écart choisi. Les autres gardent leur heure exacte.') }}</p>
      </div>
      <OpField :label="t('Écart de la simulation, en minutes avant ou après l\'heure ({0} à {1})', limits.jitterMin, limits.jitterMax)" control="sched-jitter">
        <input id="sched-jitter" v-model.number="jitter" class="op-input narrow" type="number" :min="limits.jitterMin" :max="limits.jitterMax">
      </OpField>

      <h3 class="section-title">{{ t('Programmes') }} <span class="count">{{ programs.length }} / {{ limits.programs }}</span></h3>
      <p v-if="loaded && !programs.length" class="hint">{{ t('Aucun programme pour l\'instant.') }}</p>
      <div v-for="(p, i) in programs" :key="i" class="program" :class="{ off: !p.actif }">
        <div class="line">
          <span class="num" aria-hidden="true">{{ i + 1 }}</span>
          <OpSwitch v-model="p.actif" :title="p.actif ? t('Programme actif') : t('Programme en pause')"><span class="sr-only">{{ t('Programme {0} actif', i + 1) }}</span></OpSwitch>
          <input v-model="p.heure" type="time" class="op-input time" :aria-label="t('Heure du programme {0}', i + 1)">
          <span class="days" role="group" :aria-label="t('Jours du programme {0}', i + 1)">
            <OpChip v-for="(letter, bit) in dayLetters" :key="bit" :on="!!((p.jours >> bit) & 1)" :title="dayTitles[bit]" :aria-label="dayTitles[bit]" @click="toggleDay(p, bit)">{{ letter }}</OpChip>
          </span>
          <OpButton small :variant="BUTTON.ghost" class="remove" :title="t('Supprimer le programme {0}', i + 1)" @click="programs.splice(i, 1)">{{ t('Supprimer') }}</OpButton>
        </div>
        <div class="line">
          <select v-model="p.cible" class="op-input op-select target" :aria-label="t('Cible du programme {0}', i + 1)">
            <option v-if="!statusKnown || !isValidTarget(p.cible)" :value="p.cible">{{ statusKnown ? '⚠️ ' : '' }}{{ p.cible || t('(aucune)') }}</option>
            <optgroup v-for="g in groups" :key="g.label" :label="g.label">
              <option v-for="id in g.ids" :key="id" :value="id">{{ id }}</option>
            </optgroup>
          </select>
          <select v-model="p.action" class="op-input op-select action" :aria-label="t('Action du programme {0}', i + 1)">
            <option v-for="a in actionChoices" :key="a.value" :value="a.value">{{ a.label }}</option>
          </select>
          <label v-if="p.action === SCHED_ACTION.position" class="position">
            <input v-model.number="p.position" type="number" min="0" :max="limits.positionMax" class="op-input narrow" :aria-label="t('Position du programme {0}, en % de fermeture', i + 1)"> {{ t('% fermé') }}
          </label>
          <label class="vary" :class="{ dimmed: !presence }" :title="presence ? t('Chaque jour, l\'heure change au hasard dans l\'écart choisi') : t('Active d\'abord la simulation de présence')">
            <input v-model="p.varier" type="checkbox" :disabled="!presence"> {{ t('heure variable en simulation de présence') }}
          </label>
        </div>
        <p v-if="hints[i]" class="hint" :class="{ alert: hints[i]?.alert }">{{ hints[i]?.text }}</p>
      </div>

      <div class="row">
        <OpButton :disabled="!loaded || programs.length >= limits.programs" @click="addProgram">{{ t('+ Ajouter un programme') }}</OpButton>
        <OpButton :variant="BUTTON.primary" :disabled="!loaded || sending" @click="save">{{ t('Enregistrer') }}</OpButton>
      </div>
    </fieldset>
    <!-- Hors du formulaire grise : « Réessayer » reste actif tant que les horaires ne sont pas lus. -->
    <OpStatline v-if="refusal" class="refusal" :tone="TONE.danger">{{ refusal }}<OpButton v-if="!loaded" small @click="load">{{ t('Réessayer') }}</OpButton></OpStatline>
  </OpCard>
</template>

<style scoped>
.stack{display:grid;gap:14px;border:0;margin:0;padding:0;min-width:0}
.refusal{margin-top:14px}
.option{display:grid;gap:4px}
.option .hint{padding-left:48px}
.narrow{max-width:7em}
.section-title{display:flex;align-items:center;gap:8px}
.count{font-size:.75rem;font-weight:600;color:var(--muted)}
.program{display:grid;gap:10px;padding:12px 14px;border:1px solid var(--border);border-radius:var(--radius-sm);background:var(--surface-2)}
.program.off{opacity:.6}
.line{display:flex;flex-wrap:wrap;gap:8px 10px;align-items:center}
.num{display:inline-grid;place-items:center;min-width:1.7em;height:1.7em;border-radius:999px;background:var(--accent-weak);color:var(--accent);font-size:.8rem;font-weight:700}
.sr-only{position:absolute;width:1px;height:1px;overflow:hidden;clip:rect(0 0 0 0)}
.time{width:auto;padding:6px 8px}
.days{display:inline-flex;flex-wrap:wrap;gap:4px}
.days :deep(.op-chip){padding:4px 10px;font-size:.8rem;min-width:2.2em;justify-content:center}
.remove{margin-left:auto}
.target{flex:1 1 12em;width:auto;min-width:0}
.action{flex:0 1 9em;width:auto}
.position{display:inline-flex;align-items:center;gap:6px;font-size:.88rem;white-space:nowrap}
.vary{display:inline-flex;align-items:center;gap:6px;font-size:.84rem;color:var(--muted)}
.vary input{accent-color:var(--accent)}
.vary.dimmed{opacity:.45;cursor:not-allowed}
.hint.alert{color:var(--warn)}
.program .op-input{background:var(--surface)}
</style>
