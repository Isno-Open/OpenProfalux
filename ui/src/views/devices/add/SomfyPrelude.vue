<script setup lang="ts">
// Preambule du volet Somfy RTS : son nom et son adresse (24 bits), l'identite de la telecommande virtuelle que le
// moteur retiendra. Le volet est cree ici, avec le profil choisi : le boitier l'attribue avant tout appairage (sans
// lui, il prendrait le premier profil Somfy du catalogue, peut-etre d'un autre format de trame).
import { onMounted } from 'vue';
import { state, refresh } from '../../../store';
import { hasComma, nameMax, nameTooLong, nameTooLongText, type ProfileView } from '../../../profiles';
import api from '../../../api/index';
import { BUTTON, TONE } from '../../../domain';
import OpField from '../../../components/base/OpField.vue';
import OpButton from '../../../components/base/OpButton.vue';
import OpStatline from '../../../components/base/OpStatline.vue';
import { address, created, createdWith, message, name, startOver } from './somfy-session';

const props = defineProps<{ profile: ProfileView }>();
const emit = defineEmits<{ started: []; done: []; resumed: [] }>();

const NAME_EXISTS = 'exists';   // refus du firmware : un appareil porte deja ce nom
const ADDRESS_PATTERN = /^0x[0-9a-f]{6}$/i;
const ADDRESS_MAX = 0xFFFFFF;

onMounted(() => {
  /* Le volet en cours a ete supprime entre-temps (Appareils) : plus rien a appairer. */
  if (created.value && state.status && !state.status.volets.some(d => d.id === created.value)) startOver();
  if (created.value && createdWith.value !== props.profile.id) startOver();
  if (created.value) emit('resumed'); else emit('started');
});
function generate(): void {
  address.value = `0x${Math.floor(Math.random() * ADDRESS_MAX).toString(16).toUpperCase().padStart(6, '0')}`;
}
async function create(): Promise<void> {
  const n = name.value.trim();
  if (!n || hasComma(n)) { message.value = { tone: TONE.danger, text: 'Donne un nom au volet, sans virgule.' }; return; }
  if (nameTooLong(n)) { message.value = { tone: TONE.danger, text: nameTooLongText() }; return; }
  if (!ADDRESS_PATTERN.test(address.value.trim())) { message.value = { tone: TONE.danger, text: 'L\'adresse fait 6 chiffres hexadécimaux, par exemple 0x1A2B3C. Clique Générer.' }; return; }
  try {
    await api.somfyCreate({ id: n, address: address.value.trim(), profile: props.profile.id });
    created.value = n;
    createdWith.value = props.profile.id;
    message.value = { tone: TONE.ok, text: `Volet « ${n} » créé. Appaire maintenant le moteur.` };
    refresh();
    emit('done');
  } catch (e) {
    message.value = { tone: TONE.danger, text: e === NAME_EXISTS ? 'Ce nom existe déjà.' : 'Échec de la création.' };
  }
}
function another(): void { startOver(); emit('started'); }
</script>

<template>
  <OpField label="Nom du volet" control="somfy-name">
    <input id="somfy-name" v-model="name" class="op-input" placeholder="ex : Volet salon Somfy" :maxlength="nameMax()" :disabled="!!created">
  </OpField>
  <OpField label="Adresse (24 bits)" control="somfy-address" hint="L'identité de la télécommande virtuelle. Garde-la : c'est elle que le moteur retient.">
    <div class="row line">
      <input id="somfy-address" v-model="address" class="op-input mono" placeholder="0x123456" spellcheck="false" autocomplete="off" :disabled="!!created">
      <OpButton :disabled="!!created" @click="generate">Générer</OpButton>
    </div>
  </OpField>
  <div class="row">
    <OpButton :variant="BUTTON.primary" :disabled="!!created" @click="create">Créer le volet</OpButton>
    <OpButton v-if="created" :variant="BUTTON.ghost" @click="another">Créer un autre volet</OpButton>
  </div>
  <OpStatline v-if="message" :tone="message.tone">{{ message.text }}</OpStatline>
</template>

<style scoped>
.line{flex-wrap:nowrap}
.line .op-input{flex:1;min-width:0}
</style>
