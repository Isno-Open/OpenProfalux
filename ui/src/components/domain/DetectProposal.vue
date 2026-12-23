<script setup lang="ts">
// « Tu ne connais pas la marque ? » : on ecoute chaque radio de la carte pendant que l'utilisateur presse sa
// telecommande, on retient la bande qui a entendu (le meilleur signal), puis on PROPOSE les methodes que classe
// pyramid-detect.js. Seule la bande est observable : le reste reste un choix de l'utilisateur.
import { computed, onMounted, ref } from 'vue';
import { profilesDoc, withRadio, radios } from '../../store';
import { rankProfiles } from '../../lib/detection';
import { bandLabel } from '../../profiles';
import api from '../../api/index';
import type { Profile } from '../../api/types';
import { BAND, TONE } from '../../domain';
import OpProgress from '#isno-ui/components/OpProgress.vue';
import OpStatline from '#isno-ui/components/OpStatline.vue';
import ProfileChoice from './ProfileChoice.vue';
import { t } from '../../i18n/index';
import RichText from '../../components/RichText.vue';

const props = defineProps<{ available: Profile[] }>();
const emit = defineEmits<{ choose: [profile: Profile]; cancel: [] }>();
const band = ref<string | null>(null);                             // bande en cours d'ecoute
const heard = ref<{ band: string; rssi: number } | null>(null);
const finished = ref(false);

onMounted(async () => {
  try {
    await withRadio(async () => {
      for (const r of (await radios()) || []) {
        band.value = r.band;
        const d = await api.listen(r.idx).catch(() => null);
        const rssi = d?.rssi ?? -200;
        if (d && d.n > 0 && (!heard.value || rssi > heard.value.rssi)) heard.value = { band: String(d.band), rssi };
        if (heard.value) break;   // une bande a entendu : inutile d'ecouter les autres
      }
    });
  } catch { /* radio occupee : le message est deja affiche */ }
  finished.value = true;
});
/* Proposition de pyramid-detect.js, limitee aux methodes que la carte sait faire. Confiant = un seul profil. */
const candidates = computed<Profile[]>(() => {
  if (!heard.value || !profilesDoc.value) return [];
  const ranking = rankProfiles({ band: heard.value.band }, profilesDoc.value);
  return ranking.proposed.map(c => c.profil).filter(p => props.available.includes(p) || props.available.some(d => d.nom === p.nom));
});
</script>

<template>
  <div class="detection">
    <button type="button" class="back-link" @click="emit('cancel')">{{ t('‹ Choisir moi-même') }}</button>
    <template v-if="!finished">
      <OpStatline :tone="TONE.neutral"><RichText :text="t('<b>Presse et MAINTIENS ta télécommande.</b> J\'écoute la bande {0} (~15 s)…')" :args="[bandLabel(band || BAND.mhz868)]" /></OpStatline>
      <OpProgress :label="t('Écoute en cours')" />
    </template>
    <template v-else-if="heard && candidates.length">
      <p class="sub"><RichText :text="t('Entendu sur la bande <b>{0}</b> ({1} dBm).')" :args="[bandLabel(heard.band), heard.rssi]" />
        {{ candidates.length > 1 ? t('Plusieurs profils possibles, choisis :') : t('Profil proposé, confirme ou choisis autrement :') }}</p>
      <div class="list">
        <ProfileChoice v-for="p in candidates" :key="p.nom" :profile="p" :proposed="candidates.length === 1" @choose="emit('choose', p)" />
      </div>
    </template>
    <OpStatline v-else :tone="TONE.warning">{{ t('Rien entendu. Rapproche la télécommande du boîtier et réessaie, ou choisis toi-même le type et la marque.') }}</OpStatline>
  </div>
</template>

<style scoped>
.detection{display:grid;gap:12px}
.detection > .back-link{justify-self:start}
.sub{margin:0;color:var(--muted);font-size:.9rem}
.list{display:grid;gap:9px}
</style>
