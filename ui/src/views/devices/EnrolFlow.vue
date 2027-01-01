<script lang="ts">
// Creer une telecommande virtuelle (enrolement) : le boitier devient une nouvelle telecommande, que le moteur
// apprend. Cinq etapes : capturer la telecommande d'origine (le boitier attribue une identite, nouvelle si le
// moteur est inconnu, la meme s'il est deja connu), emettre la trame d'apprentissage (~5 s), faire les gestes,
// tester apres le delai de confirmation du moteur (~10 s), enregistrer comme volet. L'identite vit dans le boitier
// (/api/pfx) : une identite en cours se reprend apres un F5. La marque choisie dans la pyramide est dans l'adresse
// (#remotes/enrol/<index>).
import { ref } from 'vue';
import type { Tone, TxFieldName } from '../../domain';
import type { FollowView } from '../../lib/enrolFollow';

interface Message { tone: Tone; text: string; running?: boolean; more?: string; help?: boolean }
/* L'avancement vit hors de l'ecran, qui est demonte a chaque changement d'onglet : emission faite, gestes faits et
   delai du moteur ne se refont pas pour un aller-retour, comme dans l'ancienne interface, ou le panneau restait dans
   la page. Il appartient a l'identite du boitier (owner) : une autre identite, ou plus aucune, le remet a zero. */
const owner = ref('');                    // serial de l'identite a laquelle appartient l'avancement
const captureMsg = ref<Message | null>(null);
const renewable = ref(false);
const emission = ref<Message | null>(null);
const gestures = ref(false);              // emission finie : les gestes sont a faire
const testAllowedAt = ref(0);             // instant ou le test est permis (gestes faits + delai du moteur) ; 0 = gestes pas faits
const name = ref('');
const done = ref<Message | null>(null);
/* La telecommande d'origine apres l'enregistrement : associee, a completer, a choisir, ou absente. Elle aussi survit a
   un changement d'onglet, avec le volet auquel elle se rapporte. */
const follow = ref<FollowView | null>(null);
const followDevice = ref('');
const followUntil = ref(0);   // fin de l'ecoute de complement (listen_s), en ms ; 0 = aucune
/* Reglages saisis dans le panneau avance et pas encore envoyes au boitier, par marque : ils survivent eux aussi a un
   aller-retour sur un autre onglet (issue #159, ils revenaient au profil et la capture partait avec ses valeurs). */
const draft = ref<{ brand: string; values: Partial<Record<TxFieldName, number>> } | null>(null);
/* Le dernier etat du boitier (/api/pfx), partage par toutes les instances de l'ecran : si l'ecran est rouvert pendant
   une capture, la relecture finale, faite par l'instance de depart (demontee depuis), doit atteindre l'ecran affiche.
   Chaque instance le recopie dans son pfx (watch de lastPfx). */
const lastPfx = ref<import('../../api/types').PfxState | null>(null);
/* Ordre des lectures de /api/pfx, partage lui aussi : une reponse partie avant un etat deja applique (une lecture plus
   recente, ou le debut d'une capture) arrive trop tard et ne doit pas republier l'ancien etat. */
let pfxRequested = 0;
let pfxApplied = 0;
</script>

<script setup lang="ts">
import { computed, onBeforeUnmount, onMounted, onUnmounted, watch } from 'vue';
import { route, navigate } from '../../router';
import { state, refresh, toast } from '../../store';
import { profiles, types, hasComma, mhz, nameMax, nameTooLong, nameTooLongText } from '../../profiles';
import api from '../../api/index';
import type { PfxCaptureReply, PfxState, Profile } from '../../api/types';
import {
  BUTTON, COMMAND, DEVICE_TYPE, FAILURE, FLAG, FLOW, NO_SERIAL, SECTION, TAB, TONE, TRISTATE, type Command,
} from '../../domain';
import { ICON } from '../../icons';
import OpCard from '#isno-ui/components/OpCard.vue';
import OpField from '#isno-ui/components/OpField.vue';
import OpSelect from '#isno-ui/components/OpSelect.vue';
import OpButton from '#isno-ui/components/OpButton.vue';
import OpStatline from '#isno-ui/components/OpStatline.vue';
import OpSteps from '#isno-ui/components/OpSteps.vue';
import OpProgress from '#isno-ui/components/OpProgress.vue';
import TxParamsPanel from '../../components/domain/TxParamsPanel.vue';
import { attachedView, choiceLabel, followUpOverText, followView, goneView, heardView } from '../../lib/enrolFollow';
import ShutterControl from '../../components/domain/ShutterControl.vue';
import { firmwareText, t } from '../../i18n/index';
import RichText from '../../components/RichText.vue';

/* Gestes PHYSIQUES a faire APRES l'emission, par routine du moteur (pfx_enrol.c, champ routine des modeles). */
const gestureTexts = (): Record<string, string[]> => ({
  R6: [t('Montée → laisse le volet s\'arrêter seul en butée haute.'), t('Descente → Stop après ~3 s (~4 lames).'), t('Montée → laisse s\'arrêter seul.'),
    t('Le volet fait un va-et-vient = enrôlé ✅. S\'il ne bouge pas, attends ~10 s puis teste ▲ ■ ▼ quand même : beaucoup de moteurs confirment sans bouger.')],
  /* Platine radio separee : notice Profalux NB014, 4.2, et les gestes de X1334200 (#137). Elle ne connait pas les butees. */
  R7: [t('Montée, puis Stop.'), t('Descente, puis Stop.'), t('Montée, puis Stop. Inutile d\'aller en butée.'),
    t('Va-et-vient = enrôlé. S\'il ne bouge pas, attends ~10 s puis teste ▲ ■ ▼ quand même. Rapporte le résultat sur GitHub.')],
  R8: [t('Montée → laisse le volet s\'arrêter seul en butée haute.'), t('Descente → laisse ~4 lames apparentes.'), t('Montée → laisse s\'arrêter seul.'),
    t('Le volet fait un va-et-vient = enrôlé ✅. S\'il ne bouge pas, attends ~10 s puis teste ▲ ■ ▼ quand même. Rapporte le résultat sur GitHub.')],
});
const DEFAULT_ROUTINE = 'R6';
/* Geste a faire AVANT l'emission (certains modeles partent d'une position de reference). */
const beforeTexts = (): Record<string, string> => ({
  R6: t('AVANT d\'émettre, descends le volet d\'environ 5 cm sous la butée haute (~4 lames) : il ne doit pas être déjà en haut.'),
  R7: t('AVANT d\'émettre, place le volet à mi-hauteur.'),
  R8: t('NeoSol : AVANT d\'émettre, descends le volet et laisse ~4 lames apparentes.'),
});
const MOTOR_DELAY_S = 10;     // secondes de confirmation du moteur avant de tester
const CAPTURE_WINDOW_S = 15;
const EMISSION_S = 5;
/* Codes de /api/pfx/capture/poll (rc) et de /api/pfx/renew. */
const PFX_RC = { ok: 0, full: -1, nothing: -3 } as const;
const defaultDpad = (): Partial<Record<Command, string>> => ({ [COMMAND.up]: t('Montée'), [COMMAND.stop]: t('Stop'), [COMMAND.down]: t('Descente') });

const COUNTDOWN_TICK_MS = 250;
/* L'adresse est lue une fois : l'ecran est reconstruit a chaque adresse (DevicesView). */
const profileIndex = parseInt(route.rest[0] ?? '', 10);
const profile = computed<Profile | null>(() => {
  const p = profiles()[profileIndex];
  return p && p.flow === FLOW.enrolPfx ? p : null;
});
const pfx = ref<PfxState | null>(null);   // /api/pfx
const model = ref<string | number>(0);
const panel = ref<InstanceType<typeof TxParamsPanel> | null>(null);
const sending = ref<Command | ''>('');
/* Secondes avant le test, d'apres l'echeance : 0 = test permis ; -1 = gestes pas encore faits. */
const now = ref(Date.now());
let clock: ReturnType<typeof setInterval> | undefined;
const countdown = computed(() => (testAllowedAt.value ? Math.max(0, Math.ceil((testAllowedAt.value - now.value) / 1000)) : -1));

const models = computed(() => pfx.value?.models ?? []);
const modelOptions = computed(() => models.value.map((m, i) => ({ value: i, label: `${m.name} · ${m.routine}` })));
const routine = computed(() => models.value[Number(model.value)]?.routine ?? DEFAULT_ROUTINE);
const active = computed(() => !!pfx.value?.active);
const dpad = computed(() => types()[DEVICE_TYPE.shutter]?.dpad ?? defaultDpad());
const step = computed(() => (done.value?.tone === TONE.ok ? 5 : !active.value ? 0 : !gestures.value ? 1 : countdown.value !== 0 ? 2 : 3));
/* Pendant la session : la telecommande entendue, qui sera associee au volet, et ce qui en manque. */
const heard = computed(() => heardView(pfx.value?.heard));
const completeSerial = computed(() => follow.value?.complete?.serial ?? '');
/* « Completer le suivi » n'est offert que pendant l'ecoute de complement : apres, les appuis ne sont plus
   forcement entendus. */
const completeOpen = computed(() => now.value < followUntil.value);
const remoteName = (serial: string): string => state.status?.remotes?.[serial] ?? '';
const attaching = ref('');   // serial en cours d'association
/* Associe une telecommande au volet tout juste enregistre (la meme association que « Associer a un volet ») : pour
   completer les commandes manquantes, ou apres le choix parmi plusieurs telecommandes entendues. */
async function attachOriginal(serial: string): Promise<void> {
  const device = followDevice.value;
  if (!device || !serial || attaching.value) return;
  /* Renomme ou supprime depuis l'enregistrement : l'association viserait un volet qui n'est plus la. */
  if (state.status && !state.status.volets.some(d => d.id === device)) { follow.value = goneView(device); return; }
  attaching.value = serial;
  try {
    follow.value = attachedView(serial, device, (await api.attachRemote(serial, device)).learned, state.status?.listening);
    refresh();
  } catch (e) { toast(t('Refusé : {0}', firmwareText(String(e)))); } finally { attaching.value = ''; }
}
const identityLine = computed(() => {
  const d = pfx.value;
  if (!d || !d.active) return '';
  const parts = [t('Identité {0} · slot {1}/63 · compteur {2}', d.serial ?? '', (d.idx ?? 0) + 1, d.counter ?? '')];
  if (d.remote && d.remote !== NO_SERIAL) parts.push(t('télécommande {0}', d.remote));
  return parts.join(' · ');
});

async function read(): Promise<void> {
  const ticket = ++pfxRequested;
  const d = await api.pfxState().catch(() => null);
  if (!d || ticket < pfxApplied) return;
  pfxApplied = ticket;
  lastPfx.value = d;
  const serial = d.active ? d.serial ?? '' : '';
  if (serial !== owner.value) { owner.value = serial; gestures.value = false; testAllowedAt.value = 0; emission.value = null; }
}
/* L'ecran affiche recopie l'etat du boitier relu par n'importe quelle instance, avec le modele de l'identite active.
   L'etat recopie a l'ouverture vient du cache et peut etre perime (une capture lancee entre-temps a deselectionne
   l'identite) : il s'affiche, mais seul un etat relu depuis l'ouverture (fresh) decide du modele. */
const fresh = ref(false);
let opening = true;
watch(lastPfx, d => {
  if (!d) return;
  pfx.value = d;
  if (!opening) fresh.value = true;
  if (d.active) model.value = d.model ?? 0;
}, { immediate: true, flush: 'sync' });
opening = false;
onMounted(() => {
  clock = setInterval(() => { now.value = Date.now(); }, COUNTDOWN_TICK_MS);
  read();
});
/* Modele du moteur : celui de l'identite active (pose par read), sinon celui de la marque choisie dans la pyramide. Pose
   des que l'etat du boitier, le profil et le catalogue des modeles sont la (profiles.json peut arriver apres /api/pfx),
   une seule fois : ensuite, c'est le choix de l'utilisateur. */
const modelSet = ref(false);
watch([pfx, profile], () => {
  if (modelSet.value || !pfx.value || !fresh.value) return;
  if (pfx.value.active) { modelSet.value = true; return; }
  const p = profile.value;
  if (!p || !models.value.length) return;
  const i = models.value.findIndex(m => m.name.includes(p.marque));
  if (i >= 0) model.value = i;
  modelSet.value = true;
}, { immediate: true });
onUnmounted(() => { clearInterval(clock); clearInterval(heardClock); });
/* A l'etape d'enregistrement, l'utilisateur appuie sur sa telecommande sans rien toucher a l'ecran : l'etat du boitier
   est relu regulierement, pour que la telecommande entendue et les commandes qui manquent suivent ses appuis. */
const HEARD_POLL_MS = 2000;
let heardClock: ReturnType<typeof setInterval> | undefined;
watch(() => active.value && countdown.value === 0, saving => {
  clearInterval(heardClock); heardClock = undefined;
  if (saving) heardClock = setInterval(() => { if (!state.radioBusy) read(); }, HEARD_POLL_MS);
}, { immediate: true });

/* Reglages du panneau -> corps de /api/pfx/capture et de /api/pfx/learn : le firmware lit des booleens, une option
   absente reste « heriter », une frequence ou un TE a 0 n'est pas envoye. Envoyes aux DEUX requetes (issue #159) : une
   valeur changee apres la capture part dans la trame d'apprentissage. */
function txBody(): Record<string, unknown> {
  const v = panel.value ? panel.value.read() : {}, body: Record<string, unknown> = {};
  if (v.freq_khz) body.freq_khz = v.freq_khz;
  if (v.te_us) body.te_us = v.te_us;
  if (v.tx_rpt) body.tx_repeat_bit = v.tx_rpt === TRISTATE.yes;
  if (v.tx_rmt) body.tx_rmt = v.tx_rmt === TRISTATE.yes;
  if (profile.value?.marque) body.marque = profile.value.marque;
  return body;
}
/* Ce que le boitier emettra : les reglages de sa session, relus apres chaque capture et chaque emission. Le panneau
   les affiche (ils survivent a un changement d'onglet et a un F5). Ceux d'une autre marque ne sont pas repris : ce
   panneau-ci part alors du profil choisi. */
const sessionValues = computed(() => {
  const d = pfx.value, brand = profile.value?.marque;
  if (draft.value && draft.value.brand === brand) return draft.value.values;
  return d?.tx && d.marque && d.marque === brand ? d.tx : {};
});
/* L'ecran est demonte a chaque changement d'onglet : la saisie en cours est gardee pour le retour. */
onBeforeUnmount(() => {
  const brand = profile.value?.marque;
  draft.value = panel.value && brand ? { brand, values: panel.value.read() } : null;
});
/* Les reglages viennent d'etre envoyes au boitier, ou la session est finie : la suite se lit dans sa session. */
function dropDraft(): void { draft.value = null; }
function restart(): void { gestures.value = false; testAllowedAt.value = 0; emission.value = null; }

function captureOutcome(d: PfxCaptureReply & { used_by?: string }): Message {
  if (d.rc === PFX_RC.ok && d.new) return { tone: TONE.ok, text: t('Nouveau moteur : identité {0} attribuée (télécommande {1})', d.serial, d.remote) };
  if (d.rc === PFX_RC.ok) {
    /* Identite reprise : proposer une identite neuve, au cas ou d'autres moteurs la connaissent (issue #53). */
    renewable.value = true;
    return { tone: TONE.ok, text: t('Moteur déjà connu : même identité {0} (télécommande {1})', d.serial, d.remote),
      more: d.used_by ? t('Cette identité pilote déjà le volet virtuel « {0} » : tout moteur qui la connaît bouge avec lui.', d.used_by) : '' };
  }
  if (d.rc === PFX_RC.full) return { tone: TONE.danger, text: t('63 identités déjà attribuées : oublie-en une pour libérer un slot.') };
  /* Capture ratee : l'identite d'avant est deselectionnee, rien ne partira avec elle (issue #53). */
  if (d.rc === PFX_RC.nothing) return { tone: TONE.danger, text: t('La capture a échoué : le boîtier n\'a rien reçu. Rapproche la télécommande du boîtier (moins d\'un mètre), tiens le bouton une seconde, et recommence.'), help: true };
  return { tone: TONE.danger, text: t('La capture a échoué : télécommande non reconnue. Recommence avec la télécommande de ce volet.') };
}
async function capture(): Promise<void> {
  if (state.radioBusy) { toast(t('Radio occupée, réessaie dans un instant')); return; }
  state.radioBusy = true;
  renewable.value = false;
  follow.value = null;
  restart();
  /* Le boitier deselectionne l'identite au debut de la capture : le cache aussi, pour qu'un ecran rouvert pendant
     l'attente ne la croie pas encore active. */
  pfxApplied = ++pfxRequested;   // les lectures parties avant la capture arrivent trop tard
  if (lastPfx.value?.active) lastPfx.value = { ...lastPfx.value, active: FLAG.off };
  let n = CAPTURE_WINDOW_S;
  const text = (): string => t('Appuie MAINTENANT sur ta télécommande d\'origine… {0} s', n);
  captureMsg.value = { tone: TONE.neutral, text: text(), running: true };
  const ticker = setInterval(() => { n = Math.max(0, n - 1); if (captureMsg.value) captureMsg.value = { ...captureMsg.value, text: text() }; }, 1000);
  try {
    const d = await api.pfxCapture({ model: Number(model.value), ...txBody() });
    dropDraft();
    captureMsg.value = captureOutcome(d);
  } catch (e) {
    captureMsg.value = { tone: TONE.danger, text: e === FAILURE.start ? t('Échec du démarrage de la capture') : t('Aucune réponse du boîtier') };
  } finally { clearInterval(ticker); state.radioBusy = false; }
  await read();
}
async function renew(): Promise<void> {
  const r = await api.pfxRenew().catch(() => null);
  if (r && r.ok) {
    renewable.value = false;
    captureMsg.value = { tone: TONE.ok, text: t('Identité neuve {0} attribuée : l\'ancienne reste réservée, aucun autre moteur ne la recevra.', r.serial ?? '') };
    restart();
  } else if (r && r.rc === PFX_RC.full) captureMsg.value = { tone: TONE.danger, text: t('63 identités déjà attribuées : plus de slot libre pour une identité neuve.') };
  else captureMsg.value = { tone: TONE.danger, text: t('Refusé : refais la capture de la télécommande, puis recommence.') };
  await read();
}
async function sendLearnFrame(): Promise<void> {
  if (state.radioBusy) { toast(t('Radio occupée, réessaie dans un instant')); return; }
  state.radioBusy = true;
  gestures.value = false; testAllowedAt.value = 0;
  let n = EMISSION_S;
  const text = (): string => t('Émission ~5 s : ne touche à rien… {0} s', n);
  emission.value = { tone: TONE.neutral, text: text(), running: true };
  const ticker = setInterval(() => { n = Math.max(0, n - 1); if (emission.value) emission.value = { ...emission.value, text: text() }; }, 1000);
  try {
    const r = await api.pfxLearn(txBody());
    dropDraft();
    if (r && r.ok) {
      emission.value = { tone: TONE.ok, text: t('Émission finie. Fais les gestes ci-dessous MAINTENANT, puis clique « J\'ai fait les gestes ».') };
      gestures.value = true;   // les gestes ne se montrent qu'a la fin de l'emission
    } else emission.value = { tone: TONE.danger, text: r && r.err ? firmwareText(r.err) : t('Échec (radio occupée ?)') };
  } catch { emission.value = { tone: TONE.danger, text: t('Radio occupée, réessaie dans un instant.') }; }
  finally { clearInterval(ticker); state.radioBusy = false; await read(); }
}
/* Gestes faits : le delai de confirmation du moteur (~10 s) passe avant d'autoriser le test. Une echeance, et non un
   compte a rebours de l'ecran : elle court aussi pendant un passage sur un autre onglet. */
function gesturesDone(): void {
  now.value = Date.now();
  testAllowedAt.value = now.value + MOTOR_DELAY_S * 1000;
}
async function test(cmd: Command): Promise<void> {
  if (countdown.value !== 0 || state.radioBusy) return;
  state.radioBusy = true; sending.value = cmd;
  try { await api.pfxCommand(cmd); } catch { toast(t('Radio occupée, réessaie dans un instant')); }
  finally { sending.value = ''; state.radioBusy = false; read(); }
}
async function save(): Promise<void> {
  const n = name.value.trim();
  if (!n) { toast(t('Donne un nom au volet')); return; }
  if (hasComma(n)) { toast(t('La virgule n\'est pas permise dans un nom de volet')); return; }
  if (nameTooLong(n)) { toast(nameTooLongText()); return; }
  try {
    const reply = await api.pfxSave(n);
    toast(t('Volet créé : voir l\'onglet Volets'));
    done.value = { tone: TONE.ok, text: t('Volet « {0} » enregistré. Il est dans l\'onglet Volets et dans Home Assistant.', n) };
    followDevice.value = reply.id || n;   // l'identifiant que le boitier a cree
    follow.value = followView(reply, followDevice.value, state.status?.listening);
    followUntil.value = Date.now() + (reply.listen_s ?? 0) * 1000;
    name.value = '';
    dropDraft();    // session finie : le prochain enrolement repart du profil
    await read();   // l'identite a migre vers le volet
    refresh();
  } catch { toast(t('Échec de l\'enregistrement')); }
}
async function forget(): Promise<void> {
  await api.pfxForget().catch(() => {});
  toast(t('Identité désélectionnée · compteur conservé'));
  restart(); captureMsg.value = null; done.value = null; follow.value = null;
  dropDraft();    // session finie : le prochain enrolement repart du profil
  await read();
}
const subtitle = computed(() => (profile.value ? `${profile.value.nom}${profile.value.freq_khz ? ` · ${mhz(profile.value.freq_khz)}` : ''}` : ''));
</script>

<template>
  <OpCard :title="t('Créer une télécommande virtuelle')" :sub="subtitle">
    <template #before><button type="button" class="back-link" @click="navigate(`${TAB.remotes}/${SECTION.add}/${DEVICE_TYPE.shutter}`)">{{ t('‹ Ajouter un appareil') }}</button></template>
    <div class="flow">
      <p class="hint"><RichText :text="t('À utiliser si le clonage ne pilote pas ton moteur. On crée une nouvelle télécommande virtuelle et on l\'apprend au moteur. <b>Nécessite ta télécommande d\'origine</b> (pour le geste de validation). Appuie dessus : le boîtier l\'identifie et attribue une identité, <b>nouvelle</b> si le moteur est inconnu, <b>la même</b> s\'il est déjà connu.')" /></p>
      <OpSteps :steps="[t('Capturer'), t('Émettre'), t('Gestes'), t('Tester'), t('Enregistrer')]" :current="step" />

      <!-- 1. Capturer la telecommande d'origine : le boitier attribue l'identite -->
      <section class="step" :class="{ done: step > 0 }">
        <h3 class="section-title">{{ t('Identifier le moteur') }}</h3>
        <OpField :label="t('Modèle de moteur')" control="pfx-model">
          <OpSelect id="pfx-model" v-model="model" :options="modelOptions" @update:model-value="modelSet = true" />
        </OpField>
        <TxParamsPanel ref="panel" :profile="profile" :values="sessionValues" tune />
        <div class="row">
          <OpButton :variant="active ? BUTTON.normal : BUTTON.primary" :icon="ICON.remote" :disabled="state.radioBusy" @click="capture">{{ active ? t('Recapturer') : t('Capturer') }}</OpButton>
        </div>
        <OpProgress v-if="captureMsg?.running" :label="t('Capture en cours')" />
        <OpStatline v-if="captureMsg" :tone="captureMsg.tone">{{ captureMsg.text }}<template v-if="captureMsg.more"><br>⚠️ {{ captureMsg.more }}</template>
          <template v-if="captureMsg.help"><br><RichText :text="t('Toujours rien ? Vérifie le profil radio dans <link>Système › Appareil</link>.')">
            <template #link="{ text }"><button type="button" class="link" @click="navigate(`${TAB.system}/${SECTION.device}`)">{{ text }}</button></template></RichText></template></OpStatline>
        <template v-if="renewable">
          <p class="hint"><RichText :text="t('Tu réenrôles ce moteur : continue avec cette identité. Si elle a été apprise par <b>d\'autres moteurs</b> (ils bougent ensemble), crée plutôt une identité neuve : elle ne servira qu\'au moteur que tu enrôles maintenant.')" /></p>
          <div class="row"><OpButton @click="renew">{{ t('🆕 Créer une identité neuve à la place') }}</OpButton></div>
        </template>
        <OpStatline v-if="identityLine" :tone="TONE.ok"><b>{{ identityLine }}</b></OpStatline>
      </section>

      <template v-if="active">
        <!-- 2. Emettre la trame d'apprentissage -->
        <section class="step" :class="{ done: gestures }">
          <h3 class="section-title">{{ t('1. Enrôler l\'identité sur le moteur') }}</h3>
          <OpStatline v-if="beforeTexts()[routine]" :tone="TONE.warning"><b>{{ beforeTexts()[routine] }}</b></OpStatline>
          <p class="hint"><RichText :text="t('Clique ci-dessous : l\'émission dure ~5 s. <b>Ne touche à rien</b> pendant. Les gestes à faire sur ta télécommande s\'afficheront <b>à la fin</b> de l\'émission.')" /></p>
          <div class="row"><OpButton :variant="gestures ? BUTTON.normal : BUTTON.primary" :icon="ICON.remote" :disabled="state.radioBusy || !pfx?.learn_ok"
                                     :title="pfx?.learn_ok ? '' : t('Capte d\'abord la télécommande de ce volet')" @click="sendLearnFrame">{{ t('📡 Émettre la trame d\'apprentissage (~5 s)') }}</OpButton></div>
          <OpProgress v-if="emission?.running" :label="t('Émission en cours')" />
          <OpStatline v-if="emission" :tone="emission.tone">{{ emission.text }}</OpStatline>
          <template v-if="gestures">
            <p class="hint"><b>{{ t('✅ Émission finie. Fais MAINTENANT sur ta télécommande d\'origine :') }}</b></p>
            <ol class="gestures"><li v-for="g in gestureTexts()[routine] ?? []" :key="g">{{ g }}</li></ol>
            <p class="hint">{{ t('Quand les gestes sont faits, clique ci-dessous. Beaucoup de moteurs font un petit va-et-vient pour confirmer : bon signe. Certains ne bougent pas du tout : c\'est normal aussi.') }}</p>
            <div v-if="countdown < 0" class="row"><OpButton :variant="BUTTON.primary" @click="gesturesDone">{{ t('✅ J\'ai fait les gestes') }}</OpButton></div>
            <OpStatline v-else-if="countdown > 0" :tone="TONE.neutral">{{ t('Le moteur confirme, patiente… {0} s', countdown) }}</OpStatline>
            <OpStatline v-else :tone="TONE.ok">{{ t('Tu peux tester maintenant avec ▲ ■ ▼.') }}</OpStatline>
          </template>
        </section>

        <!-- 3. Tester, puis enregistrer -->
        <template v-if="countdown === 0">
          <section class="step" :class="{ done: step > 3 }">
            <h3 class="section-title">{{ t('2. Tester la nouvelle identité') }}</h3>
            <p class="hint">{{ t('Si le moteur a bien appris, ces boutons doivent le piloter. S\'il ne répond pas tout de suite, réessaie : ne recommence pas l\'enrôlement.') }}</p>
            <ShutterControl class="test-pad" :labels="dpad" :sending="sending" :disabled="state.radioBusy" @command="test" />
          </section>
          <section class="step">
            <h3 class="section-title">{{ t('3. Enregistrer comme volet') }}</h3>
            <p class="hint"><RichText :text="t('Pour le retrouver dans l\'onglet <b>Volets</b> et le piloter depuis Home Assistant.')" /></p>
            <OpStatline :tone="heard.tone">{{ heard.text }}</OpStatline>
            <div class="row line">
              <input v-model="name" class="op-input" :placeholder="t('Nom du volet (ex : Salon)')" :maxlength="nameMax()" :aria-label="t('Nom du volet')">
              <OpButton :variant="BUTTON.primary" @click="save">{{ t('💾 Enregistrer') }}</OpButton>
            </div>
          </section>
        </template>
        <div class="row end"><OpButton :variant="BUTTON.ghost" small @click="forget">{{ t('↩ Désélectionner (garde l\'identité et son compteur)') }}</OpButton></div>
      </template>
      <OpStatline v-if="done" :tone="done.tone">{{ done.text }}
        <OpButton small :variant="BUTTON.ghost" @click="navigate(TAB.control)">{{ t('Aller aux Volets') }}</OpButton></OpStatline>
      <template v-if="follow">
        <OpStatline :tone="follow.tone">{{ follow.text }}</OpStatline>
        <OpStatline v-if="follow.listeningOff" :tone="TONE.warning"><RichText
          :text="t('<b>Écoute RF permanente coupée :</b> le boîtier n\'entend pas ta télécommande, la position ne suivra pas. Active-la dans <link>Système › Appareil</link>.')">
          <template #link="{ text }"><button type="button" class="link" @click="navigate(`${TAB.system}/${SECTION.device}`)">{{ text }}</button></template></RichText></OpStatline>
        <OpStatline v-if="completeSerial && !completeOpen" :tone="TONE.neutral">{{ followUpOverText() }}</OpStatline>
        <div v-if="completeSerial && completeOpen" class="row">
          <OpButton small :disabled="!!attaching" :title="t('Appuie d\'abord sur les boutons manquants de la télécommande')" @click="attachOriginal(completeSerial)">{{ t('Compléter le suivi') }}</OpButton>
        </div>
        <div v-if="follow.choices?.length" class="row">
          <OpButton v-for="c in follow.choices" :key="c.serial" small :disabled="!!attaching" @click="attachOriginal(c.serial)">{{ choiceLabel(c, remoteName(c.serial)) }}</OpButton>
        </div>
      </template>
    </div>
  </OpCard>
</template>

<style scoped>
.flow{display:grid;gap:16px}
.step{display:grid;gap:12px;padding-left:14px;border-left:2px solid var(--accent-line)}
.step.done{border-left-color:color-mix(in srgb,var(--ok) 45%,var(--border))}
.gestures{margin:0;padding-left:1.3em;display:grid;gap:6px;font-size:.9rem}
.test-pad{max-width:360px}
.line{flex-wrap:nowrap}
.line .op-input{flex:1;min-width:0}
.link{background:none;border:0;padding:0;color:var(--accent);font:inherit;font-weight:600;cursor:pointer;text-decoration:underline}
</style>
