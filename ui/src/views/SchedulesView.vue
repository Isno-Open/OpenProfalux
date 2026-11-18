<script setup lang="ts">
// Programmations : les horaires executes par le boitier (sched_task.c), meme sans Home Assistant. La liste se
// modifie ici, puis part en entier (POST /api/sched) : le boitier la controle (sched_check) et dit pourquoi il
// refuse. Elle est copiee une fois : la relecture du statut toutes les 3 s n'ecrase pas la saisie en cours.
import { computed, onMounted, ref } from 'vue';
import { state, toast } from '../store';
import api from '../api/index';
import type { Device, SchedProgramStatus, SchedStatus, SchedUpdate } from '../api/types';
import {
  BUTTON, DEVICE_TYPE_CODE, SCHED_ACTION, SCHED_LIMITS, TARGET_KIND, TONE, WEEKDAYS_MASK,
  type SchedAction, type TargetKind, type Tone,
} from '../domain';
import OpCard from '../components/base/OpCard.vue';
import OpField from '../components/base/OpField.vue';
import OpSwitch from '../components/base/OpSwitch.vue';
import OpButton from '../components/base/OpButton.vue';
import OpStatline from '../components/base/OpStatline.vue';
import OpChip from '../components/base/OpChip.vue';

const DAY_LETTERS = ['L', 'M', 'M', 'J', 'V', 'S', 'D'];
const DAY_NAMES = ['lundi', 'mardi', 'mercredi', 'jeudi', 'vendredi', 'samedi', 'dimanche'];
const ACTION_CHOICES: { value: SchedAction; label: string }[] = [
  { value: SCHED_ACTION.up, label: 'Ouvrir' },
  { value: SCHED_ACTION.down, label: 'Fermer' },
  { value: SCHED_ACTION.stop, label: 'Stop' },
  { value: SCHED_ACTION.position, label: 'Position' },
];
/* Une position par defaut, pour un nouveau programme (utilisee seulement si on choisit Position). */
const DEFAULT_POSITION = 50;

const info = ref<SchedStatus | null>(null);   // derniere reponse du boitier : heure, prochain declenchement
const presence = ref(false);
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
const programs = ref<SchedProgramStatus[]>([]);
const refusal = ref('');
const sending = ref(false);

/* Les cibles possibles, d'apres le statut : volets, centrales et zones. Jamais un portail, ni une centrale qui
   en contient un (le boitier refuserait : un horaire ne doit pas ouvrir le portail en ton absence). */
const devices = computed(() => state.status?.volets ?? []);
const byId = computed(() => new Map(devices.value.map(d => [d.id, d])));
const isShutter = (d: Device): boolean => (d.type ?? DEVICE_TYPE_CODE.shutter) === DEVICE_TYPE_CODE.shutter;
/* Comme shutters_target_kind (shutters.c). */
function targetKind(id: string): TargetKind {
  const d = byId.value.get(id);
  if (!d) return TARGET_KIND.none;
  if (d.central) {
    const members = (d.members || '').split(',').map(m => byId.value.get(m.trim()));
    return members.some(m => m && !m.central && !m.zone && !isShutter(m)) ? TARGET_KIND.centralMixed : TARGET_KIND.central;
  }
  if (d.zone) return TARGET_KIND.zone;
  return isShutter(d) ? TARGET_KIND.shutter : TARGET_KIND.notShutter;
}
const PROGRAMMABLE: readonly TargetKind[] = [TARGET_KIND.shutter, TARGET_KIND.central, TARGET_KIND.zone];
const groups = computed(() => [
  { label: 'Volets', kind: TARGET_KIND.shutter },
  { label: 'Centrales', kind: TARGET_KIND.central },
  { label: 'Zones', kind: TARGET_KIND.zone },
].map(g => ({ label: g.label, ids: devices.value.filter(d => targetKind(d.id) === g.kind).map(d => d.id) }))
  .filter(g => g.ids.length));
const isValidTarget = (id: string): boolean => PROGRAMMABLE.includes(targetKind(id));
const isCalibrated = (id: string): boolean => {
  const d = byId.value.get(id);
  return !!d && (d.travel_up_ms ?? 0) > 0 && (d.travel_down_ms ?? 0) > 0;
};

/* Tant que les horaires ne sont pas lus (info nulle), rien ne s'enregistre : la liste est encore vide, et l'envoyer
   effacerait les programmes du boitier. */
async function load(): Promise<void> {
  const d = await api.schedules().catch(() => null);
  if (!d) { refusal.value = 'Lecture des horaires impossible : le boîtier répond-il ?'; return; }
  refusal.value = '';
  info.value = d;
  presence.value = !!d.presence;
  jitter.value = d.ecart || SCHED_LIMITS.jitterDefault;
  programs.value = d.programmes.map(p => ({ ...p }));
}
onMounted(load);

const header = computed<{ tone: Tone; text: string }>(() => {
  const d = info.value;
  if (!d) return { tone: TONE.neutral, text: 'Lecture des horaires…' };
  if (!d.synchro) return { tone: TONE.danger, text: 'Heure inconnue : rien ne s\'exécute tant que le boîtier n\'a pas pris l\'heure sur Internet.' };
  const next = d.prochain;
  const when = next ? (next.dans_jours === 0 ? 'aujourd\'hui' : next.dans_jours === 1 ? 'demain' : next.jour) : '';
  return {
    tone: TONE.ok,
    text: `Heure du boîtier : ${d.maintenant}` + (next ? ` · prochain : programme ${next.programme}, ${when} à ${next.heure}` : ' · aucun programme à venir'),
  };
});

/* La ligne sous un programme : ce qui ne va pas, sinon ce qu'il fait aujourd'hui. */
interface Hint { alert: boolean; text: string }
function programHint(p: SchedProgramStatus): Hint | null {
  const kind = targetKind(p.cible);
  const isPosition = p.action === SCHED_ACTION.position;
  if (kind === TARGET_KIND.none) return { alert: true, text: 'Cible introuvable (volet renommé ou supprimé ?) : choisis-en une autre.' };
  if (kind === TARGET_KIND.notShutter) return { alert: true, text: 'Un portail ne se programme pas : choisis un volet, une centrale ou une zone.' };
  if (kind === TARGET_KIND.centralMixed) return { alert: true, text: 'Cette centrale contient un portail : elle ne se programme pas.' };
  if (isPosition && kind === TARGET_KIND.central) return { alert: true, text: 'Position impossible vers une centrale.' };
  if (isPosition && kind === TARGET_KIND.zone) return { alert: true, text: 'Position impossible vers une zone.' };
  const parts: string[] = [];
  if (p.aujourdhui) parts.push(`Aujourd'hui à ${p.aujourdhui}${p.fait ? ' · fait' : ''}`);
  if (isPosition && !isCalibrated(p.cible)) parts.push('position approximative : volet non calibré');
  return parts.length ? { alert: false, text: parts.join(' · ') } : null;
}
const hints = computed(() => programs.value.map(programHint));

/* L'heure du jour relue ne vaut plus des que l'heure ou les jours changent : on l'efface jusqu'a l'enregistrement. */
function forgetToday(p: SchedProgramStatus): void { delete p.aujourdhui; delete p.fait; }
function toggleDay(p: SchedProgramStatus, bit: number): void { p.jours ^= 1 << bit; forgetToday(p); }
function addProgram(): void {
  const max = limits.value.programs;
  if (programs.value.length >= max) { toast(`${max} programmes au plus`); return; }
  const first = groups.value[0];
  /* « heure variable » cochee d'office seulement si la simulation est active. */
  programs.value.push({
    actif: true, jours: WEEKDAYS_MASK, heure: '07:30', cible: first?.ids[0] ?? '', action: SCHED_ACTION.up,
    position: DEFAULT_POSITION, varier: presence.value,
  });
}
/* Un entier dans les bornes, comme sched_int_in (sched.c). Rien n'est ramene en silence dans les bornes : une
   valeur fausse est signalee, avec le texte du boitier, et rien ne part. */
const isIntIn = (v: unknown, lo: number, hi: number): v is number => typeof v === 'number' && Number.isInteger(v) && v >= lo && v <= hi;
function inputProblem(): string {
  const l = limits.value;
  if (!isIntIn(jitter.value, l.jitterMin, l.jitterMax)) return `écart de présence hors de ${l.jitterMin} à ${l.jitterMax} min`;
  for (const [i, p] of programs.value.entries()) {
    if (p.action === SCHED_ACTION.position && !isIntIn(p.position, 0, l.positionMax)) return `programme ${i + 1} : position hors de 0 à ${l.positionMax} %`;
  }
  return '';
}
async function save(): Promise<void> {
  refusal.value = '';
  const problem = inputProblem();
  if (problem) { refusal.value = `À corriger : ${problem}`; return; }
  const body: SchedUpdate = {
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
  try { await api.saveSchedules(body); toast('Programmations enregistrées'); await load(); }
  catch (e) { refusal.value = `Refusé : ${e}`; }
  finally { sending.value = false; }
}
</script>

<template>
  <OpCard title="Programmations" sub="Le boîtier ouvre et ferme tout seul, même sans Home Assistant (ou quand il est en panne).">
    <fieldset class="stack" :disabled="sending">
      <OpStatline :tone="header.tone"><b>{{ header.text }}</b></OpStatline>

      <div class="option">
        <OpSwitch v-model="presence">Simulation de présence</OpSwitch>
        <p class="hint">Quand tu pars : l'heure des programmes à « heure variable » change chaque jour au hasard dans l'écart choisi.
          Les autres gardent leur heure exacte.</p>
      </div>
      <OpField :label="`Écart de la simulation, en minutes avant ou après l'heure (${limits.jitterMin} à ${limits.jitterMax})`" control="sched-jitter">
        <input id="sched-jitter" v-model.number="jitter" class="op-input narrow" type="number" :min="limits.jitterMin" :max="limits.jitterMax">
      </OpField>

      <h3 class="section-title">Programmes <span class="count">{{ programs.length }} / {{ limits.programs }}</span></h3>
      <p v-if="info && !programs.length" class="hint">Aucun programme pour l'instant.</p>
      <div v-for="(p, i) in programs" :key="i" class="program" :class="{ off: !p.actif }">
        <div class="line">
          <span class="num" aria-hidden="true">{{ i + 1 }}</span>
          <OpSwitch v-model="p.actif" :title="p.actif ? 'Programme actif' : 'Programme en pause'"><span class="sr-only">Programme {{ i + 1 }} actif</span></OpSwitch>
          <input v-model="p.heure" type="time" class="op-input time" :aria-label="`Heure du programme ${i + 1}`" @change="forgetToday(p)">
          <span class="days" role="group" :aria-label="`Jours du programme ${i + 1}`">
            <OpChip v-for="(letter, bit) in DAY_LETTERS" :key="bit" :on="!!((p.jours >> bit) & 1)" :title="DAY_NAMES[bit]" :aria-label="DAY_NAMES[bit]" @click="toggleDay(p, bit)">{{ letter }}</OpChip>
          </span>
          <OpButton small :variant="BUTTON.ghost" class="remove" :title="`Supprimer le programme ${i + 1}`" @click="programs.splice(i, 1)">Supprimer</OpButton>
        </div>
        <div class="line">
          <select v-model="p.cible" class="op-input op-select target" :aria-label="`Cible du programme ${i + 1}`">
            <option v-if="!isValidTarget(p.cible)" :value="p.cible">⚠️ {{ p.cible || '(aucune)' }}</option>
            <optgroup v-for="g in groups" :key="g.label" :label="g.label">
              <option v-for="id in g.ids" :key="id" :value="id">{{ id }}</option>
            </optgroup>
          </select>
          <select v-model="p.action" class="op-input op-select action" :aria-label="`Action du programme ${i + 1}`">
            <option v-for="a in ACTION_CHOICES" :key="a.value" :value="a.value">{{ a.label }}</option>
          </select>
          <label v-if="p.action === SCHED_ACTION.position" class="position">
            <input v-model.number="p.position" type="number" min="0" :max="limits.positionMax" class="op-input narrow" :aria-label="`Position du programme ${i + 1}, en % de fermeture`"> % fermé
          </label>
          <label class="vary" :class="{ dimmed: !presence }" :title="presence ? 'Chaque jour, l\'heure change au hasard dans l\'écart choisi' : 'Active d\'abord la simulation de présence'">
            <input v-model="p.varier" type="checkbox" :disabled="!presence"> heure variable en simulation de présence
          </label>
        </div>
        <p v-if="hints[i]" class="hint" :class="{ alert: hints[i]?.alert }">{{ hints[i]?.text }}</p>
      </div>

      <div class="row">
        <OpButton :disabled="!info || programs.length >= limits.programs" @click="addProgram">+ Ajouter un programme</OpButton>
        <OpButton :variant="BUTTON.primary" :disabled="!info || sending" @click="save">Enregistrer</OpButton>
      </div>
      <OpStatline v-if="refusal" :tone="TONE.danger">{{ refusal }}<OpButton v-if="!info" small @click="load">Réessayer</OpButton></OpStatline>
    </fieldset>
  </OpCard>
</template>

<style scoped>
.stack{display:grid;gap:14px;border:0;margin:0;padding:0;min-width:0}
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
