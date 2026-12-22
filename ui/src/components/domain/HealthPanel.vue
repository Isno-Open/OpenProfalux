<script setup lang="ts">
// L'etat du boitier (/api/health + statut) : allume depuis, dernier redemarrage, memoire, reglages (NVS),
// stockage, Wi-Fi, MQTT, firmware. Une valeur inquietante passe en orange.
import { computed } from 'vue';
import { state } from '../../store';
import type { Health } from '../../api/types';
import SignalBars from '#isno-ui/components/SignalBars.vue';
import { t } from '../../i18n/index';
import RichText from '../../components/RichText.vue';
const props = withDefaults(defineProps<{ health?: Health | null }>(), { health: null });

/* Dans l'ordre d'esp_reset_reason_t. */
const resetReasons = (): string[] => [t('inconnue'), t('mise sous tension'), t('bouton reset'), t('redémarrage logiciel (mise à jour, réglages, retour du Wi-Fi…)'), t('plantage'), t('chien de garde (blocage)'), t('chien de garde (blocage)'), t('chien de garde (blocage)'),
  t('réveil de veille'), t('alimentation trop faible'), 'SDIO', t('console USB'), t('console USB'), 'eFuse', t('coupure brève de l\'alimentation'), t('plantage')];
const BAD_RESETS = [4, 5, 6, 7, 9, 14, 15];
const LOW_HEAP_BYTES = 20480;
const nvsNamespaces = (): Record<string, string> => ({ shutters: t('volets'), cfg: t('réglages'), pfx_enrol: t('enrôlement'), 'nvs.net80211': t('pile Wi-Fi'), phy: t('calibration radio') });
const kb = (bytes: number): string => t('{0} Ko', Math.round(bytes / 1024));
const duration = (s: number): string => {
  const d = Math.floor(s / 86400), h = Math.floor((s % 86400) / 3600), m = Math.floor((s % 3600) / 60);
  return d ? t('{0} j {1} h', d, h) : h ? t('{0} h {1} min', h, m) : t('{0} min', m);
};
interface Line { key: string; value: string; warning?: boolean; gauge?: number; rssi?: number; backtrace?: string }
const lines = computed<Line[]>(() => {
  const h = props.health, s = state.status;
  if (!h) return [];
  const usable = h.nvs_total - (h.nvs_free - h.nvs_avail);
  const pct = usable > 0 ? Math.round(100 * (1 - h.nvs_avail / usable)) : 0;
  const more = h.volets && h.volet_entries ? Math.floor((h.nvs_avail * h.volets) / h.volet_entries) : null;
  const namespaces = Object.entries(h.nvs_ns ?? {}).sort((a, b) => b[1] - a[1]).map(([k, v]) => `${nvsNamespaces()[k] ?? k} ${v}`).join(' · ');
  /* Place restante, en volets : seulement si le firmware la donne. */
  const room = more == null ? '' : more > 1 ? t('environ {0} volets de plus', more) : t('environ {0} volet de plus', more);
  const nvsUse = [t('{0} % utilisés', pct), room].filter(Boolean).join(' · ');
  const result: Line[] = [
    { key: t('Allumé depuis'), value: s?.uptime != null ? duration(s.uptime) : '…' },
    { key: t('Dernier redémarrage'), value: resetReasons()[h.reset] ?? `code ${h.reset}`, warning: BAD_RESETS.includes(h.reset) },
    { key: t('Mémoire'), value: t('{0} libres · au plus bas {1} · plus gros bloc {2}', kb(h.heap), kb(h.heap_min), kb(h.heap_blk)), warning: h.heap_min < LOW_HEAP_BYTES },
    { key: t('Réglages (NVS)'), value: nvsUse, gauge: pct, warning: more != null && more < 2 },
    { key: t('NVS par usage'), value: t('{0} (entrées, sur {1} utilisables)', namespaces, usable) },
    { key: t('Stockage'), value: t('{0} sur {1}', kb(h.spiffs_used), kb(h.spiffs_total)), gauge: Math.round((100 * h.spiffs_used) / h.spiffs_total) },
    { key: 'Wi-Fi', value: s?.wifi ? [t('« {0} »', s.wifi.ssid), s.wifi.ip].join(' · ') : t('non connecté'), rssi: s?.wifi?.rssi },
    { key: 'MQTT', value: s?.mqtt ? t('connecté') : t('déconnecté'), warning: !s?.mqtt },
    { key: 'Firmware', value: `v${h.version} · partition ${h.part}` },
  ];
  if (h.net_reboots) result.push({ key: t('Garde-fou réseau'), value: h.net_reboots > 1 ? t('{0} redémarrages (passerelle muette)', h.net_reboots) : t('{0} redémarrage (passerelle muette)', h.net_reboots), warning: true });
  if (h.crash) result.push({ key: t('Dernier plantage'), value: t('adresse {0} · cause {1}', h.crash.pc, h.crash.cause), warning: true, backtrace: h.crash.bt });
  return result;
});
</script>

<template>
  <dl class="health">
    <template v-for="l in lines" :key="l.key">
      <dt>{{ l.key }}</dt>
      <dd :class="{ warning: l.warning }">
        <span>{{ l.value }}</span>
        <SignalBars v-if="l.rssi" :rssi="l.rssi" />
        <span v-if="l.gauge != null" class="gauge" :aria-label="`${l.gauge} %`"><i :style="{ width: `${l.gauge}%` }" /></span>
        <span v-if="l.backtrace" class="backtrace">{{ t('pile d\'appels :') }} <code>{{ l.backtrace }}</code><br>
          <RichText :text="t('À traduire avec le .elf de cette version : <cmd>xtensa-esp32-elf-addr2line -pfC -e openprofalux.elf</cmd> suivi des adresses.')">
            <template #cmd="{ text }"><code>{{ text }}</code></template></RichText></span>
      </dd>
    </template>
    <template v-if="!lines.length"><dt>{{ t('Chargement…') }}</dt><dd /></template>
  </dl>
</template>

<style scoped>
.health{display:grid;grid-template-columns:minmax(150px,auto) 1fr;margin:0;border:1px solid var(--border);border-radius:var(--radius-sm);overflow:hidden}
dt,dd{margin:0;padding:10px 12px;border-bottom:1px solid var(--border)}
dt{font-size:.82rem;color:var(--muted);font-weight:600;background:var(--surface-2)}
dd{display:flex;flex-wrap:wrap;align-items:center;gap:6px 12px;font-size:.88rem}
dt:nth-last-of-type(1),dd:last-child{border-bottom:0}
dd.warning{color:var(--warn)}
.gauge{flex:1 1 100%;max-width:280px;height:5px;border-radius:999px;background:var(--surface-2);border:1px solid var(--border);overflow:hidden}
.gauge i{display:block;height:100%;background:var(--accent)}
.backtrace{flex:1 1 100%;font-size:.78rem;color:var(--muted);overflow-wrap:anywhere}
.backtrace code{font-family:var(--mono);color:var(--text)}
@media (max-width:520px){.health{grid-template-columns:1fr}dt{border-bottom:0;padding-bottom:2px}}
</style>
