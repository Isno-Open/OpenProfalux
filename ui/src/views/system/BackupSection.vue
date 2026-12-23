<script setup lang="ts">
// Systeme › Sauvegarde : telecharger la config (appareils, telecommandes, calibration), la restaurer, et revenir a
// celle d'avant la derniere restauration (le boitier en garde une copie).
import { onMounted, ref } from 'vue';
import { refresh } from '../../store';
import api from '../../api/index';
import { download } from '../../downloads';
import type { RestoreReply, UndoInfo } from '../../api/types';
import { BUTTON, DOWNLOAD, TONE, type Tone } from '../../domain';
import OpCard from '#isno-ui/components/OpCard.vue';
import OpButton from '#isno-ui/components/OpButton.vue';
import OpStatline from '#isno-ui/components/OpStatline.vue';
import OpFileInput from '#isno-ui/components/OpFileInput.vue';
import { locale, t } from '../../i18n/index';

/* Raisons de refus du firmware (champ err de /api/restore). */
const restoreErrors = (): Record<string, string> => ({
  format: t('Ce fichier n\'est pas une sauvegarde de config (l\'export des trames ?). Rien n\'a été modifié.'),
  copie: t('Copie de la config actuelle impossible : restauration annulée, rien n\'a été modifié.'),
  nvs: t('Config restaurée mais pas enregistrée (mémoire pleine) : elle sera perdue au redémarrage.'),
  horaires: t('Les horaires de cette sauvegarde sont illisibles : restauration annulée, rien n\'a été modifié.'),
  absente: t('Aucune config d\'avant à restaurer.'),
  cles: t('Mémoire pleine : les clés io n\'ont pas pu être remises en place. Ne relance pas la restauration : redémarre le boîtier, puis reviens à la config d\'avant, qui les contient.'),
  io: t('Les clés io de cette sauvegarde sont illisibles, ou la mémoire est pleine : restauration annulée, rien n\'a été modifié.'),
});
const CONFIRM = { none: '', restore: 'restore', undo: 'undo' } as const;
type Confirm = (typeof CONFIRM)[keyof typeof CONFIRM];
const MIN_VALID_TIME = 1600000000;   // avant : horloge pas encore synchronisee
const file = ref<File | null>(null);
const confirm = ref<Confirm>(CONFIRM.none);
const result = ref<{ tone: Tone; text: string } | null>(null);
const undo = ref<UndoInfo | null>(null);
const readUndo = async (): Promise<void> => { undo.value = await api.undoInfo().catch(() => null); };
onMounted(readUndo);
const when = (time: number | undefined): string => (time && time > MIN_VALID_TIME ? new Date(time * 1000).toLocaleString(locale(), { day: '2-digit', month: '2-digit', hour: '2-digit', minute: '2-digit' }) : '');

const save = (): Promise<void> => download(DOWNLOAD.backup, 'openprofalux-backup.json', () => JSON.stringify({ version: 1, note: 'fausses données' }, null, 2));
/* Ce qui reste a faire a la main apres une restauration reussie. */
function outcome(r: RestoreReply, done: string): { tone: Tone; text: string } {
  const todo = [
    ...(r.io_missing ? [t('{0} volet(s) io sans clé : supprime-les et appaire-les de nouveau (sauvegarde d\'une version ancienne).', r.io_missing)] : []),
    ...(r.mqtt ? [t('Adresse MQTT reprise : ouvre Réseau, complète le mot de passe et les certificats si besoin, puis enregistre. Le boîtier redémarre.')] : []),
  ];
  return { tone: r.io_missing ? TONE.warning : TONE.ok, text: [done, ...todo].join(' ') };
}
async function restore(): Promise<void> {
  confirm.value = CONFIRM.none;
  if (!file.value) return;
  const r = await api.restore(await file.value.text()).catch(() => ({ ok: 0, err: '' }));
  result.value = r.ok ? outcome(r, t('Sauvegarde restaurée.')) : { tone: TONE.danger, text: restoreErrors()[r.err ?? ''] ?? t('Échec de la restauration.') };
  readUndo(); refresh();
}
async function undoRestore(): Promise<void> {
  confirm.value = CONFIRM.none;
  const r = await api.undoRestore().catch(() => ({ ok: 0, err: '' }));
  result.value = r.ok ? outcome(r, t('Config d\'avant restaurée. La config remplacée est gardée à sa place.')) : { tone: TONE.danger, text: restoreErrors()[r.err ?? ''] ?? t('Échec.') };
  readUndo(); refresh();
}
function onFileChosen(f: File | null): void { file.value = f; confirm.value = CONFIRM.none; }
</script>

<template>
  <OpCard :title="t('Sauvegarde')" :sub="t('Télécommandes, trames de référence et calibration. À garder hors de l\'ESP32 pour tout restaurer après un reset.')">
    <p class="hint">{{ t('Ce fichier contient de quoi commander tes volets, clés io comprises : garde-le pour toi. Le mot de passe MQTT n\'y est pas, ni la correction de fréquence, propre à chaque module radio. Refais-le de temps en temps : un volet io peut ignorer une carte restaurée depuis un fichier trop ancien.') }}</p>
    <div class="backup">
      <div class="row"><OpButton :variant="BUTTON.primary" @click="save">{{ t('⬇ Télécharger') }}</OpButton></div>
      <h3 class="section-title">{{ t('Restaurer') }}</h3>
      <OpFileInput accept=".json,application/json" :label="t('Choisir une sauvegarde (.json)')" @chosen="onFileChosen" />
      <div class="row"><OpButton :disabled="!file" @click="confirm = CONFIRM.restore">{{ t('Restaurer (remplace la config actuelle)') }}</OpButton></div>
      <OpStatline v-if="confirm === CONFIRM.restore && file" :tone="TONE.warning">{{ t('Remplacer toute la config actuelle par « {0} » ? Le boîtier garde une copie de l\'actuelle.', file.name) }}
        <OpButton small :variant="BUTTON.primary" @click="restore">{{ t('Remplacer') }}</OpButton><OpButton small @click="confirm = CONFIRM.none">{{ t('Annuler') }}</OpButton></OpStatline>
      <OpStatline v-if="result" :tone="result.tone">{{ result.text }}</OpStatline>
      <template v-if="undo?.available">
        <p class="hint">{{ when(undo.t) ? t('Config d\'avant la dernière restauration (du {0}) :', when(undo.t)) : t('Config d\'avant la dernière restauration :') }}
          <OpButton small @click="confirm = CONFIRM.undo">{{ t('↩ Revenir à cette config') }}</OpButton></p>
        <OpStatline v-if="confirm === CONFIRM.undo" :tone="TONE.warning">{{ t('Revenir à la config d\'avant la dernière restauration ? L\'actuelle sera gardée à sa place.') }}
          <OpButton small :variant="BUTTON.primary" @click="undoRestore">{{ t('Revenir') }}</OpButton><OpButton small @click="confirm = CONFIRM.none">{{ t('Annuler') }}</OpButton></OpStatline>
      </template>
    </div>
  </OpCard>
</template>

<style scoped>
.backup{display:grid;gap:12px}
</style>
