<script setup lang="ts">
// Reseau › Cloud : le pilotage a distance par le cloud ISNO (app.isno.fr). Appairage par QR code (le boitier
// demande un code au portail, on confirme sur le telephone) ou par un code obtenu sur le compte ; puis Activer /
// Desactiver et Oublier. Le MQTT local n'est jamais touche : le cloud s'ajoute.
import { computed, onMounted, onUnmounted, ref } from 'vue';
import qrcode from 'qrcode-generator';
import { toast } from '../../store';
import api from '../../api/index';
import type { CloudStatus } from '../../api/types';
import { BUTTON, CLOUD_ALREADY_PAIRED, GRANT_STATE, PAIR_ERROR, TONE, type Tone } from '../../domain';
import { ICON } from '../../icons';
import OpCard from '#isno-ui/components/OpCard.vue';
import OpField from '#isno-ui/components/OpField.vue';
import OpButton from '#isno-ui/components/OpButton.vue';
import OpStatline from '#isno-ui/components/OpStatline.vue';
import OpDetails from '#isno-ui/components/OpDetails.vue';
import OpIcon from '#isno-ui/components/OpIcon.vue';
import { t } from '../../i18n/index';
import RichText from '../../components/RichText.vue';

const RELOAD_MS = 4000;     // appaire mais pas encore connecte : on relit l'etat tant que l'ecran est ouvert
const POLL_MS = 3000;       // suivi de la confirmation sur le telephone
const noRoomText = (): string => t('Mémoire de réglages pleine : les certificats du cloud n\'ont pas pu être enregistrés, rien n\'a changé. Supprimez un appareil inutile, puis recommencez.');
const qrStates = (): Record<string, string> => ({
  [GRANT_STATE.expired]: t('Code expiré : relancez l\'appairage.'),
  [GRANT_STATE.denied]: t('Refusé : ce boîtier appartient déjà à un autre compte.'),
  [GRANT_STATE.error]: t('Échec de l\'appairage.'),
  [GRANT_STATE.noRoom]: noRoomText(),
});
/* Ce que veut dire un refus du boitier, dit a l'utilisateur. */
const pairErrors = (): Record<string, string> => ({
  [PAIR_ERROR.noRoom]: noRoomText(),
  [PAIR_ERROR.lost]: t('Mémoire de réglages pleine : l\'ancien appairage est perdu. Libérez de la place, puis appairez de nouveau.'),
  [PAIR_ERROR.noMemory]: t('Le boîtier manque de mémoire en ce moment : rien n\'a changé. Réessayez dans un instant.'),
  [PAIR_ERROR.bundle]: t('Réponse du portail incomplète.'),
  [PAIR_ERROR.enroll]: t('Code refusé ou portail injoignable.'),
});
/* L'operation en cours, qui grise les boutons. */
const BUSY = { none: '', qr: 'qr', code: 'code', toggle: 'toggle' } as const;
type Busy = (typeof BUSY)[keyof typeof BUSY];

const cloud = ref<CloudStatus | null>(null);
const server = ref('');
const code = ref('');
const qr = ref<{ svg: string; host: string; code: string; state: string } | null>(null);
const busy = ref<Busy>(BUSY.none);
const confirmForget = ref(false);
let reloadTimer: ReturnType<typeof setTimeout> | undefined, pollTimer: ReturnType<typeof setTimeout> | undefined, mounted = true;

const statusLine = computed<{ tone: Tone; text: string }>(() => {
  const c = cloud.value;
  if (!c) return { tone: TONE.neutral, text: '…' };
  if (!c.paired) return { tone: TONE.neutral, text: t('Non appairé') };
  if (!c.enabled) return { tone: TONE.neutral, text: t('Appairé, cloud désactivé') };
  if (c.connected) return { tone: TONE.ok, text: t('Connecté au cloud ISNO') };
  return { tone: TONE.danger, text: t('Appairé, hors ligne') };
});

async function load(): Promise<void> {
  clearTimeout(reloadTimer);
  const c = await api.cloudStatus().catch(() => null);
  if (!c || !mounted) return;
  cloud.value = c;
  if (c.paired) { stopPolling(); qr.value = null; }
  if (c.paired && c.enabled && !c.connected) reloadTimer = setTimeout(() => { if (!document.hidden) load(); }, RELOAD_MS);
}
/* Un appairage par QR deja demande (avant un changement d'onglet ou un rechargement) : le boitier interroge le portail
   lui-meme et redonne le code et l'adresse tant qu'il attend ; l'ecran reprend le QR et le suivi. */
async function resumeGrant(): Promise<void> {
  const g = await api.cloudPollGrant().catch(() => null);
  if (!mounted || qr.value || cloud.value?.paired || g?.state !== GRANT_STATE.pending || !g.uri) return;
  showQr(g.uri, g.user_code ?? '');
  pollTimer = setTimeout(pollGrant, POLL_MS);
}
onMounted(async () => { await load(); if (cloud.value && !cloud.value.paired) resumeGrant(); });
onUnmounted(() => { mounted = false; clearTimeout(reloadTimer); stopPolling(); });

function stopPolling(): void { clearTimeout(pollTimer); pollTimer = undefined; }
async function pollGrant(): Promise<void> {
  const g = await api.cloudPollGrant().catch(() => null);
  if (!mounted) return;
  if (g?.state === GRANT_STATE.pending) { pollTimer = setTimeout(pollGrant, POLL_MS); return; }
  stopPolling();
  if (g?.state === GRANT_STATE.ready) { qr.value = null; toast(t('Appairé : {0}', g.device_id || '')); load(); return; }
  if (qr.value) qr.value.state = (g && qrStates()[g.state]) || t('Échec de l\'appairage.');
}

function showQr(uri: string, userCode: string): void {
  const q = qrcode(0, 'M');
  q.addData(uri);
  q.make();
  let host = uri;
  try { const u = new URL(uri); host = u.host + u.pathname; } catch { /* adresse brute */ }
  qr.value = { svg: q.createSvgTag({ cellSize: 5, margin: 4, scalable: true }), host, code: userCode, state: t('En attente de votre confirmation…') };
}
/* Appairage par QR code (« a la Netflix ») : le boitier demande un code au portail, on affiche le QR et le code
   court, puis on suit l'etat jusqu'a la confirmation sur le telephone. */
async function pairByQr(): Promise<void> {
  busy.value = BUSY.qr;
  stopPolling();
  try {
    const r = await api.cloudRequestGrant(server.value.trim());
    if (r?.err === CLOUD_ALREADY_PAIRED) { toast(t('Déjà appairé : « Oublier » d\'abord pour réappairer')); load(); return; }
    if (!r?.uri) { toast(t('Portail injoignable ({0})', r?.status || '?')); return; }
    showQr(r.uri, r.user_code ?? '');
    pollTimer = setTimeout(pollGrant, POLL_MS);
  } catch { toast(t('Échec de la demande')); }
  finally { busy.value = BUSY.none; }
}
async function pairByCode(): Promise<void> {
  if (!code.value.trim()) { toast(t('Entre le code d\'appairage')); return; }
  busy.value = BUSY.code;
  try {
    const r = await api.cloudPair(code.value.trim(), server.value.trim());
    if (r?.ok) { toast(t('Appairé : {0}', r.device_id || '')); code.value = ''; }
    else toast((r?.err && pairErrors()[r.err]) || t('Échec appairage ({0})', r?.err || '?'));
  } catch { toast(t('Échec appairage')); }
  finally { busy.value = BUSY.none; load(); }
}
async function toggle(): Promise<void> {
  busy.value = BUSY.toggle;
  await api.cloudToggle(!cloud.value?.enabled).catch(() => {});
  busy.value = BUSY.none;
  load();
}
async function forget(): Promise<void> {
  confirmForget.value = false;
  await api.cloudForget().then(() => toast(t('Cloud oublié')), () => {});
  load();
}
</script>

<template>
  <OpCard title="Cloud" :sub="t('Pilotage à distance via le cloud ISNO.')">
    <div class="cloud">
      <div class="state">
        <OpIcon :name="ICON.cloud" size="2.6em" />
        <div class="text">
          <OpStatline :tone="statusLine.tone"><b>{{ statusLine.text }}</b></OpStatline>
          <!-- Le nom vient du portail : affiche comme du texte, jamais comme du HTML. -->
          <div v-if="cloud?.paired" class="ident">
            <b v-if="cloud.name">{{ cloud.name }}</b>
            <small v-if="cloud.device_id">{{ t('identifiant cloud : {0}', cloud.device_id) }}</small>
          </div>
        </div>
      </div>

      <template v-if="cloud && !cloud.paired">
        <OpField :label="t('Serveur')" control="cloud-server">
          <input id="cloud-server" v-model="server" class="op-input" placeholder="https://app.isno.fr" autocomplete="off" spellcheck="false">
        </OpField>
        <div class="row end"><OpButton :variant="BUTTON.primary" :icon="ICON.cloud" :disabled="!!busy" @click="pairByQr">{{ busy === BUSY.qr ? t('Demande au portail…') : t('Appairer par QR code') }}</OpButton></div>
        <div v-if="qr" class="qr">
          <!-- QR engendre ici par qrcode-generator (MIT), a partir de l'adresse rendue par le portail. -->
          <div class="qr-code" :aria-label="t('QR code d\'appairage')" v-html="qr.svg" />
          <div class="instructions">
            <p><RichText :args="[qr.host, qr.code]"
              :text="t('Scannez ce QR code avec votre téléphone et confirmez depuis votre compte. Ou ouvrez <b>{0}</b> et saisissez le code <mono>{1}</mono>.')">
              <template #mono="{ text }"><b class="mono">{{ text }}</b></template></RichText></p>
            <p class="hint" role="status">{{ qr.state }}</p>
          </div>
        </div>
        <OpDetails :title="t('Ou avec un code obtenu sur votre compte')">
          <OpField :label="t('Code d\'appairage')" control="cloud-code">
            <input id="cloud-code" v-model="code" class="op-input mono" :placeholder="t('depuis votre compte sur app.isno.fr')" autocomplete="off" spellcheck="false">
          </OpField>
          <div class="row end"><OpButton :variant="BUTTON.ghost" :disabled="!!busy" @click="pairByCode">{{ busy === BUSY.code ? t('Appairage…') : t('Appairer') }}</OpButton></div>
        </OpDetails>
      </template>

      <template v-if="cloud?.paired">
        <div class="row end">
          <OpButton :variant="BUTTON.ghost" :disabled="!!busy" @click="toggle">{{ cloud.enabled ? t('Désactiver') : t('Activer') }}</OpButton>
          <OpButton :variant="BUTTON.ghost" @click="confirmForget = true">{{ t('Oublier') }}</OpButton>
        </div>
        <OpStatline v-if="confirmForget" :tone="TONE.warning">{{ t('Oublier le cloud sur ce boîtier ? Le compte garde l\'appareil, un nouvel appairage reste possible.') }}
          <OpButton small :variant="BUTTON.danger" @click="forget">{{ t('Oublier') }}</OpButton><OpButton small @click="confirmForget = false">{{ t('Annuler') }}</OpButton></OpStatline>
      </template>
    </div>
  </OpCard>
</template>

<style scoped>
.cloud{display:grid;gap:14px}
.state{display:flex;align-items:center;gap:14px}
.state .text{flex:1;display:grid;gap:6px;min-width:0}
.ident{display:flex;flex-direction:column;gap:2px;padding-left:2px}
.ident small{color:var(--muted);font-family:var(--mono);font-size:.74rem}
.qr{display:flex;flex-wrap:wrap;gap:14px;align-items:center}
/* Modules noirs sur fond blanc dans les deux themes : un QR en negatif ne se lit pas partout. */
.qr-code :deep(svg){display:block;width:220px;max-width:100%;height:auto;background:#fff;border-radius:8px}
.instructions{flex:1 1 220px;display:grid;gap:6px}
.instructions p{margin:0}
.mono{font-family:var(--mono)}
</style>
