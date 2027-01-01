<script setup lang="ts">
// L'ecran de capture UNIFIE. Avec un profil choisi dans la pyramide (#remotes/learn/<index>) : cloner une
// telecommande Profalux (KeeLoq) ou enregistrer celle d'un portail CAME (rejeu brut) ; le profil decide le moteur,
// la radio et la frequence, le type decide les commandes a capturer. Sans profil (#remotes/learn, ou
// #remotes/learn/-/<appareil> depuis Mes appareils ou les trames RF) : gerer un appareil existant, y compris
// apprendre la telecommande d'origine d'un volet virtuel pour suivre sa position.
import { computed, ref, watch } from 'vue';
import { route, navigate } from '../../router';
import { state, withRadio, radioFor, refresh, toast, remoteName, renameFailureText } from '../../store';
import { profiles, types, typeKey, mechanism, deviceIcon, profileOf, isCreated, hasComma, mhz, nameMax, nameTooLong, nameTooLongText, fitName } from '../../profiles';
import api from '../../api/index';
import { isOtherRemote, type CaptureRequest } from '../../api/real';
import type { Profile } from '../../api/types';
import {
  BUTTON, COMMAND, DEVICE_TYPE, FAILURE, FLOW, NEW_DEVICE, SECTION, TAB, TONE, isCommand, type Command, type Tone,
} from '../../domain';
import OpCard from '#isno-ui/components/OpCard.vue';
import OpField from '#isno-ui/components/OpField.vue';
import OpButton from '#isno-ui/components/OpButton.vue';
import OpStatline from '#isno-ui/components/OpStatline.vue';
import ChipPicker from '../../components/domain/ChipPicker.vue';
import CaptureSlots, { type CaptureAction } from '../../components/domain/CaptureSlots.vue';
import TxParamsPanel from '../../components/domain/TxParamsPanel.vue';
import { t } from '../../i18n/index';
import RichText from '../../components/RichText.vue';

const shutterActions = (): CaptureAction[] => [{ cmd: COMMAND.up, label: t('Montée') }, { cmd: COMMAND.stop, label: t('Stop') }, { cmd: COMMAND.down, label: t('Descente') }];

/* Profil porte par l'adresse ; null = gestion d'un appareil existant. L'adresse est lue une fois : l'ecran est
   reconstruit a chaque adresse (DevicesView), et quitter l'onglet pendant une capture ne doit pas lui retirer son
   profil. */
const routeRest = [...route.rest];
const profileIndex = parseInt(routeRest[0] ?? '', 10);
const profile = computed<Profile | null>(() => (Number.isNaN(profileIndex) ? null : profiles()[profileIndex] ?? null));
const devices = computed(() => state.status?.volets ?? []);
/* Avec un profil : les appareils du meme type et du meme mecanisme (on ne clone pas un volet enrole). Sans
   profil : tous, sauf les centrales (pas de telecommande propre). */
const compatible = computed(() => devices.value.filter(d => !d.central
  && (!profile.value || (!d.zone && typeKey(d) === profile.value.type && mechanism(d) === profile.value.mecanisme))));
const preselected = routeRest[1] ? decodeURIComponent(routeRest[1]) : '';
const choice = ref<string | string[]>(preselected || (profile.value ? NEW_DEVICE : ''));
/* Depuis la pyramide, « nouvel appareil » est propose d'emblee. Le profil peut arriver apres l'ouverture (profiles.json
   en retard) : on le propose alors, tant que rien n'a ete choisi. */
watch(profile, p => { if (p && !choice.value) choice.value = NEW_DEVICE; });
const choiceId = computed(() => (typeof choice.value === 'string' ? choice.value : ''));
const name = ref('');
const id = computed(() => (choiceId.value === NEW_DEVICE ? name.value.trim() : choiceId.value));
const device = computed(() => devices.value.find(d => d.id === id.value) ?? null);
const options = computed(() => compatible.value.map(d => ({ value: d.id, label: d.id, icon: deviceIcon(d) })));
const typeKeyOf = computed(() => (profile.value ? profile.value.type : device.value ? typeKey(device.value) : DEVICE_TYPE.shutter));
const newLabel = computed(() => t('+ Nouveau {0}', (types()[typeKeyOf.value]?.label ?? t('Volet')).toLowerCase()));

const replay = computed(() => (profile.value ? profile.value.flow === FLOW.replay : !!device.value?.rejeu));
const virtual = computed(() => !!device.value?.virt);
const createdOnly = computed(() => virtual.value && isCreated(device.value));
/* Le profil qui donne radio et frequence : celui de l'adresse, sinon celui de la fiche de l'appareil. */
const effectiveProfile = computed(() => profile.value ?? (device.value ? profileOf(device.value) : null));
const actions = computed<CaptureAction[]>(() => {
  if (createdOnly.value) return [];
  const declared = types()[typeKeyOf.value]?.capture;
  if (!declared) return shutterActions();
  return declared.flatMap(a => (isCommand(a.cmd) ? [{ cmd: a.cmd, label: a.label }] : []));
});

const learned = computed<Partial<Record<Command, string | true>>>(() => {
  const d = device.value, out: Partial<Record<Command, string | true>> = {};
  if (!d) return out;
  for (const a of actions.value) {
    if (replay.value) { if (d.rejeu_cmds?.[a.cmd]) out[a.cmd] = true; }
    else {
      const c = d.cmd[a.cmd];
      if (c) out[a.cmd] = `0x${Number(c.b).toString(16).toUpperCase()} · ${c.s}`;
    }
  }
  return out;
});
const complete = computed(() => actions.value.length > 0 && actions.value.every(a => learned.value[a.cmd]));

/* Nom de la telecommande : prerempli avec son nom actuel quand l'appareil en a deja une (Renommer), sinon vide
   (le nom saisi est donne a la telecommande captee). Relu quand on change d'appareil. */
const remoteNameDraft = ref('');
const remoteSerial = computed(() => device.value?.serials[0] ?? '');
watch(() => `${id.value}|${remoteSerial.value}`, () => {
  remoteNameDraft.value = remoteSerial.value ? (state.status?.remotes[remoteSerial.value] || id.value) : '';
}, { immediate: true });
async function renameRemote(): Promise<void> {
  const typed = remoteNameDraft.value, sent = fitName(typed);
  try {
    await api.remoteRename(remoteSerial.value, sent);
    toast(t('Télécommande renommée'));
    if (remoteNameDraft.value === typed) remoteNameDraft.value = sent;   // le nom garde, sauf nouvelle saisie entre-temps
  } catch (e) { toast(renameFailureText(e)); }
  refresh();
}

const busy = ref<Command | ''>('');
const failed = ref('');
const nameError = ref('');
const panel = ref<InstanceType<typeof TxParamsPanel> | null>(null);
/* Frequence de CETTE capture : les reglages avances d'abord. Puis, depuis la pyramide, le profil choisi ; pour un
   appareil existant, sa frequence enregistree (porteuse calee, 0 = celle de sa marque), puis sa marque. */
const frequency = computed(() => {
  const r = panel.value ? panel.value.read() : {};
  const saved = device.value?.freq_khz;
  const brand = effectiveProfile.value?.freq_khz;
  return r.freq_khz || (profile.value ? brand || saved : saved || brand) || 0;
});
/* L'enrolement n'est propose comme alternative que si la marque en declare un (pas CAME). */
const enrolment = computed(() => {
  const p = effectiveProfile.value;
  if (!p || replay.value || virtual.value) return null;
  return profiles().find(x => x.marque === p.marque && x.flow === FLOW.enrolPfx) ?? null;
});

async function capture(cmd: Command): Promise<void> {
  nameError.value = ''; failed.value = '';
  if (!id.value) { nameError.value = profile.value ? t('Donne d\'abord un nom à l\'appareil.') : t('Choisis d\'abord un appareil.'); return; }
  if (choiceId.value === NEW_DEVICE) {
    if (hasComma(id.value)) { nameError.value = t('La virgule n\'est pas permise dans un nom de volet.'); return; }
    if (nameTooLong(id.value)) { nameError.value = nameTooLongText(); return; }
    if (device.value && !compatible.value.includes(device.value)) { nameError.value = t('Ce nom est déjà pris par un autre appareil.'); return; }
  }
  const label = actions.value.find(a => a.cmd === cmd)?.label ?? cmd;
  /* Tout ce que la capture utilise est fige ICI, avant la premiere attente : choisir un autre appareil, toucher aux
     reglages ou quitter l'onglet pendant l'attente ne doit rien changer a celle-ci ni a ce qu'elle enregistre. */
  const fromPyramid = !!profile.value, p = effectiveProfile.value, current = device.value;
  const settings = fromPyramid && panel.value ? panel.value.read() : {};
  const target = id.value, isNew = choiceId.value === NEW_DEVICE;
  const targetSerial = current?.serials[0] ?? '';
  const request: Omit<CaptureRequest, 'radio'> = {
    id: target, action: cmd, replay: replay.value, type: types()[typeKeyOf.value]?.code ?? 0, brand: p?.marque,
    freq_khz: frequency.value, rx: p?.rx, exists: !!current, remoteName: remoteSerial.value ? '' : fitName(remoteNameDraft.value),
    knownSerials: current?.serials ?? [], virtual: virtual.value,
  };
  busy.value = cmd;
  try {
    const r = await withRadio(async () => api.capture({ ...request, radio: await radioFor(p?.band) }));
    /* Les reglages avances (ajout depuis la pyramide) passent a l'appareil, comme la capture les a utilises. */
    if (fromPyramid) {
      const body: Record<string, unknown> = { id: target };
      for (const [k, v] of Object.entries(settings)) if (v) body[k] = v;
      if (p?.marque) body.marque = p.marque;
      if (Object.keys(body).length > 1) await api.saveTxParams(body).catch(() => {});
    }
    toast('n' in r ? t('✓ {0} captée ({1} impulsions)', label, r.n) : [
      t('✓ {0} apprise (0x{1}, {2} dBm)', label, r.button ?? '', r.rssi ?? ''),
      r.remoteNameRefused ? t('nom de la télécommande non enregistré : liste des télécommandes pleine') : '',
    ].filter(Boolean).join(' · '));
    if (isNew && choiceId.value === NEW_DEVICE) choice.value = target;
    await refresh();
  } catch (e) {
    if (isOtherRemote(e)) toast(t('Pas la bonne télécommande : trame de {0}, le volet utilise {1}', e.otherRemote, targetSerial));
    else if (e === FAILURE.refused) toast(t('Refusé par le boîtier : « {0} » n\'est pas enregistrée (liste des appareils pleine ?)', label));
    else if (e !== FAILURE.busy) failed.value = label;
  } finally { busy.value = ''; }
}
async function moveCapture(from: Command, to: Command): Promise<void> {
  if (busy.value) return;   // capture en cours : sa trame ecraserait celle que l'on deplace
  try {
    await api.moveCapture({ id: id.value, from, to });
    toast(t('Commande déplacée vers {0}', actions.value.find(a => a.cmd === to)?.label ?? to));
  } catch { toast(t('Refusé : commande non déplacée')); }
  refresh();
}

const title = computed(() => (profile.value ? profile.value.nom : t('Cloner une télécommande')));
const sub = computed(() => (!profile.value
  ? t('Tu as ta télécommande d\'origine : choisis un volet (ou crée-le), puis capture chaque commande en appuyant dessus.')
  : replay.value
    ? t('Donne un nom, puis capture en appuyant sur ta télécommande. Pour un portail, un seul bouton suffit (le moteur enchaîne la séquence).')
    : t('Donne un nom, puis capture chaque commande en appuyant sur ta télécommande. Une capture par commande suffit.')));
const instruction = computed(() => {
  if (!id.value) return t('Choisis un volet ci-dessus (ou crée-en un) pour activer la capture.');
  if (createdOnly.value) return t('Volet « {0} » : rien à capturer, il se pilote depuis l\'onglet Volets.', id.value);
  if (virtual.value) return t('Volet enrôlé « {0} » : pour suivre la position, clique Capturer puis appuie sur sa télécommande d\'origine en tenant le bouton une seconde (moins d\'un mètre du boîtier). Facultatif.', id.value);
  return t('Clique Capturer, puis appuie sur le bouton de ta télécommande en le tenant une seconde (moins d\'un mètre du boîtier).');
});
const serialsLine = computed<{ tone: Tone; text: string } | null>(() => {
  const d = device.value;
  if (!d) return null;
  const s = d.serials;
  if (d.virt) {
    const identity = t('Identité virtuelle : {0}', remoteName(d.virt_serial ?? ''));
    return { tone: TONE.neutral, text: s.length ? [identity, t('Télécommandes : {0}', s.map(remoteName).join(', '))].join(' · ') : identity };
  }
  if (s.length > 1) return { tone: TONE.warning, text: t('Commandes de plusieurs télécommandes : {0}', s.join(', ')) };
  return s.length ? { tone: TONE.neutral, text: t('Télécommande : {0}', s[0] ?? '') } : null;
});
const back = computed(() => (profile.value
  ? { route: `${TAB.remotes}/${SECTION.add}/${profile.value.type}`, text: t('‹ Ajouter un appareil') }
  : { route: `${TAB.remotes}/${SECTION.devices}`, text: t('‹ Mes appareils') }));
const enrolmentRoute = (p: Profile): string => `${TAB.remotes}/${SECTION.enrol}/${profiles().indexOf(p)}`;
</script>

<template>
  <OpCard :title="title" :sub="sub">
    <template #before><button type="button" class="back-link" @click="navigate(back.route)">{{ back.text }}</button></template>
    <div class="flow">
      <OpStatline v-if="!replay && frequency" :tone="TONE.neutral"><RichText :text="t('Capture sur la fréquence de <b>{0}</b> : <b>{1}</b>.')" :args="[profile ? (profile.marque || profile.nom) : (id || t('cet appareil')), mhz(frequency)]" /><template v-if="profile">{{ ' ' }}{{ t('Ajuste-la en bas (Réglages avancés, ou « Caler sur ma télécommande »).') }}</template></OpStatline>
      <OpField :label="profile ? t('{0} à compléter', types()[typeKeyOf]?.label ?? t('Appareil')) : t('Volet')" :hint="profile ? t('Un appareil déjà commencé, ou un nouveau.') : ''">
        <ChipPicker v-model="choice" :options="options" :add="profile ? newLabel : ''" :disabled="!!busy" :label="t('Appareil')" :empty="t('Aucun appareil pour l\'instant.')" />
      </OpField>
      <OpField v-if="choiceId === NEW_DEVICE" :label="t('Nom de l\'appareil')" control="cap-name" :hint="t('Il sert d\'identifiant (centrales, zones, Home Assistant). Pas de virgule.')">
        <input id="cap-name" v-model="name" class="op-input" :disabled="!!busy" :placeholder="replay ? t('ex : Portail entrée') : t('ex : Salon')"
               :maxlength="nameMax()" autocomplete="off">
      </OpField>
      <OpField v-if="!replay && !createdOnly" :label="t('Nom de la télécommande')" control="cap-remote" :hint="remoteSerial ? '' : t('Facultatif : pour la reconnaître dans Captées.')">
        <div class="row line">
          <input id="cap-remote" v-model="remoteNameDraft" class="op-input" :maxlength="nameMax()" :placeholder="remoteSerial ? t('Nom de cette télécommande') : t('ex : Murale chambre parents')" autocomplete="off">
          <OpButton v-if="remoteSerial" @click="renameRemote">{{ t('Renommer') }}</OpButton>
        </div>
      </OpField>
      <OpStatline v-if="nameError" :tone="TONE.danger">{{ nameError }}</OpStatline>
      <OpStatline v-if="serialsLine" :tone="serialsLine.tone">{{ serialsLine.text }}</OpStatline>
      <OpStatline v-if="createdOnly" :tone="TONE.ok"><RichText :text="t('<b>Volet créé par le boîtier (télécommande virtuelle).</b> Il est piloté par son identité et son code roulant : pas de télécommande à capturer.')" /></OpStatline>
      <OpStatline v-else-if="virtual" :tone="TONE.ok"><RichText :text="t('<b>Volet enrôlé (télécommande virtuelle).</b> Il est piloté par génération, pas besoin de cloner. En option, apprends ci-dessous sa <b>télécommande d\'origine</b> : le boîtier suivra alors la position quand tu l\'utilises.')" /></OpStatline>

      <TxParamsPanel v-if="profile" ref="panel" :profile="profile" tune />

      <template v-if="actions.length">
        <h3 class="section-title">{{ t('Capturer les commandes') }}</h3>
        <p class="hint">{{ instruction }}</p>
        <CaptureSlots :actions="actions" :learned="learned" :busy="busy" :replay="replay" :disabled="state.radioBusy || !id"
                      @capture="capture" @move="moveCapture" />
      </template>
      <p v-else class="hint">{{ instruction }}</p>
      <OpStatline v-if="failed" :tone="TONE.danger"><RichText :args="[failed]"
        :text="t('<b>Rien capté pour « {0} ».</b> Rapproche la télécommande à moins d\'un mètre, tiens le bouton une seconde, et réessaie. Toujours rien ? La fréquence n\'est peut-être pas la bonne : essaie <b>Caler sur ma télécommande</b>, ou vérifie le profil radio dans <link>Système › Appareil</link>.')">
        <template #link="{ text }"><button type="button" class="link" @click="navigate(`${TAB.system}/${SECTION.device}`)">{{ text }}</button></template></RichText></OpStatline>
      <OpStatline v-if="complete && !virtual" :tone="TONE.ok"><RichText :text="replay ? t('<b>Tout est capturé.</b> Teste depuis l\'onglet Volets : le pavé rejoue tes trames.')
        : t('<b>Tout est capturé.</b> Teste depuis l\'onglet Volets : le pavé pilote le volet.')" />{{ ' ' }}
        <OpButton small :variant="BUTTON.ghost" @click="navigate(TAB.control)">{{ t('Aller aux Volets') }}</OpButton></OpStatline>

      <OpStatline v-if="enrolment" :tone="TONE.neutral"><RichText
        :text="t('<b>Le clonage ne pilote pas ton moteur ?</b> Certains moteurs refusent le rejeu (code roulant strict). Dans ce cas, <link>crée une télécommande virtuelle</link> : ça nécessite aussi ta télécommande d\'origine.')">
        <template #link="{ text }"><button type="button" class="link" @click="navigate(enrolmentRoute(enrolment))">{{ text }}</button></template></RichText></OpStatline>
    </div>
  </OpCard>
</template>

<style scoped>
.flow{display:grid;gap:14px}
.line{flex-wrap:nowrap}
.line .op-input{flex:1;min-width:0}
.link{background:none;border:0;padding:0;color:var(--accent);font:inherit;font-weight:600;cursor:pointer;text-decoration:underline}
</style>
