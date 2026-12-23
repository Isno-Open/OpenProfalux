<script setup lang="ts">
// Outils de diagnostic io-homecontrol : ecoute io permanente (chaque trame captee part au Journal), vidage des
// identites io, et reperes de phase poses dans le Journal avant un geste. L'appairage, lui, se fait par l'ecran
// guide d'Ajouter un appareil.
import { onMounted, ref } from 'vue';
import api from '../../api/index';
import { BUTTON, IO_BANNER, SECTION, TAB, TONE, type Tone } from '../../domain';
import OpButton from '#isno-ui/components/OpButton.vue';
import OpStatline from '#isno-ui/components/OpStatline.vue';
import RichText from '../RichText.vue';
import { t } from '../../i18n/index';

const listening = ref(false);
const confirmErase = ref(false);
const message = ref<{ tone: Tone; text: string } | null>(null);

/* L'ecoute io survit a un changement d'onglet et a un rechargement : le boitier dit ou elle en est. */
onMounted(async () => {
  try { listening.value = !!(await api.ioListenState()).on; } catch { /* boitier muet : le bouton reste sur « arretee » */ }
});

async function toggleListen(): Promise<void> {
  try {
    const d = await api.ioListen(!listening.value);
    listening.value = !!d.on;
    message.value = listening.value
      ? { tone: TONE.ok, text: t('Écoute io active. Appuie sur un bouton de la télécommande io : chaque trame s\'écrit dans le Journal. L\'écoute Profalux est suspendue pendant ce temps.') }
      : { tone: TONE.neutral, text: t('Écoute io arrêtée.') };
  } catch { message.value = { tone: TONE.danger, text: t('Impossible de changer l\'écoute io.') }; }
}
async function erase(): Promise<void> {
  confirmErase.value = false;
  try {
    const d = await api.ioErase();
    message.value = { tone: TONE.ok, text: t('Identités io vidées ({0}). Les volets io ne sont pas supprimés.', d.erased ?? 0) };
  } catch { message.value = { tone: TONE.danger, text: t('Échec du vidage.') }; }
}
async function banner(label: string): Promise<void> {
  try {
    await api.ioBanner(label);
    message.value = { tone: TONE.ok, text: t('Repère « {0} » posé dans le Journal. Fais le geste maintenant.', label) };
  } catch { message.value = { tone: TONE.danger, text: t('Échec du repère.') }; }
}
</script>

<template>
  <div class="io-tools">
    <p class="hint"><RichText :text="t('L\'appairage d\'un volet io se fait dans <link>Ajouter un appareil</link>. Ici, seulement l\'écoute et la maintenance io. L\'écoute io est exclusive de l\'écoute Profalux : tant qu\'elle est active, le reste de la radio attend.')">
      <template #link="{ text }"><a :href="`#${TAB.remotes}/${SECTION.add}`">{{ text }}</a></template></RichText></p>
    <div class="row">
      <OpButton @click="toggleListen">{{ listening ? t('Écoute io permanente : active') : t('Écoute io permanente : arrêtée') }}</OpButton>
      <OpButton @click="banner(IO_BANNER.remoteProg)">{{ t('Repère : PROG télécommande') }}</OpButton>
      <OpButton @click="banner(IO_BANNER.gateway)">{{ t('Repère : passerelle') }}</OpButton>
      <OpButton :variant="BUTTON.danger" @click="confirmErase = true">{{ t('Vider les identités io') }}</OpButton>
    </div>
    <OpStatline v-if="confirmErase" :tone="TONE.warning">{{ t('Vider les identités io ? Les volets io déjà appairés ne répondront plus tant qu\'ils ne sont pas réappairés.') }}
      <OpButton small :variant="BUTTON.danger" @click="erase">{{ t('Vider') }}</OpButton><OpButton small @click="confirmErase = false">{{ t('Annuler') }}</OpButton></OpStatline>
    <OpStatline v-if="message" :tone="message.tone">{{ message.text }}</OpStatline>
    <p class="hint"><RichText :text="t('Trace persistante des gestes io : <link>ouvrir la trace io</link>.')">
      <template #link="{ text }"><a href="/api/io/trace" target="_blank" rel="noopener">{{ text }}</a></template></RichText></p>
  </div>
</template>

<style scoped>
.io-tools{display:grid;gap:12px}
</style>
