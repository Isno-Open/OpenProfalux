<script lang="ts">
// Etape « identifier » de l'enrolement KeeLoq : on presse la telecommande d'origine, le boitier la reconnait et
// attribue une identite, nouvelle si le moteur est inconnu, la meme s'il est deja connu (issue #53 : on peut alors en
// prendre une neuve). Le texte de l'etape vient du protocole.
import { ref } from 'vue';
import type { Tone } from '../../../domain';

interface Message { tone: Tone; text: string; running?: boolean; more?: string; help?: boolean }
/* Hors de l'ecran, demonte a chaque changement d'onglet. owner : l'identite a laquelle appartient l'avancement. */
const owner = ref('');
const captureMsg = ref<Message | null>(null);
const renewable = ref(false);
const modelSet = ref(false);
</script>

<script setup lang="ts">
import { computed, onBeforeUnmount, onMounted, watch } from 'vue';
import { navigate } from '../../../router';
import { state, toast } from '../../../store';
import { profileById, type ProfileView } from '../../../profiles';
import api from '../../../api/index';
import type { PfxCaptureReply } from '../../../api/types';
import { BUTTON, FAILURE, NO_SERIAL, OUT_OF_BAND, OUT_OF_BAND_TEXT, SECTION, TAB, TONE } from '../../../domain';
import { ICON } from '../../../icons';
import type { ProcedureStep } from '../../../lib/procedure';
import OpField from '../../../components/base/OpField.vue';
import OpSelect from '../../../components/base/OpSelect.vue';
import OpButton from '../../../components/base/OpButton.vue';
import OpStatline from '../../../components/base/OpStatline.vue';
import OpProgress from '../../../components/base/OpProgress.vue';
import TxParamsPanel from '../../../components/domain/TxParamsPanel.vue';
import { active, captureStarted, draft, dropDraft, model, panel, pfx, profile as sessionProfile, read, txBody } from './pfx-session';

const props = defineProps<{ profile: ProfileView; step: ProcedureStep }>();
const emit = defineEmits<{ started: []; done: []; resumed: [] }>();

const CAPTURE_WINDOW_S = 15;
/* Codes de /api/pfx/capture/poll (rc) et de /api/pfx/renew. */
const PFX_RC = { ok: 0, full: -1, nothing: -3 } as const;
const SLOTS = 63;
/* Le panneau est lu aussi par l'emission (pfx.ts) : on le confie a la session. */
const panelEl = ref<InstanceType<typeof TxParamsPanel> | null>(null);
watch(panelEl, v => { panel.value = v; }, { immediate: true });

const models = computed(() => pfx.value?.models ?? []);
const modelOptions = computed(() => models.value.map((m, i) => ({ value: i, label: m.name })));
const identityLine = computed(() => {
  const d = pfx.value;
  if (!d || !d.active) return '';
  return `Identité ${d.serial} · slot ${(d.idx ?? 0) + 1}/${SLOTS} · compteur ${d.counter}${d.remote && d.remote !== NO_SERIAL ? ` · télécommande ${d.remote}` : ''}`;
});
/* Ce que le boitier emettra : les reglages de sa session ; ceux d'une autre marque ne sont pas repris. */
const sessionValues = computed(() => {
  const d = pfx.value, brand = props.profile.brand;
  if (draft.value && draft.value.brand === brand) return draft.value.values;
  return d?.tx && d.marque && d.marque === brand ? d.tx : {};
});

/* L'avancement appartient a l'identite du boitier : la meme, on le garde ; une autre, ou plus aucune, on repart d'ici. */
async function sync(): Promise<void> {
  await read();
  const d = pfx.value;
  const serial = d?.active ? d.serial ?? '' : '';
  if (serial && serial === owner.value) emit('resumed');
  else if (serial) { owner.value = serial; emit('done'); }
  else { owner.value = ''; emit('started'); }
}
onMounted(() => { sessionProfile.value = props.profile; sync(); });
onBeforeUnmount(() => {
  const brand = props.profile.brand;
  draft.value = panel.value ? { brand, values: panel.value.read() } : null;
});
/* L'etat garde a l'ouverture peut etre perime (une capture lancee entre-temps a deselectionne l'identite) : il
   s'affiche, mais seul un etat relu depuis l'ouverture decide du modele (#145 : une recapture NeoSol ratee
   repartait en R6). */
const fresh = ref(false);
watch(pfx, () => { fresh.value = true; }, { flush: 'sync' });
/* Modele du moteur : celui de l'identite active, sinon celui du profil choisi. Pose une fois : ensuite, c'est le
   choix de l'utilisateur. */
watch([pfx, () => props.profile], () => {
  if (modelSet.value || !pfx.value || !fresh.value) return;
  if (pfx.value.active) { modelSet.value = true; return; }
  const i = models.value.findIndex(m => props.profile.models.includes(m.name));
  if (i >= 0) model.value = i;
  if (models.value.length) modelSet.value = true;
}, { immediate: true });
/* Les gestes suivent le modele choisi : le profil qui le reconnait. */
watch(model, m => {
  const chosen = models.value[Number(m)];
  const p = chosen ? profileById(chosen.profile) : null;
  if (p && p.id !== props.profile.id && p.flow === props.profile.flow) navigate(`${TAB.remotes}/${SECTION.procedure}/${encodeURIComponent(p.id)}`);
});

function captureOutcome(d: PfxCaptureReply & { used_by?: string }): Message {
  if (d.rc === PFX_RC.ok && d.new) return { tone: TONE.ok, text: `Nouveau moteur : identité ${d.serial} attribuée (télécommande ${d.remote})` };
  if (d.rc === PFX_RC.ok) {
    renewable.value = true;
    return { tone: TONE.ok, text: `Moteur déjà connu : même identité ${d.serial} (télécommande ${d.remote})`,
      more: d.used_by ? `Cette identité pilote déjà le volet virtuel « ${d.used_by} » : tout moteur qui la connaît bouge avec lui.` : '' };
  }
  if (d.rc === PFX_RC.full) return { tone: TONE.danger, text: `${SLOTS} identités déjà attribuées : oublie-en une pour libérer un slot.` };
  if (d.rc === PFX_RC.nothing) return { tone: TONE.danger, text: 'La capture a échoué : le boîtier n\'a rien reçu. Rapproche la télécommande du boîtier (moins d\'un mètre), tiens le bouton une seconde, et recommence.', help: true };
  return { tone: TONE.danger, text: 'La capture a échoué : télécommande non reconnue. Recommence avec la télécommande de ce volet.' };
}
async function capture(): Promise<void> {
  if (state.radioBusy) { toast('Radio occupée, réessaie dans un instant'); return; }
  state.radioBusy = true;
  renewable.value = false;
  captureStarted();
  emit('started');
  let n = CAPTURE_WINDOW_S;
  const text = (): string => `Appuie MAINTENANT sur ta télécommande d'origine… ${n} s`;
  captureMsg.value = { tone: TONE.neutral, text: text(), running: true };
  const ticker = setInterval(() => { n = Math.max(0, n - 1); if (captureMsg.value) captureMsg.value = { ...captureMsg.value, text: text() }; }, 1000);
  try {
    const d = await api.pfxCapture({ model: Number(model.value), ...txBody() });
    dropDraft();
    captureMsg.value = captureOutcome(d);
  } catch (e) {
    captureMsg.value = { tone: TONE.danger, text: e === OUT_OF_BAND ? OUT_OF_BAND_TEXT : e === FAILURE.start ? 'Échec du démarrage de la capture' : 'Aucune réponse du boîtier' };
  } finally { clearInterval(ticker); state.radioBusy = false; }
  owner.value = '';   // une capture reussie est une identite neuve pour l'avancement, meme si c'est la meme
  await sync();
}
async function renew(): Promise<void> {
  const r = await api.pfxRenew().catch(() => null);
  if (r && r.ok) {
    renewable.value = false;
    captureMsg.value = { tone: TONE.ok, text: `Identité neuve ${r.serial} attribuée : l'ancienne reste réservée, aucun autre moteur ne la recevra.` };
  } else if (r && r.rc === PFX_RC.full) captureMsg.value = { tone: TONE.danger, text: `${SLOTS} identités déjà attribuées : plus de slot libre pour une identité neuve.` };
  else captureMsg.value = { tone: TONE.danger, text: 'Refusé : refais la capture de la télécommande, puis recommence.' };
  owner.value = '';
  await sync();
}
async function forget(): Promise<void> {
  await api.pfxForget().catch(() => {});
  toast('Identité désélectionnée · compteur conservé');
  captureMsg.value = null;
  dropDraft();
  await sync();
}
</script>

<template>
  <p class="hint">{{ step.text }} <b>Nécessite ta télécommande d'origine</b> (pour le geste de validation).</p>
  <OpField label="Modèle de moteur" control="pfx-model">
    <OpSelect id="pfx-model" v-model="model" :options="modelOptions" @update:model-value="modelSet = true" />
  </OpField>
  <TxParamsPanel ref="panelEl" :profile="profile" :values="sessionValues" tune />
  <div class="row">
    <OpButton :variant="active ? BUTTON.normal : BUTTON.primary" :icon="ICON.remote" :disabled="state.radioBusy" @click="capture">{{ active ? 'Recapturer' : 'Capturer' }}</OpButton>
  </div>
  <OpProgress v-if="captureMsg?.running" label="Capture en cours" />
  <OpStatline v-if="captureMsg" :tone="captureMsg.tone">{{ captureMsg.text }}<template v-if="captureMsg.more"><br>⚠️ {{ captureMsg.more }}</template>
    <template v-if="captureMsg.help"><br>Toujours rien ? Vérifie le profil radio dans
      <button type="button" class="link" @click="navigate(`${TAB.system}/${SECTION.device}`)">Système › Appareil</button>.</template></OpStatline>
  <template v-if="renewable">
    <p class="hint">Tu réenrôles ce moteur : continue avec cette identité. Si elle a été apprise par <b>d'autres moteurs</b> (ils bougent ensemble),
      crée plutôt une identité neuve : elle ne servira qu'au moteur que tu enrôles maintenant.</p>
    <div class="row"><OpButton @click="renew">🆕 Créer une identité neuve à la place</OpButton></div>
  </template>
  <OpStatline v-if="identityLine" :tone="TONE.ok"><b>{{ identityLine }}</b></OpStatline>
  <div v-if="active" class="row end"><OpButton :variant="BUTTON.ghost" small @click="forget">↩ Désélectionner (garde l'identité et son compteur)</OpButton></div>
</template>

<style scoped>
.link{background:none;border:0;padding:0;color:var(--accent);font:inherit;font-weight:600;cursor:pointer;text-decoration:underline}
</style>
