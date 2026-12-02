<script lang="ts">
// L'ecran d'ajout UNIQUE (#134, etape 8) : il deroule la procedure que le protocole du profil choisi declare
// (profiles.json, procedures), avec les textes du profil (lib/procedure.ts). L'ecran ne sait pas quelles etapes un
// moteur demande : il les lit. Ce qui parle a l'API d'une methode (identifier, capturer, emettre, piloter,
// enregistrer) est dans son pilote (add/). Adresse : #remotes/ajout/<profil>.
import { reactive } from 'vue';

/* L'avancement vit hors de l'ecran, qui est demonte a chaque changement d'onglet : par profil, l'index de l'etape en
   cours, et l'echeance de chaque confirmation (elle court aussi pendant un aller-retour). */
const progress = reactive<Record<string, number>>({});
const deadlines = reactive<Record<string, number>>({});
const saved = reactive<Record<string, string>>({});   // profil -> nom de l'appareil enregistre a la fin
</script>

<script setup lang="ts">
import { computed, type Component } from 'vue';
import { route, navigate } from '../../router';
import { profileById, mhz, METHOD_SENTENCE } from '../../profiles';
import { BUTTON, FLOW, SECTION, TAB, TONE } from '../../domain';
import { STEP_KIND, retryFrom, type ProcedureStep } from '../../lib/procedure';
import OpCard from '../../components/base/OpCard.vue';
import OpButton from '../../components/base/OpButton.vue';
import OpStatline from '../../components/base/OpStatline.vue';
import OpSteps from '../../components/base/OpSteps.vue';
import type { Drivers } from './add/driver';
import { copyDriver } from './add/copy';
import { pfxDriver } from './add/pfx';
import { somfyDriver } from './add/somfy';
import AddInstruction from './add/AddInstruction.vue';
import AddEmit from './add/AddEmit.vue';
import AddConfirm from './add/AddConfirm.vue';
import AddTest from './add/AddTest.vue';

const DRIVERS: Drivers = { [FLOW.learn]: copyDriver, [FLOW.replay]: copyDriver, [FLOW.enrolPfx]: pfxDriver, [FLOW.createSomfy]: somfyDriver };

/* L'adresse est lue une fois : l'ecran est reconstruit a chaque adresse (DevicesView). */
const profileId = decodeURIComponent(route.rest[0] ?? '');
const profile = computed(() => profileById(profileId));
const driver = computed(() => (profile.value ? DRIVERS[profile.value.flow] : null));

/* La frise : le preambule de la methode, les etapes du protocole, puis l'enregistrement s'il y en a un. */
const PART = { prelude: 'prelude', step: 'step', finish: 'finish' } as const;
type Entry = { part: typeof PART.prelude | typeof PART.finish; label: string } | { part: typeof PART.step; label: string; step: ProcedureStep };
const entries = computed<Entry[]>(() => {
  const d = driver.value, p = profile.value;
  if (!d || !p) return [];
  return [
    ...(d.prelude ? [{ part: PART.prelude, label: 'Créer' } as const] : []),
    ...p.procedure.map(step => ({ part: PART.step, label: step.label, step } as const)),
    ...(d.finish ? [{ part: PART.finish, label: 'Enregistrer' } as const] : []),
  ];
});
const procedureSteps = computed(() => profile.value?.procedure ?? []);
const testIndex = computed(() => entries.value.findIndex(e => e.part === PART.step && e.step.kind === STEP_KIND.test));

const at = computed(() => progress[profileId] ?? 0);
const deadlineKey = (i: number): string => `${profileId}:${i}`;
function setAt(i: number): void {
  progress[profileId] = i;
  const next = entries.value[i];
  if (next?.part === PART.step && next.step.kind === STEP_KIND.confirm) deadlines[deadlineKey(i)] = Date.now() + next.step.waitS * 1000;
  if (i < entries.value.length) delete saved[profileId];
}
const started = (i: number): void => setAt(i);
const done = (i: number): void => setAt(i + 1);
const resumed = (i: number): void => { if (at.value <= i) setAt(i + 1); };
/* Recommencer depuis une confirmation : on revient a la derniere etape recommencable (l'emission). */
function retry(i: number): void {
  const offset = entries.value.findIndex(e => e.part === PART.step);
  setAt(retryFrom(procedureSteps.value, i - offset) + offset);
}
/* Une etape se montre des qu'elle est atteinte ; l'enregistrement, des que l'on teste (on teste puis on nomme). */
const visible = (i: number): boolean => i <= at.value || (entries.value[i]?.part === PART.finish && testIndex.value >= 0 && at.value >= testIndex.value);
function finished(name: string): void { saved[profileId] = name; setAt(entries.value.length); }
function again(): void { delete saved[profileId]; setAt(0); }

/* Le composant d'une etape propre a la methode ; null si elle n'en a pas (le schema le permet, l'ecran le dit). */
const own = (step: ProcedureStep): Component | null => driver.value?.steps[step.kind] ?? null;

const sub = computed(() => {
  const p = profile.value;
  if (!p) return '';
  return `${p.description || METHOD_SENTENCE[p.flow]}${p.freq_khz ? ` · ${mhz(p.freq_khz)}` : ''}`;
});
const back = computed(() => `${TAB.remotes}/${SECTION.add}${profile.value ? `/${encodeURIComponent(profile.value.type)}` : ''}`);
</script>

<template>
  <OpCard :title="profile ? profile.name : 'Ajouter un appareil'" :sub="sub">
    <template #before><button type="button" class="back-link" @click="navigate(back)">‹ Ajouter un appareil</button></template>
    <div class="flow">
      <OpStatline v-if="!profile || !driver" :tone="TONE.danger">Ce profil n'existe pas dans le catalogue de ce boîtier. Reviens à la liste et choisis-en un autre.</OpStatline>
      <template v-else>
        <OpSteps :steps="entries.map(e => e.label)" :current="at" />
        <template v-for="(e, i) in entries" :key="`${i}-${e.label}`">
          <section v-if="visible(i)" class="step" :class="{ done: i < at }">
            <h3 class="section-title">{{ i + 1 }}. {{ e.label }}</h3>
            <component :is="driver.prelude" v-if="e.part === PART.prelude && driver.prelude" :profile="profile"
                       @started="started(i)" @done="done(i)" @resumed="resumed(i)" />
            <component :is="driver.finish" v-else-if="e.part === PART.finish && driver.finish" :profile="profile" @done="finished" />
            <template v-else-if="e.part === PART.step">
              <component :is="own(e.step)" v-if="own(e.step)" :profile="profile" :step="e.step"
                         @started="started(i)" @done="done(i)" @resumed="resumed(i)" />
              <AddInstruction v-else-if="e.step.kind === STEP_KIND.instruction" :step="e.step" :current="i === at" @done="done(i)" />
              <AddEmit v-else-if="e.step.kind === STEP_KIND.emitEnrol && driver.emit" :step="e.step" :emission="driver.emit" :current="i === at"
                       @started="started(i)" @done="done(i)" />
              <AddConfirm v-else-if="e.step.kind === STEP_KIND.confirm" :step="e.step" :deadline="deadlines[deadlineKey(i)] ?? 0" :current="i === at"
                          :can-retry="procedureSteps.some(s => s.retry)" @done="done(i)" @retry="retry(i)" />
              <AddTest v-else-if="e.step.kind === STEP_KIND.test" :profile="profile" :step="e.step" :driver="driver" />
              <OpStatline v-else :tone="TONE.danger">Étape « {{ e.step.kind }} » : cette méthode d'ajout ne sait pas la faire.</OpStatline>
            </template>
          </section>
        </template>
        <OpStatline v-if="saved[profileId]" :tone="TONE.ok">Appareil « {{ saved[profileId] }} » enregistré. Il est dans l'onglet Volets et dans Home Assistant.
          <OpButton small :variant="BUTTON.ghost" @click="navigate(TAB.control)">Aller aux Volets</OpButton>
          <OpButton small :variant="BUTTON.ghost" @click="again">En ajouter un autre</OpButton></OpStatline>
        <OpStatline v-else-if="!driver.finish && testIndex >= 0 && at >= testIndex" :tone="TONE.ok">L'appareil est aussi dans l'onglet <b>Volets</b> et pilotable depuis Home Assistant.
          <OpButton small :variant="BUTTON.ghost" @click="navigate(TAB.control)">Aller aux Volets</OpButton></OpStatline>
      </template>
    </div>
  </OpCard>
</template>

<style scoped>
.flow{display:grid;gap:16px}
.step{display:grid;gap:12px;padding-left:14px;border-left:2px solid var(--accent-line)}
.step.done{border-left-color:color-mix(in srgb,var(--ok) 45%,var(--border))}
</style>
