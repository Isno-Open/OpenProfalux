<script setup lang="ts">
// Position d'un volet, comme le firmware la compte : en % de FERMETURE (0 = ouvert en haut, 100 = ferme en bas ;
// seul Home Assistant recoit l'inverse). La partie pleine de la jauge est la partie fermee. Un clic choisit une
// position (meme calcul que l'interface d'avant).
// En fenetre (option du navigateur), la partie pleine est le tablier qui descend sur la vitre : le haut est ouvert.
import { computed } from 'vue';
import { POSITION_LAYOUT, type PositionLayout } from '../../domain';
import { positionAt, stepped } from '../../lib/positionLayout';
import { t } from '../../i18n/index';
const props = withDefaults(defineProps<{ position?: number | null; disabled?: boolean; layout?: PositionLayout }>(),
  { position: null, layout: POSITION_LAYOUT.bar });
const emit = defineEmits<{ choose: [position: number] }>();
/* Valeur ARIA d'une jauge debout. Couchee, c'est celle d'un slider par defaut : rien a ecrire. */
const ORIENTATION = { vertical: 'vertical' } as const;
const vertical = computed(() => props.layout === POSITION_LAYOUT.window);
function onClick(e: MouseEvent): void {
  if (props.disabled || !(e.currentTarget instanceof HTMLElement)) return;
  const el = e.currentTarget, r = el.getBoundingClientRect();
  /* La fenetre a un cadre : la position se compte sur la vitre (clientTop, clientHeight), la ou le tablier est dessine. */
  const chosen = vertical.value ? positionAt(e.clientY - r.top - el.clientTop, el.clientHeight) : positionAt(e.clientX - r.left, r.width);
  if (chosen !== null) emit('choose', chosen);
}
function onKey(e: KeyboardEvent): void {
  if (props.disabled || props.position == null) return;
  const next = stepped(props.position, e.key, props.layout);
  if (next !== null) { e.preventDefault(); emit('choose', next); }
}
</script>

<template>
  <div class="position" :class="{ window: vertical }">
    <div class="gauge" role="slider" :aria-valuenow="position ?? undefined" aria-valuemin="0" aria-valuemax="100"
         :aria-orientation="vertical ? ORIENTATION.vertical : undefined"
         :aria-label="t('Fermeture en % (clic pour choisir)')" :tabindex="disabled ? -1 : 0" :class="{ disabled }"
         :style="{ '--p': position ?? 50 }" @click="onClick" @keydown="onKey"><span class="fill" /><span class="handle" /></div>
    <span class="label">{{ position == null ? t('Position inconnue') : position <= 1 ? t('Ouvert') : position >= 99 ? t('Fermé') : t('Fermé à {0} %', position) }}</span>
  </div>
</template>

<style scoped>
.position{display:grid;gap:6px}
.gauge{position:relative;height:10px;border-radius:999px;background:color-mix(in srgb,var(--muted) 18%,transparent);cursor:pointer}
.fill{position:absolute;inset:0;width:calc(var(--p)*1%);border-radius:999px;background:linear-gradient(90deg,color-mix(in srgb,var(--accent) 55%,transparent),var(--accent));transition:width .3s linear}
.handle{position:absolute;top:50%;left:calc(var(--p)*1%);width:18px;height:18px;border-radius:50%;background:#fff;box-shadow:0 2px 6px rgba(0,0,0,.35),0 0 0 3px var(--accent);transform:translate(-50%,-50%);transition:left .3s linear}
.label{font-size:.78rem;color:var(--muted);text-align:right;font-variant-numeric:tabular-nums}
.gauge.disabled{opacity:.45;cursor:not-allowed}

/* Fenetre : elle prend la hauteur du pave, l'etat est ecrit au-dessus ; le tablier descend sur la vitre, sa lame
   finale sert de poignee. */
.window{display:flex;flex-direction:column-reverse;align-items:center;gap:8px;width:92px}
.window .label{text-align:center;line-height:1.2}
.window .gauge{flex:1;width:76px;height:auto;min-height:110px;border-radius:8px;overflow:hidden;border:2px solid color-mix(in srgb,var(--muted) 45%,transparent);
  background:linear-gradient(160deg,color-mix(in srgb,var(--accent) 22%,transparent),color-mix(in srgb,var(--accent) 6%,transparent) 60%)}
.window .gauge::after{content:'';position:absolute;top:0;bottom:0;left:50%;width:2px;background:color-mix(in srgb,var(--muted) 45%,transparent);transform:translateX(-50%)}
.window .fill{z-index:1;width:auto;height:calc(var(--p)*1%);border-radius:0;transition:height .3s linear;
  background:repeating-linear-gradient(180deg,color-mix(in srgb,var(--text) 55%,var(--surface)) 0 7px,color-mix(in srgb,var(--text) 35%,var(--surface)) 7px 9px)}
.window .handle{z-index:2;top:max(0px,calc(var(--p)*1% - 7px));left:0;width:100%;height:7px;border-radius:2px;transform:none;background:var(--accent);box-shadow:0 1px 4px rgba(0,0,0,.35);transition:top .3s linear}
</style>
