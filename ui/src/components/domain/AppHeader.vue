<script setup lang="ts">
// L'en-tete d'OpenProfalux : le cadre commun (OpHeader, isno-ui) avec le logo, le nom, le mode de secours du
// Wi-Fi et les indicateurs du boitier.
import { computed } from 'vue';
import { state, logout } from '../../store';
import type { Theme } from '../../domain';
import AppLogo from './AppLogo.vue';
import OpHeader from '#isno-ui/components/OpHeader.vue';
import OpPill from '#isno-ui/components/OpPill.vue';

defineProps<{ theme: Theme }>();
const emit = defineEmits<{ 'toggle-theme': [] }>();
const status = computed(() => state.status);
const wifi = computed(() => status.value?.wifi);
</script>

<template>
  <OpHeader title="OpenProfalux" tagline="Volets Profalux 868" :theme="theme" :can-logout="state.isProtected"
            @toggle-theme="emit('toggle-theme')" @logout="logout">
    <template #logo><AppLogo /></template>
    <template #title><span v-if="wifi?.fallback" class="fallback"
        title="Le boîtier n'a pas pu rejoindre ton Wi-Fi. Il réessaie toutes les 30 s et redémarrera tout seul dès que le réseau répond.">(mode de secours)</span></template>
    <template #indicators>
      <OpPill :on="!!wifi?.connected">Wi-Fi</OpPill>
      <OpPill :on="!!status?.mqtt">MQTT</OpPill>
    </template>
  </OpHeader>
</template>

<style scoped>
.fallback{font-size:.78rem;color:var(--warn);font-weight:600}
</style>
