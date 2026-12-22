<script setup lang="ts">
// Les releves io d'un volet io : destinations, charges utiles par commande, basse conso, fabricant et statut,
// captes a l'appairage. Visibles et modifiables (en hexadecimal) : on corrige un octet mal capte sans reappairer.
// Le firmware n'applique l'edition que si les huit champs sont la (h_volet_txparams) ; la porteuse de la fiche
// repart avec, sinon elle reviendrait a celle du profil.
import { computed, reactive, ref, useId, watch } from 'vue';
import type { Device } from '../../api/types';
import { BUTTON, IO_FIELD, TONE, type IoFieldName, type Tone } from '../../domain';
import { ICON } from '../../icons';
import OpDetails from '#isno-ui/components/OpDetails.vue';
import OpField from '#isno-ui/components/OpField.vue';
import OpButton from '#isno-ui/components/OpButton.vue';
import OpStatline from '#isno-ui/components/OpStatline.vue';
import { t } from '../../i18n/index';

const props = defineProps<{ device: Device; onSave: (values: Record<IoFieldName, string> & { freq_khz: number }) => Promise<unknown> }>();

const labels = computed<Record<IoFieldName, string>>(() => ({
  [IO_FIELD.target]: t('Destination des commandes'),
  [IO_FIELD.enrolment]: t('Destination d\'enrôlement'),
  [IO_FIELD.payloadUp]: t('Charge utile Montée'),
  [IO_FIELD.payloadStop]: t('Charge utile Stop'),
  [IO_FIELD.payloadDown]: t('Charge utile Descente'),
  [IO_FIELD.lowPower]: t('Basse conso'),
  [IO_FIELD.manufacturer]: t('Fabricant (man_id)'),
  [IO_FIELD.pairStatus]: t('Statut d\'enrôlement'),
}));
const NAMES = Object.values(IO_FIELD);
const values = reactive<Record<IoFieldName, string>>({
  [IO_FIELD.target]: '', [IO_FIELD.enrolment]: '', [IO_FIELD.payloadUp]: '', [IO_FIELD.payloadStop]: '',
  [IO_FIELD.payloadDown]: '', [IO_FIELD.lowPower]: '', [IO_FIELD.manufacturer]: '', [IO_FIELD.pairStatus]: '',
});
const message = ref<{ tone: Tone; text: string } | null>(null);
const uid = useId();

/* Le statut est relu toutes les 3 s : on ne reremplit que si la fiche a vraiment change. */
watch(() => JSON.stringify(NAMES.map(n => props.device[n] ?? '')), () => {
  for (const n of NAMES) values[n] = props.device[n] ?? '';
}, { immediate: true });

async function save(): Promise<void> {
  message.value = null;
  try {
    await props.onSave({ ...values, freq_khz: props.device.freq_khz ?? 0 });
    message.value = { tone: TONE.ok, text: t('Relevés enregistrés.') };
  } catch { message.value = { tone: TONE.danger, text: t('Refusé : un champ n\'est pas un hexadécimal de la bonne longueur.') }; }
}
</script>

<template>
  <OpDetails :title="t('Relevés io captés')" :icon="ICON.system">
    <p class="hint">{{ t('Captés de ta télécommande à l\'appairage. Octets en hexadécimal, séparés par des espaces.') }}</p>
    <div class="fields">
      <OpField v-for="n in NAMES" :key="n" :label="labels[n]" :control="`${uid}-${n}`">
        <input :id="`${uid}-${n}`" v-model="values[n]" class="op-input mono" type="text" autocomplete="off" spellcheck="false">
      </OpField>
    </div>
    <div class="row"><OpButton :variant="BUTTON.primary" @click="save">{{ t('Enregistrer les relevés') }}</OpButton></div>
    <OpStatline v-if="message" :tone="message.tone">{{ message.text }}</OpStatline>
  </OpDetails>
</template>

<style scoped>
.fields{display:grid;gap:14px}
@media (min-width:620px){.fields{grid-template-columns:1fr 1fr}}
</style>
