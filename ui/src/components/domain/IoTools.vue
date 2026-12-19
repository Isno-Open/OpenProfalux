<script setup lang="ts">
// Outils de diagnostic io-homecontrol : ecoute io permanente (chaque trame captee part au Journal), vidage des
// identites io, et reperes de phase poses dans le Journal avant un geste. L'appairage, lui, se fait par l'ecran
// guide d'Ajouter un appareil.
import { ref } from 'vue';
import api from '../../api/index';
import { BUTTON, IO_BANNER, SECTION, TAB, TONE, type Tone } from '../../domain';
import OpButton from '#isno-ui/components/OpButton.vue';
import OpStatline from '#isno-ui/components/OpStatline.vue';

const listening = ref(false);
const confirmErase = ref(false);
const message = ref<{ tone: Tone; text: string } | null>(null);

async function toggleListen(): Promise<void> {
  try {
    const d = await api.ioListen(!listening.value);
    listening.value = !!d.on;
    message.value = listening.value
      ? { tone: TONE.ok, text: 'Écoute io active. Appuie sur un bouton de la télécommande io : chaque trame s\'écrit dans le Journal. L\'écoute Profalux est suspendue pendant ce temps.' }
      : { tone: TONE.neutral, text: 'Écoute io arrêtée.' };
  } catch { message.value = { tone: TONE.danger, text: 'Impossible de changer l\'écoute io.' }; }
}
async function erase(): Promise<void> {
  confirmErase.value = false;
  try {
    const d = await api.ioErase();
    message.value = { tone: TONE.ok, text: `Identités io vidées (${d.erased ?? 0}). Les volets io ne sont pas supprimés.` };
  } catch { message.value = { tone: TONE.danger, text: 'Échec du vidage.' }; }
}
async function banner(label: string): Promise<void> {
  try {
    await api.ioBanner(label);
    message.value = { tone: TONE.ok, text: `Repère « ${label} » posé dans le Journal. Fais le geste maintenant.` };
  } catch { message.value = { tone: TONE.danger, text: 'Échec du repère.' }; }
}
</script>

<template>
  <div class="io-tools">
    <p class="hint">L'appairage d'un volet io se fait dans <a :href="`#${TAB.remotes}/${SECTION.add}`">Ajouter un appareil</a>. Ici, seulement
      l'écoute et la maintenance io. L'écoute io est exclusive de l'écoute Profalux : tant qu'elle est active, le reste de la radio attend.</p>
    <div class="row">
      <OpButton @click="toggleListen">Écoute io permanente : {{ listening ? 'active' : 'arrêtée' }}</OpButton>
      <OpButton @click="banner(IO_BANNER.remoteProg)">Repère : PROG télécommande</OpButton>
      <OpButton @click="banner(IO_BANNER.gateway)">Repère : passerelle</OpButton>
      <OpButton :variant="BUTTON.danger" @click="confirmErase = true">Vider les identités io</OpButton>
    </div>
    <OpStatline v-if="confirmErase" :tone="TONE.warning">Vider les identités io ? Les volets io déjà appairés ne répondront plus tant qu'ils ne sont pas réappairés.
      <OpButton small :variant="BUTTON.danger" @click="erase">Vider</OpButton><OpButton small @click="confirmErase = false">Annuler</OpButton></OpStatline>
    <OpStatline v-if="message" :tone="message.tone">{{ message.text }}</OpStatline>
    <p class="hint">Trace persistante des gestes io : <a href="/api/io/trace" target="_blank" rel="noopener">ouvrir la trace io</a>.</p>
  </div>
</template>

<style scoped>
.io-tools{display:grid;gap:12px}
</style>
