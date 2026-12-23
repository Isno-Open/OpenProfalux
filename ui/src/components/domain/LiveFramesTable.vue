<script setup lang="ts">
// Les trames RF captees, les plus recentes d'abord, chargees par pages quand on descend. Le nom de la telecommande
// (ou du volet) et le bouton appris sont resolus depuis le statut ; chaque trame se rejoue. La premiere page se
// relit toutes les 5 s tant qu'on n'a pas defile (sinon on garde la position).
import { computed, onMounted, onUnmounted, ref } from 'vue';
import { state, toast } from '../../store';
import { navigate } from '../../router';
import api from '../../api/index';
import type { RfFrame } from '../../api/types';
import { COMMAND, EXISTING_DEVICE, MOVE_COMMANDS, RX_DECODER, RX_DECODER_LABEL, SECTION, TAB, TONE, type MoveCommand } from '../../domain';
import OpTable, { type Column } from '#isno-ui/components/OpTable.vue';
import OpBadge from '#isno-ui/components/OpBadge.vue';
import { locale, t } from '../../i18n/index';

const PAGE = 50;
const REFRESH_MS = 5000;
const frames = ref<RfFrame[]>([]);
const total = ref(0);
let loading = false;
async function loadMore(fromStart: boolean): Promise<void> {
  if (loading || (!fromStart && frames.value.length >= total.value && total.value)) return;
  loading = true;
  const d = await api.rf(fromStart ? 0 : frames.value.length, PAGE).catch(() => null);
  loading = false;
  if (!d) return;
  total.value = d.total;
  frames.value = fromStart ? d.frames : [...frames.value, ...d.frames];
}
let timer: ReturnType<typeof setInterval> | undefined;
onMounted(() => {
  api.radios().then(rs => { const b: string[] = []; for (const r of rs) b[r.idx] = r.band; bands.value = b; }).catch(() => {});
  loadMore(true);
  timer = setInterval(() => { if (!document.hidden && frames.value.length <= PAGE) loadMore(true); }, REFRESH_MS);
});
onUnmounted(() => clearInterval(timer));
defineExpose({ reload: () => loadMore(true) });

/* Une trame sans « proto » vient d'un firmware d'avant l'ecoute 433 : c'est du KeeLoq. Seul le KeeLoq se
   rejoue et se rattache a une telecommande apprise ou a un volet (un serial Somfy ou CAME n'en est pas un). */
const isKeeloq = (f: RfFrame): boolean => (f.proto ?? RX_DECODER.keeloq) === RX_DECODER.keeloq;
const protoLabel = (f: RfFrame): string => RX_DECODER_LABEL[f.proto ?? RX_DECODER.keeloq] ?? f.proto ?? '';
/* La bande de la radio qui a recu la trame, lue une fois dans /api/radios (la carte la declare). */
const bands = ref<string[]>([]);
const radioLabel = (f: RfFrame): string => {
  const band = bands.value[f.radio ?? 0];
  return band ? t('reçue par la radio {0} MHz', band) : t('reçue par la radio {0}', f.radio ?? 0);
};
const devices = () => state.status?.volets ?? [];
const deviceOf = (serial: string): string => devices().find(d => d.serials.includes(serial))?.id ?? '';
const nameOf = (serial: string): string => state.status?.remotes[serial] || deviceOf(serial);
const buttonNames = (): Record<MoveCommand, string> => ({ [COMMAND.up]: t('Haut'), [COMMAND.down]: t('Bas'), [COMMAND.stop]: t('Stop') });
function buttonLabel(serial: string, hex: string): string {
  const b = parseInt(hex, 16);
  for (const d of devices()) {
    if (!d.serials.includes(serial)) continue;
    for (const cmd of MOVE_COMMANDS) if (d.cmd[cmd]?.b === b) return buttonNames()[cmd];
  }
  return '';
}
const time = (seconds: number | undefined): string => new Date((seconds ?? 0) * 1000).toLocaleString(locale(), { day: '2-digit', month: '2-digit', hour: '2-digit', minute: '2-digit', second: '2-digit' });
async function replay(f: RfFrame): Promise<void> {
  const r = await api.replayFrame(f.serial, f.hop ?? '').catch(() => null);
  toast(r && r.ok ? t('Trame rejouée') : t('Échec du rejeu'));
}
const openDevice = (serial: string): void => navigate(`${TAB.remotes}/${SECTION.learn}/${EXISTING_DEVICE}/${encodeURIComponent(deviceOf(serial))}`);
const columns = computed<Column[]>(() => [
  { key: 't', label: t('Heure'), mono: true }, { key: 'proto', label: t('Protocole') }, { key: 'serial', label: t('Télécommande') }, { key: 'button', label: t('Bouton') },
  { key: 'hop', label: t('Hopping'), mono: true }, { key: 'rssi', label: 'RSSI', mono: true, right: true }, { key: 'replay', label: '' },
]);
</script>

<template>
  <OpTable :columns="columns" :rows="frames" :row-key="(f, i) => f.hop ?? i" height="380px" :empty="t('Aucune trame captée.')" @bottom="loadMore(false)">
    <template #cell-t="{ row }">{{ time(row.t) }}</template>
    <template #cell-proto="{ row }"><span :title="radioLabel(row)">{{ protoLabel(row) }}</span></template>
    <template #cell-serial="{ row }">
      <code v-if="!isKeeloq(row)" class="m" :title="radioLabel(row)">{{ row.serial }}</code>
      <button v-else-if="deviceOf(row.serial)" type="button" class="link" :title="t('{0} : paramétrer {1}', row.serial, deviceOf(row.serial))"
              @click="openDevice(row.serial)">{{ nameOf(row.serial) }}</button>
      <span v-else-if="nameOf(row.serial)" :title="row.serial">{{ nameOf(row.serial) }}</span>
      <code v-else class="m" :title="t('télécommande non nommée')">{{ row.serial }}</code></template>
    <template #cell-button="{ row }"><OpBadge :tone="isKeeloq(row) && buttonLabel(row.serial, row.button) ? TONE.accent : TONE.neutral">{{ (isKeeloq(row) && buttonLabel(row.serial, row.button)) || `0x${row.button}` }}</OpBadge></template>
    <template #cell-hop="{ row }">0x{{ row.hop }}</template>
    <template #cell-rssi="{ row }">{{ t('{0} dBm', row.rssi) }}</template>
    <template #cell-replay="{ row }"><button v-if="isKeeloq(row)" type="button" class="replay" :title="t('Rejouer cette trame')" :aria-label="t('Rejouer cette trame')" @click="replay(row)">▶</button></template>
  </OpTable>
  <p class="hint">{{ !total ? '' : frames.length < total ? t('{0} / {1} trames · descends pour charger la suite', frames.length, total) : t('{0} / {1} trames', total, total) }}</p>
</template>

<style scoped>
.m{font-family:var(--mono);font-size:.8rem;color:var(--muted)}
.replay{border:1px solid var(--border);background:var(--surface);color:var(--text);border-radius:7px;width:30px;height:26px;cursor:pointer;font-size:.7rem}
.replay:hover{border-color:var(--accent);color:var(--accent)}
.link{background:none;border:0;padding:0;color:var(--accent);font:inherit;cursor:pointer;text-decoration:underline}
</style>
