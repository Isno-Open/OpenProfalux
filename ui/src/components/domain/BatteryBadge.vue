<script setup lang="ts">
// Pile d'une telecommande (bit VLOW des trames) : rien tant qu'aucune trame n'a ete vue.
import OpIcon from '#isno-ui/components/OpIcon.vue';
import OpBadge from '#isno-ui/components/OpBadge.vue';
import type { BatteryState } from '../../api/types';
import { TONE } from '../../domain';
import { ICON } from '../../icons';
import { t } from '../../i18n/index';
withDefaults(defineProps<{ battery?: BatteryState | null }>(), { battery: null });
</script>

<template>
  <OpBadge v-if="battery?.low" :tone="TONE.danger" :title="t('Bit « pile faible » vu sur plusieurs appuis d\'affilée')">
    <OpIcon :name="ICON.batteryLow" size="1.15em" />{{ t('pile faible') }}
  </OpBadge>
  <span v-else-if="battery" class="battery-ok" :title="t('Pile OK (dernière trame reçue)')"><OpIcon :name="ICON.battery" size="1.15em" /></span>
</template>

<style scoped>
.battery-ok{display:inline-flex}
</style>
