<script setup lang="ts">
// Ajouter un volet io-homecontrol (enrolement 1W) : c'est la telecommande d'origine qui autorise, le boitier
// s'ajoute comme une telecommande de plus. Trois gestes separes, comme l'ecran de l'interface d'avant :
// 1. capter UNE commande de la telecommande (destination, gabarit, basse conso, porteuse mesuree) ;
// 2. ecouter le PROG de la telecommande captee et garder sa trame (0x30, ou 0x2e d'une Velux), sans rien emettre ;
// 3. au clic Appairer, emettre NOTRE 0x30 vers la destination captee.
// Les codes montee / stop / descente viennent du profil de la marque (profiles.json, bloc io.cmd), jamais du code.
// Le profil choisi dans la pyramide est dans l'adresse (#remotes/io/<index>) : il survit a un rechargement.
import { computed, ref } from 'vue';
import { route, navigate } from '../../router';
import { state, refresh, sendCommand, toast, typeOf, withRadio } from '../../store';
import { profiles, hasComma, mhz, nameMax, nameTooLong, nameTooLongText } from '../../profiles';
import api from '../../api/index';
import type { Profile } from '../../api/types';
import { BUTTON, DEVICE_TYPE, DEVICE_TYPE_CODE, FAILURE, FLOW, IO_SNIFF, SECTION, TAB, TONE, type Command, type Tone } from '../../domain';
import { ICON } from '../../icons';
import OpCard from '#isno-ui/components/OpCard.vue';
import OpField from '#isno-ui/components/OpField.vue';
import OpButton from '#isno-ui/components/OpButton.vue';
import OpStatline from '#isno-ui/components/OpStatline.vue';
import OpSteps from '#isno-ui/components/OpSteps.vue';
import OpProgress from '#isno-ui/components/OpProgress.vue';
import OpDetails from '#isno-ui/components/OpDetails.vue';
import ShutterControl from '../../components/domain/ShutterControl.vue';
import RichText from '../../components/RichText.vue';
import { firmwareText, t } from '../../i18n/index';

interface Message { tone: Tone; text: string; running?: boolean }
/* Fin de la trace io persistante montree apres chaque essai : le testeur voit ce qui a ete emis, et pourquoi un
   essai echoue, sans attendre qu'on relise son boitier. */
const TRACE_TAIL_LINES = 40;
const NAME_EXISTS = 'exists';

/* L'adresse est lue une fois : l'ecran est reconstruit a chaque adresse (DevicesView). */
const profileIndex = parseInt(route.rest[0] ?? '', 10);
const profile = computed<Profile | null>(() => {
  const p = profiles()[profileIndex];
  return p && p.flow === FLOW.pairIo ? p : null;
});

const commandFrame = ref('');     // trame 0x00 d'UNE commande, captee au geste 1
const enrolFrame = ref('');       // trame 0x30 captee pendant le PROG, gardee jusqu'au clic Appairer
const carrierKhz = ref(0);        // porteuse mesuree au geste 1, reprise a l'appairage et par les commandes
const pairedId = ref('');         // volet io cree par l'appairage
const name = ref('');
const captureMsg = ref<Message | null>(null);
const pairMsg = ref<Message | null>(null);
const renameMsg = ref<Message | null>(null);
const traceTail = ref('');

const progMissed = ref(false);     // une ecoute du PROG n'a rien donne : l'appairage sans elle est propose

const step = computed(() => (pairedId.value ? 3 : !commandFrame.value ? 0 : !enrolFrame.value ? 1 : 2));
const dpad = computed(() => typeOf({ type: DEVICE_TYPE_CODE.shutter }).dpad ?? {});
const sending = computed<Command | ''>(() => (state.sending && state.sending.id === pairedId.value ? state.sending.cmd : ''));

async function showTraceTail(): Promise<void> {
  const text = await api.ioTrace().catch(() => '');
  if (text) traceTail.value = text.trimEnd().split('\n').slice(-TRACE_TAIL_LINES).join('\n');
}

/* Geste 1 : on ecoute a la frequence du profil, le firmware mesure la porteuse reelle de la telecommande. */
async function captureCommand(): Promise<void> {
  const p = profile.value;
  if (!p) return;
  captureMsg.value = { tone: TONE.neutral, text: t('Écoute 8 s… appuie une fois sur un bouton (montée, stop ou descente) de ta télécommande d\'origine.'), running: true };
  try {
    const d = await withRadio(() => api.ioSniff(IO_SNIFF.command, p.freq_khz ?? 0));
    commandFrame.value = d.frame ?? '';
    enrolFrame.value = '';
    /* L'appairage et les commandes partent a la porteuse MESUREE, qui absorbe le decalage du quartz du boitier
       (mesure du 2026-11-29 : un boitier 72 kHz trop bas emettait hors de portee a la frequence du profil). */
    carrierKhz.value = d.freq_khz || p.freq_khz || 0;
    captureMsg.value = { tone: TONE.ok, text: t('Commande captée. Télécommande mesurée à {0} : l\'appairage partira à cette fréquence.', mhz(carrierKhz.value)) };
  } catch (e) {
    commandFrame.value = '';
    captureMsg.value = e === FAILURE.busy ? null : { tone: TONE.danger, text: t('Rien capté. Appuie bien sur un bouton pendant l\'écoute et réessaie.') };
  }
}

/* Geste 2 : capture seule du 0x30 de la telecommande pendant son PROG. Aucune identite n'est emise. */
async function captureProg(): Promise<void> {
  enrolFrame.value = '';
  pairMsg.value = { tone: TONE.neutral, text: t('Écoute en cours. Mets MAINTENANT la télécommande d\'origine en PROG. Rien n\'est émis à cette étape.'), running: true };
  try {
    const d = await withRadio(() => api.ioSniff(IO_SNIFF.enrolment, carrierKhz.value, commandFrame.value));
    enrolFrame.value = d.frame ?? '';
    progMissed.value = false;
    pairMsg.value = { tone: TONE.ok, text: t('PROG capturé. Clique maintenant sur Appairer pour présenter la nouvelle identité.') };
  } catch (e) {
    pairMsg.value = e === FAILURE.busy ? null : { tone: TONE.danger, text: t('PROG non entendu. Relance l\'écoute puis refais le PROG. Si le volet a fait un petit va-et-vient, tu peux appairer quand même avec le bouton ci-dessus.') };
    if (e !== FAILURE.busy) progMissed.value = true;
  }
}

/* Geste 3 : clic distinct ; le 0x30 deja capture sert, notre identite part tout de suite. `moved` : le PROG n'a pas
   ete entendu, mais le va-et-vient du volet prouve que le moteur est en apprentissage. */
async function pair(moved = false): Promise<void> {
  const overlay = profile.value?.io?.cmd;
  if (!overlay) { toast(t('Profil sans codes de commande (io.cmd) : impossible de générer les ordres')); return; }
  pairMsg.value = { tone: TONE.neutral, text: t('Émission de la nouvelle identité…'), running: true };
  try {
    const d = await withRadio(() => api.ioPair({ cmd: commandFrame.value, ...(moved ? { moved } : { enroll: enrolFrame.value }), overlay, freq_khz: carrierKhz.value, man_id: profile.value?.io?.man_id }));
    pairedId.value = d.id;
    name.value = d.id;
    pairMsg.value = { tone: TONE.ok, text: t('Trame d\'appairage envoyée ({0}). L\'io ne renvoie pas d\'accusé : regarde si le volet fait un petit va-et-vient, puis teste les flèches ci-dessous.', d.id) };
    refresh();
  } catch (e) {
    if (e !== FAILURE.busy) pairMsg.value = { tone: TONE.danger, text: typeof e === 'string' && e ? t('Échec ({0}). Recapture le PROG avant un nouvel essai.', firmwareText(e)) : t('Échec. Recapture le PROG avant un nouvel essai.') };
    enrolFrame.value = '';
  } finally {
    showTraceTail();
  }
}

async function rename(): Promise<void> {
  const next = name.value.trim();
  renameMsg.value = null;
  if (!pairedId.value || !next || next === pairedId.value) return;
  if (hasComma(next)) { renameMsg.value = { tone: TONE.danger, text: t('Pas de virgule dans le nom.') }; return; }
  if (nameTooLong(next)) { renameMsg.value = { tone: TONE.danger, text: nameTooLongText() }; return; }
  try {
    await api.rename(pairedId.value, next);
    pairedId.value = next;   // l'id a change : le test continue de viser le bon volet
    renameMsg.value = { tone: TONE.ok, text: t('Renommé « {0} ». Retrouve-le dans l\'onglet Volets.', next) };
    refresh();
  } catch (e) {
    renameMsg.value = { tone: TONE.danger, text: e === NAME_EXISTS ? t('Ce nom existe déjà.') : t('Échec du renommage.') };
  }
}
</script>

<template>
  <OpCard :title="profile ? t('Ajouter : {0}', profile.nom) : t('Ajouter un volet io')"
          :sub="t('Enrôlement io 1W : c\'est ta télécommande d\'origine qui autorise, le boîtier s\'ajoute. Ta télécommande continue de fonctionner après.')">
    <template #before><button type="button" class="back-link" @click="navigate(`${TAB.remotes}/${SECTION.add}/${DEVICE_TYPE.shutter}`)">{{ t('‹ Ajouter un appareil') }}</button></template>
    <OpStatline v-if="!profile" :tone="TONE.warning"><RichText :text="t('Choisis d\'abord le volet io à ajouter dans <b>Ajouter un appareil</b>.')" /></OpStatline>
    <div v-else class="flow">
      <OpSteps :steps="[t('Capter'), t('PROG'), t('Appairer'), t('Tester')]" :current="step" />

      <section class="step">
        <h3 class="section-title">{{ t('1. Capter la télécommande') }}</h3>
        <p class="hint"><RichText :text="t('Clique, puis appuie <b>une fois</b> sur un bouton (montée, stop ou descente) de <b>ta télécommande d\'origine</b>. Le boîtier lit la vraie commande de ton volet : sa destination et son contenu. Les codes montée, stop et descente viennent du profil de la marque.')" /></p>
        <div class="row"><OpButton :icon="ICON.remote" :disabled="state.radioBusy" @click="captureCommand">{{ t('Capter la télécommande') }}</OpButton></div>
        <OpProgress v-if="captureMsg?.running" :label="t('Écoute de la télécommande')" />
        <OpStatline v-if="captureMsg" :tone="captureMsg.tone">{{ captureMsg.text }}</OpStatline>
      </section>

      <section class="step">
        <h3 class="section-title">{{ t('2. Mettre la télécommande en PROG') }}</h3>
        <p class="hint">{{ t('Clique « Écouter le PROG », puis mets la télécommande d\'origine en apprentissage.') }}
          {{ profile.io?.learn || t('Mets ta télécommande d\'origine en apprentissage.') }}
          {{ t('Le boîtier attend la trame d\'apprentissage de ta télécommande. Il n\'émet rien à cette étape.') }}
          {{ profile.io?.appaire_note || '' }}</p>
        <div class="row"><OpButton :disabled="!commandFrame || state.radioBusy" @click="captureProg">{{ t('Écouter le PROG') }}</OpButton></div>
      </section>

      <section class="step">
        <h3 class="section-title">{{ t('3. Appairer la nouvelle identité') }}</h3>
        <p class="hint">{{ t('Quand la capture du PROG est terminée, clique sur Appairer : l\'émission part à ce clic. Le boîtier tire une identité libre et calcule une clé fraîche ; une identité enregistrée n\'est jamais réutilisée.') }}</p>
        <div class="row"><OpButton :variant="BUTTON.primary" :disabled="!commandFrame || !enrolFrame || state.radioBusy" @click="pair()">{{ t('Appairer') }}</OpButton></div>
        <template v-if="progMissed && !enrolFrame && !pairedId">
          <p class="hint"><RichText :text="t('<b>Le volet a fait un petit va-et-vient ?</b> Il est en apprentissage, même si le boîtier n\'a pas entendu la télécommande. Refais le PROG, puis clique ici dès que le volet a bougé.')" /></p>
          <div class="row"><OpButton :disabled="state.radioBusy" @click="pair(true)">{{ t('Le volet a bougé, appairer quand même') }}</OpButton></div>
        </template>
        <OpProgress v-if="pairMsg?.running" :label="t('Radio io')" />
        <OpStatline v-if="pairMsg" :tone="pairMsg.tone">{{ pairMsg.text }}</OpStatline>
        <p class="hint"><RichText :text="t('Chaque geste (capture, émission, échec) est enregistré dans une trace conservée sur le boîtier, même après un redémarrage : <link>ouvrir la trace io</link>.')">
          <template #link="{ text }"><a href="/api/io/trace" target="_blank" rel="noopener">{{ text }}</a></template></RichText></p>
        <pre v-if="traceTail" class="trace">{{ traceTail }}</pre>
      </section>

      <section v-if="pairedId" class="step">
        <h3 class="section-title">{{ t('4. Tester, puis nommer') }}</h3>
        <p class="hint">{{ t('Le moteur peut mettre un instant à répondre. Ces boutons pilotent le volet que tu viens d\'appairer.') }}</p>
        <ShutterControl class="test-pad" :labels="dpad" :sending="sending" :disabled="state.radioBusy" @command="cmd => sendCommand({ id: pairedId, cmd })" />
        <OpDetails v-if="profile.io?.moteur_plein" :title="t('Le volet a bougé à l\'appairage, mais n\'obéit pas ?')"><p class="hint">{{ profile.io.moteur_plein }}</p></OpDetails>
        <OpField :label="t('Nom du volet')" control="io-name" :hint="t('Il est déjà dans l\'onglet Volets. Donne-lui un nom pour le retrouver, Home Assistant compris.')">
          <div class="row line">
            <input id="io-name" v-model="name" class="op-input" :placeholder="t('ex : Chambre')" :maxlength="nameMax()">
            <OpButton :disabled="name.trim() === pairedId" @click="rename">{{ t('Renommer') }}</OpButton>
          </div>
        </OpField>
        <OpStatline v-if="renameMsg" :tone="renameMsg.tone">{{ renameMsg.text }}</OpStatline>
      </section>
    </div>
  </OpCard>
</template>

<style scoped>
.flow{display:grid;gap:14px}
.step{display:grid;gap:12px;padding-left:14px;border-left:2px solid var(--accent-line)}
.line{flex-wrap:nowrap}
.line .op-input{flex:1;min-width:0}
.test-pad{max-width:360px}
.trace{margin:0;max-height:16em;overflow:auto;white-space:pre-wrap;word-break:break-all;font-size:.75rem;color:var(--muted)}
</style>
