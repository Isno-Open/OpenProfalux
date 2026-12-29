<script lang="ts">
// OTA : la version installee, le retour automatique, la mise a jour depuis GitHub (le boitier telecharge lui-meme)
// ou depuis un fichier, et le retour a la version precedente. Les confirmations sont dans la page, pas des fenetres
// du navigateur. Apres un redemarrage, la page attend le boitier puis se recharge.
import { ref } from 'vue';
import type { Tone } from '../domain';

interface Message { tone: Tone; text: string }
/* L'operation en cours vit hors de l'ecran, qui est demonte a chaque changement d'onglet : une mise a jour ou une
   verification continue pendant ce temps, et l'ecran la retrouve au retour (avancement, boutons grises), comme
   dans l'ancienne interface, ou le panneau restait dans la page. */
const check = ref<Message | null>(null);       // resultat de la verification
const checking = ref(false);
const progress = ref<{ value: number | null; text: string } | null>(null);
const outcome = ref<Message | null>(null);
</script>

<script setup lang="ts">
import { computed, onMounted, onUnmounted } from 'vue';
import { state, toast } from '../store';
import api from '../api/index';
import type { OtaStatus } from '../api/types';
import type { Progress } from '../api/real-system';
import { withoutV, isNewer, updateAvailable } from '../versions';
import { useConfig } from '../config';
import {
  BUTTON, CHECK_PHASE, FAILURE, FLAG, HTTP_CONFLICT, OTA_CONFIRM, OTA_IMAGE, OTA_SOURCE, TONE, backFromLauncher, bootInstant, isFlagOn,
  type OtaConfirm, type OtaSource,
} from '../domain';
import { ICON } from '../icons';
import OpCard from '#isno-ui/components/OpCard.vue';
import OpButton from '#isno-ui/components/OpButton.vue';
import OpStatline from '#isno-ui/components/OpStatline.vue';
import OpSwitch from '#isno-ui/components/OpSwitch.vue';
import OpProgress from '#isno-ui/components/OpProgress.vue';
import OpFileInput from '#isno-ui/components/OpFileInput.vue';
import { firmwareText, t } from '../i18n/index';
import RichText from '../components/RichText.vue';

const TRIAL_RECHECK_MS = 65000;   // apres la minute de validation d'une version en essai
const ROLLBACK_AUTO_ON = 1, ROLLBACK_AUTO_OFF = 0;
const status = ref<OtaStatus | null>(null);
const auto = ref(true);
const confirm = ref<OtaConfirm>(OTA_CONFIRM.none);
const file = ref<File | null>(null);
let recheck: ReturnType<typeof setTimeout> | undefined;

async function readStatus(): Promise<void> {
  status.value = await api.otaStatus().catch(() => status.value);
  /* Version en essai : relue apres la minute de validation. */
  clearTimeout(recheck);
  if (status.value?.img === OTA_IMAGE.trial) recheck = setTimeout(readStatus, TRIAL_RECHECK_MS);
}
/* La verification automatique vient de la config : tant qu'elle n'est pas lue, l'interrupteur reste grise, plutot que
   d'afficher « active » par defaut sur un boitier ou elle est coupee. */
const { config, failed: configFailed, load: loadConfig } = useConfig(c => {
  auto.value = isFlagOn(c.update_auto, true);   // le firmware envoie 0 / 1 ; absent (firmware d'avant) = active
});
onMounted(async () => {
  await readStatus();
  const s = status.value;
  if (s && updateAvailable(s) && !checking.value) check.value = { tone: TONE.warning, text: t('Installée {0}, disponible {1}.', withoutV(s.version), withoutV(s.latest)) };
});
onUnmounted(() => clearTimeout(recheck));

/* Un seul emplacement : ce boitier ne peut pas se remplacer lui-meme (ota_by_launcher, ota.c). */
const byLauncher = computed(() => isFlagOn(status.value?.launcher, false));
const launcherUpdates = computed(() => isFlagOn(status.value?.launcher_update, false));
const available = computed(() => updateAvailable(status.value));
const rollbackInfo = computed<Message | null>(() => {
  const s = status.value;
  if (!s || s.rb_auto === undefined) return null;   // firmware d'avant : rien a afficher
  if (s.img === OTA_IMAGE.trial) return { tone: TONE.warning, text: t('Version en essai : validée après 1 min sans plantage, sinon retour automatique à la précédente.') };
  if (s.rb_auto === ROLLBACK_AUTO_ON) return { tone: TONE.ok, text: t('Retour automatique : actif (une mise à jour qui plante au démarrage est annulée toute seule).') };
  if (s.rb_auto === ROLLBACK_AUTO_OFF) return { tone: TONE.neutral, text: t('Retour automatique : inactif sur ce boîtier (bootloader d\'avant, voir le README du firmware pour l\'activer).') };
  return { tone: TONE.neutral, text: t('Retour automatique : vérifié à la prochaine mise à jour.') };
});
const cancelled = computed(() => (status.value?.annulee && status.value.annulee_auto ? status.value.annulee : ''));
const canRollback = computed(() => !status.value || isFlagOn(status.value.rb_possible, true));

async function checkLatest(): Promise<void> {
  checking.value = true;
  check.value = { tone: TONE.neutral, text: t('Le boîtier interroge GitHub…') };
  try {
    const s = await api.otaCheck(phase => {
      check.value = { tone: TONE.neutral, text: phase === CHECK_PHASE.waiting ? t('Le boîtier attend la fin de la connexion du cloud…') : t('Le boîtier interroge GitHub…') };
    });
    status.value = s;
    const latest = withoutV(s.latest), installed = withoutV(s.version);
    state.updateAvailable = updateAvailable(s);
    if (!latest) check.value = { tone: TONE.danger, text: t('Le boîtier n\'a pas pu lire la dernière version (Internet ? limite de l\'API GitHub ?)') };
    else if (isNewer(latest, installed)) check.value = { tone: TONE.warning, text: t('Installée {0}, disponible {1}.', installed, latest) };
    else check.value = { tone: TONE.ok, text: installed === latest ? t('{0} = dernière version.', installed) : t('Installée {0}, dernière release {1}.', installed, latest) };
  } catch (e) {
    check.value = { tone: TONE.danger, text: e === FAILURE.github ? t('Pas de réponse de GitHub (Internet ?)') : t('Le boîtier ne répond pas.') };
  } finally { checking.value = false; }
}

/* L'instant du dernier demarrage, d'apres le statut deja relu par l'interface : lu AVANT l'installation, il permet
   de reconnaitre le redemarrage (voir waitForReboot). */
const lastBoot = (): number | null => (state.status && state.statusOkAt ? bootInstant(state.status.uptime, state.statusOkAt) : null);
/* Le boitier redemarre : on attend qu'il soit revenu sur un nouveau demarrage, puis on recharge la page (sa nouvelle
   interface). Une image refusee a la verification rejette : l'appelant affiche l'echec. */
async function waitAndReload(text: string, bootBefore: number | null): Promise<void> {
  outcome.value = { tone: TONE.ok, text };
  const s = await api.waitForReboot(bootBefore);
  outcome.value = s ? { tone: TONE.ok, text: t('Redémarré sur la version {0}, rechargement…', s.version || '?') }
    : { tone: TONE.warning, text: t('Le boîtier ne répond pas encore : recharge la page dans un instant.') };
  if (s) setTimeout(() => location.reload(), 900);
}
async function install(source: OtaSource): Promise<void> {
  confirm.value = OTA_CONFIRM.none; outcome.value = null;
  const fromGithub = source === OTA_SOURCE.github;
  progress.value = { value: 0, text: fromGithub ? t('téléchargement…') : t('envoi…') };
  const onProgress: Progress = (value, text) => { progress.value = { value: value ?? progress.value?.value ?? null, text }; };
  const bootBefore = lastBoot();
  try {
    if (fromGithub) await api.otaInstall(onProgress, status.value?.latest_url ?? '');
    else if (file.value) await api.otaUpload(file.value, onProgress);
    else return;
    progress.value = { value: 1, text: fromGithub ? t('installée') : t('reçu') };
    await waitAndReload(fromGithub ? t('Installée : redémarrage, reconnexion…') : t('Reçu : vérification et redémarrage (environ 5 s), reconnexion…'), bootBefore);
  } catch (e) {
    progress.value = null;
    outcome.value = { tone: TONE.danger, text: typeof e === 'string' ? t('Échec : {0}. Le boîtier garde sa version.', e) : t('Échec. Le boîtier garde sa version.') };
  }
}
/* Carte installee par ISNO Launcher : la carte redemarre sur lui, il prend l'image au hub, l'installe et relance. Deux
   redemarrages et un telechargement : bien plus long qu'une mise a jour ordinaire. */
const LAUNCHER_POLL_MS = 3000, LAUNCHER_WAIT_MS = 6 * 60 * 1000;
async function installByLauncher(): Promise<void> {
  confirm.value = OTA_CONFIRM.none; outcome.value = null;
  const before = status.value?.version, bootBefore = lastBoot();
  try { await api.otaByLauncher(); }
  catch (e) { outcome.value = { tone: TONE.danger, text: t('Échec : {0}. Le boîtier garde sa version.', firmwareText(String(e))) }; return; }
  progress.value = { value: null, text: t('ISNO Launcher installe la mise à jour. Ne débranche pas la carte (2 à 3 minutes).') };
  let sawDown = false;
  for (const end = Date.now() + LAUNCHER_WAIT_MS; Date.now() < end;) {
    await new Promise(resolve => setTimeout(resolve, LAUNCHER_POLL_MS));
    const s = await api.otaStatus().catch(() => null);
    if (!s) { sawDown = true; continue; }
    if (!backFromLauncher({ sawDown, before, version: s.version, bootBefore, bootNow: lastBoot() })) continue;
    progress.value = null;
    outcome.value = s.version === before
      ? { tone: TONE.warning, text: t('La carte est revenue sur la version {0} : la mise à jour n\'a pas pu se faire. Réessaie dans quelques minutes.', s.version) }
      : { tone: TONE.ok, text: t('Redémarré sur la version {0}, rechargement…', s.version || '?') };
    if (s.version !== before) setTimeout(() => location.reload(), 900);
    return;
  }
  progress.value = null;
  outcome.value = { tone: TONE.warning, text: t('Le boîtier ne répond pas encore : recharge la page dans un instant.') };
}
async function rollback(): Promise<void> {
  confirm.value = OTA_CONFIRM.none;
  const bootBefore = lastBoot();
  try { await api.otaRollback(); }
  catch (e) {
    if (e === HTTP_CONFLICT && status.value) {   // refus : aucune version precedente valide (le boitier ne redemarre pas)
      status.value = { ...status.value, rb_possible: FLAG.off };
      return;
    }
  }
  const previous = status.value?.precedente;
  const text = previous ? t('Retour à la version {0} : redémarrage, reconnexion…', previous) : t('Retour à la version précédente : redémarrage, reconnexion…');
  try { await waitAndReload(text, bootBefore); }
  catch (e) { outcome.value = { tone: TONE.danger, text: t('Échec : {0}.', String(e)) }; }
}
async function toggleAuto(on: boolean): Promise<void> {
  const r = await api.saveConfig({ update_auto: on }).catch(() => null);
  if (r && r.ok) toast(on ? t('Vérification automatique activée') : t('Vérification automatique désactivée'));
  else { auto.value = !on; toast(t('Échec de l\'enregistrement')); }
}
const currentVersion = computed(() => {
  const s = status.value;
  if (!s) return '';
  return s.part ? t('Version courante : {0} · partition {1}', s.version, s.part) : t('Version courante : {0}', s.version);
});
const looksFull = computed(() => !!file.value && /full/i.test(file.value.name));
function onFileChosen(f: File | null): void { file.value = f; confirm.value = OTA_CONFIRM.none; }
</script>

<template>
  <OpCard :title="t('Mise à jour (OTA)')" :sub="currentVersion">
    <div v-if="byLauncher && launcherUpdates" class="ota">
      <p class="hint">{{ t('OpenProfalux a été installé par ISNO Launcher. Il installe aussi les mises à jour, depuis le hub ISNO.') }}</p>
      <div class="row">
        <OpButton :disabled="checking || !!progress" @click="checkLatest">{{ t('Vérifier la dernière version') }}</OpButton>
        <OpButton v-if="available && status" :variant="BUTTON.primary" :icon="ICON.ota" :disabled="!!progress" @click="confirm = OTA_CONFIRM.github">{{ t('Installer {0}', withoutV(status.latest)) }}</OpButton>
      </div>
      <OpStatline v-if="check" :tone="check.tone" role="status">{{ check.text }}</OpStatline>
      <OpStatline v-if="confirm === OTA_CONFIRM.github" :tone="TONE.warning">{{ t('La carte va redémarrer sur ISNO Launcher, qui installe la mise à jour puis relance OpenProfalux (2 à 3 minutes).') }}
        <OpButton small :variant="BUTTON.primary" @click="installByLauncher">{{ t('Confirmer') }}</OpButton><OpButton small @click="confirm = OTA_CONFIRM.none">{{ t('Annuler') }}</OpButton></OpStatline>
      <div v-if="progress" class="progress"><OpProgress :value="progress.value" :label="t('Mise à jour')" /><span class="hint">{{ progress.text }}</span></div>
      <OpStatline v-if="outcome" :tone="outcome.tone">{{ outcome.text }}</OpStatline>
    </div>
    <div v-else-if="byLauncher" class="ota">
      <OpStatline :tone="TONE.neutral">{{ t('OpenProfalux a été installé par ISNO Launcher : c\'est lui qui installe aussi les mises à jour.') }}</OpStatline>
      <p class="hint">{{ t('Pour revenir au launcher : redémarre la carte. Sa LED est verte pendant 2 secondes. Appuie sur RESET pendant le vert, trois fois de suite. Rien n\'est effacé.') }}</p>
    </div>
    <div v-else class="ota">
      <OpStatline v-if="rollbackInfo" :tone="rollbackInfo.tone">{{ rollbackInfo.text }}</OpStatline>
      <OpStatline v-if="cancelled" :tone="TONE.danger">{{ t('La mise à jour {0} n\'a pas démarré correctement : le boîtier est revenu tout seul à la version précédente.', cancelled) }}</OpStatline>

      <h3 class="section-title">{{ t('Depuis GitHub') }}</h3>
      <div class="row">
        <OpButton :disabled="checking" @click="checkLatest">{{ t('Vérifier la dernière version') }}</OpButton>
        <OpButton v-if="available && status" :variant="BUTTON.primary" :icon="ICON.ota" :disabled="!!progress" @click="confirm = OTA_CONFIRM.github">{{ t('Installer {0}', withoutV(status.latest)) }}</OpButton>
      </div>
      <OpStatline v-if="check" :tone="check.tone" role="status">{{ check.text }}</OpStatline>
      <p v-else class="hint">{{ t('Le boîtier interroge GitHub et récupère la dernière release publiée.') }}</p>
      <OpStatline v-if="confirm === OTA_CONFIRM.github" :tone="TONE.warning"><RichText :text="t('Le boîtier va télécharger la mise à jour puis <b>redémarrer</b> (environ 30 s).')" />{{ ' ' }}
        <OpButton small :variant="BUTTON.primary" @click="install(OTA_SOURCE.github)">{{ t('Confirmer') }}</OpButton><OpButton small @click="confirm = OTA_CONFIRM.none">{{ t('Annuler') }}</OpButton></OpStatline>
      <div class="option">
        <OpSwitch v-model="auto" :disabled="!config" @update:model-value="toggleAuto">{{ t('Vérification automatique') }}</OpSwitch>
        <OpStatline v-if="configFailed" :tone="TONE.danger"><RichText :text="t('<b>Configuration non lue</b> : réglage indisponible pour l\'instant.')" />{{ ' ' }}
          <OpButton small @click="loadConfig">{{ t('Réessayer') }}</OpButton></OpStatline>
        <p class="hint">{{ t('Le boîtier interroge GitHub toutes les 6 h (entité de mise à jour Home Assistant). Désactivée, il ne le fait que sur le bouton ci-dessus.') }}</p>
      </div>

      <h3 class="section-title">{{ t('Depuis un fichier') }}</h3>
      <OpFileInput accept=".bin" :label="t('Choisir le firmware (.bin)')" @chosen="onFileChosen" />
      <OpStatline v-if="looksFull && file" :tone="TONE.warning"><RichText :text="t('« {0} » ressemble à un binaire <b>complet</b> (flash par câble), pas à une image OTA : l\'OTA le refusera. Prends plutôt le fichier « -ota.bin ».')" :args="[file.name]" /></OpStatline>
      <div class="row">
        <OpButton :variant="BUTTON.primary" :disabled="!file || !!progress" @click="confirm = OTA_CONFIRM.file">{{ t('Flasher') }}</OpButton>
        <OpButton :variant="BUTTON.danger" :disabled="!canRollback || !!progress" @click="confirm = OTA_CONFIRM.rollback">{{ t('↩ Version précédente') }}</OpButton>
      </div>
      <OpStatline v-if="confirm === OTA_CONFIRM.file && file" :tone="TONE.warning">{{ t('Envoyer « {0} » au boîtier, puis redémarrer dessus ?', file.name) }}
        <OpButton small :variant="BUTTON.primary" @click="install(OTA_SOURCE.file)">{{ t('Confirmer') }}</OpButton><OpButton small @click="confirm = OTA_CONFIRM.none">{{ t('Annuler') }}</OpButton></OpStatline>
      <OpStatline v-if="confirm === OTA_CONFIRM.rollback" :tone="TONE.warning">{{ status?.precedente ? t('Revenir à la version {0} et redémarrer ?', status.precedente) : t('Revenir à la version précédente et redémarrer ?') }}
        <OpButton small :variant="BUTTON.danger" @click="rollback">{{ t('Revenir') }}</OpButton><OpButton small @click="confirm = OTA_CONFIRM.none">{{ t('Annuler') }}</OpButton></OpStatline>
      <p v-if="!canRollback" class="hint">{{ t('Pas de version précédente valide sur ce boîtier : rien vers quoi revenir (première installation, ou mise à jour annulée).') }}</p>

      <div v-if="progress" class="progress"><OpProgress :value="progress.value" :label="t('Mise à jour')" /><span class="hint">{{ progress.text }}</span></div>
      <OpStatline v-if="outcome" :tone="outcome.tone">{{ outcome.text }}</OpStatline>
      <p class="hint">{{ t('Écrit sur la partition inactive, puis redémarre dessus. Si la nouvelle version plante dans sa première minute, le boîtier revient tout seul à l\'ancienne (retour automatique actif). Ne pas le débrancher pendant cette minute : il reviendrait aussi à l\'ancienne version.') }}</p>
    </div>
  </OpCard>
</template>

<style scoped>
.ota{display:grid;gap:12px}
.option{display:grid;gap:4px}
.option .hint{padding-left:48px}
.progress{display:grid;gap:6px}
</style>
