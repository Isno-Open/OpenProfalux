<script setup lang="ts">
// Fin de l'enrolement KeeLoq : l'identite devient un volet, sous le nom donne (/api/pfx/save_volet). Avant, elle
// n'est qu'une session du boitier.
import { ref } from 'vue';
import { refresh, toast } from '../../../store';
import { hasComma, nameMax, nameTooLong, nameTooLongText, type ProfileView } from '../../../profiles';
import api from '../../../api/index';
import { BUTTON } from '../../../domain';
import OpButton from '../../../components/base/OpButton.vue';
import { dropDraft, read } from './pfx-session';

defineProps<{ profile: ProfileView }>();
const emit = defineEmits<{ done: [name: string] }>();
const name = ref('');

async function save(): Promise<void> {
  const n = name.value.trim();
  if (!n) { toast('Donne un nom au volet'); return; }
  if (hasComma(n)) { toast('La virgule n\'est pas permise dans un nom de volet'); return; }
  if (nameTooLong(n)) { toast(nameTooLongText()); return; }
  try {
    await api.pfxSave(n);
    toast('Volet créé : voir l\'onglet Volets');
    name.value = '';
    dropDraft();    // session finie : le prochain enrolement repart du profil
    await read();   // l'identite a migre vers le volet
    refresh();
    emit('done', n);
  } catch { toast('Échec de l\'enregistrement'); }
}
</script>

<template>
  <p class="hint">Pour le retrouver dans l'onglet <b>Volets</b> et le piloter depuis Home Assistant.</p>
  <div class="row line">
    <input v-model="name" class="op-input" placeholder="Nom du volet (ex : Salon)" :maxlength="nameMax()" aria-label="Nom du volet">
    <OpButton :variant="BUTTON.primary" @click="save">💾 Enregistrer</OpButton>
  </div>
</template>

<style scoped>
.line{flex-wrap:nowrap}
.line .op-input{flex:1;min-width:0}
</style>
