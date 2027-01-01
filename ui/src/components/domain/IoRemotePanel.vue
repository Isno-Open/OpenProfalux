<script setup lang="ts">
// La telecommande d'origine d'un volet io : associee, ses appuis font suivre la position. Un volet appaire depuis
// cette version la retient tout seul ; un volet plus ancien l'apprend ici, d'un seul appui, sans reappairage.
import { computed, ref } from 'vue';
import api from '../../api/index';
import type { Device } from '../../api/types';
import { BUTTON, SECTION, TAB, TONE, type Tone } from '../../domain';
import { ICON } from '../../icons';
import { isBubendorff, isIo } from '../../profiles';
import { refresh, state } from '../../store';
import OpButton from '#isno-ui/components/OpButton.vue';
import OpField from '#isno-ui/components/OpField.vue';
import OpStatline from '#isno-ui/components/OpStatline.vue';
import RichText from '../RichText.vue';
import { firmwareText, t } from '../../i18n/index';

const props = defineProps<{ device: Device }>();
const busy = ref(false);
const message = ref<{ tone: Tone; text: string } | null>(null);
/* Meme regle que update_io_following (shutters.c) : une seule modulation ecoutee a la fois. */
const mixed = computed(() => (state.status?.volets ?? []).some(d => !d.central && !isIo(d) && !isBubendorff(d)));

async function attach(): Promise<void> {
  busy.value = true;
  message.value = { tone: TONE.neutral, text: t('Appuie sur un bouton de la télécommande d\'origine, dans les 8 secondes.') };
  try {
    const heard = await api.ioRemote(props.device.id, true);
    message.value = heard
      ? { tone: TONE.ok, text: t('Télécommande d\'origine associée.') }
      : { tone: TONE.warning, text: t('Aucune télécommande io entendue. Rapproche-toi du boîtier et recommence.') };
    refresh();
  } catch (e) { message.value = { tone: TONE.danger, text: t('Refusé : {0}', firmwareText(String(e))) }; } finally { busy.value = false; }
}
async function detach(): Promise<void> {
  busy.value = true;
  try {
    await api.ioRemote(props.device.id, false);
    message.value = { tone: TONE.neutral, text: t('Télécommande d\'origine oubliée.') };
    refresh();
  } catch (e) { message.value = { tone: TONE.danger, text: t('Refusé : {0}', firmwareText(String(e))) }; } finally { busy.value = false; }
}
</script>

<template>
  <OpField :label="t('Télécommande d\'origine')" :hint="t('Associée, la position du volet suit aussi quand tu te sers d\'elle.')">
    <p v-if="device.serials.length" class="value"><code>{{ device.serials.join(', ') }}</code></p>
    <div class="row">
      <OpButton small :icon="ICON.remote" :disabled="busy" @click="attach">{{ t('Associer une télécommande d\'origine') }}</OpButton>
      <OpButton v-if="device.serials.length" small :variant="BUTTON.danger" :disabled="busy" @click="detach">{{ t('Oublier') }}</OpButton>
    </div>
    <OpStatline v-if="message" :tone="message.tone">{{ message.text }}</OpStatline>
    <template v-if="device.serials.length">
      <OpStatline v-if="mixed" :tone="TONE.warning">{{ t('Ce boîtier a aussi des appareils d\'un autre protocole : il n\'écoute qu\'un protocole à la fois, et la télécommande io n\'est pas suivie.') }}</OpStatline>
      <OpStatline v-else-if="state.status && !state.status.listening" :tone="TONE.warning"><RichText :text="t('<b>Écoute RF permanente coupée :</b> le boîtier n\'entend pas ta télécommande, la position ne suivra pas. Active-la dans <link>Système › Appareil</link>.')">
        <template #link="{ text }"><a :href="`#${TAB.system}/${SECTION.device}`">{{ text }}</a></template></RichText></OpStatline>
    </template>
  </OpField>
</template>

<style scoped>
.value{margin:0;font-size:.9rem}
</style>
