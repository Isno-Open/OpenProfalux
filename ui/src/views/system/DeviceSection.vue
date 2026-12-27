<script setup lang="ts">
// Systeme › Appareil : affichage de la page (langue, curseur des volets horizontal ou vertical), nom, mot de passe de
// l'interface, options d'ecoute et de pilotage, puis les reglages de reception de chaque radio.
import { computed, onMounted, reactive, ref } from 'vue';
import { useConfig } from '../../config';
import { toast, sessionClosed, protectionRemoved } from '../../store';
import api from '../../api/index';
import type { RadioDetail } from '../../api/types';
import { BUTTON, IO_OFFSET_KHZ, LANG, POSITION_LAYOUT, TONE, isFlagOn, type Lang, type PositionLayout } from '../../domain';
import OpCard from '#isno-ui/components/OpCard.vue';
import OpField from '#isno-ui/components/OpField.vue';
import OpSelect, { type SelectOption } from '#isno-ui/components/OpSelect.vue';
import OpSwitch from '#isno-ui/components/OpSwitch.vue';
import OpButton from '#isno-ui/components/OpButton.vue';
import OpStatline from '#isno-ui/components/OpStatline.vue';
import RadioList from '../../components/domain/RadioList.vue';
import RadioCard from '../../components/domain/RadioCard.vue';
import { LANGS, i18n, setLang, t } from '../../i18n/index';
import RichText from '../../components/RichText.vue';
import { positionLayout, setPositionLayout } from '../../display';
import { POSITION_LAYOUTS } from '../../lib/positionLayout';

/* Chaque langue se nomme dans sa propre langue : on la reconnait sans lire les autres. */
const LANG_NAME: Record<Lang, string> = { [LANG.fr]: 'Français', [LANG.en]: 'English' };
const langOptions: SelectOption[] = LANGS.map(l => ({ value: l, label: LANG_NAME[l] }));
/* Le sens du curseur des volets, nomme dans la langue choisie : horizontal (la barre) ou vertical (la fenetre). */
const LAYOUT_NAME = computed<Record<PositionLayout, string>>(() => ({ [POSITION_LAYOUT.bar]: t('Horizontal (par défaut)'), [POSITION_LAYOUT.window]: t('Vertical') }));
const layoutOptions = computed<SelectOption[]>(() => POSITION_LAYOUTS.map(l => ({ value: l, label: LAYOUT_NAME.value[l] })));
function chooseLayout(value: string | number): void {
  const next = POSITION_LAYOUTS.find(l => l === value);
  if (next) setPositionLayout(next);
}
function chooseLang(value: string | number): void {
  const next = LANGS.find(l => l === value);
  if (next) setLang(next);
}

type OptionKey = 'log_frames' | 'mqtt_obey' | 'debug';
const SESSION_CLOSE_DELAY_MS = 1000;
const name = ref('');
const password = ref('');
const options = reactive<Record<OptionKey, boolean>>({ log_frames: true, mqtt_obey: true, debug: false });
const reboot = ref(false);
/* Correction de frequence io du quartz : null = firmware sans io (champ absent de /api/config), rien a afficher. */
const ioOffset = ref<number | null>(null);
const radios = ref<RadioDetail[]>([]);
const { config, failed, load } = useConfig(c => {
  name.value = c.device || '';
  /* Le firmware envoie 0 / 1 ; mqtt_obey absent (firmware d'avant) = oui. */
  Object.assign(options, {
    log_frames: isFlagOn(c.log_frames, false), mqtt_obey: isFlagOn(c.mqtt_obey, true), debug: isFlagOn(c.debug, false),
  });
  ioOffset.value = c.io_freq_offset_khz ?? null;
});
/* Les radios, lues a part : un echec de l'une des lectures ne bloque pas l'autre. */
async function loadRadios(): Promise<void> {
  const r = await api.radioDetails().catch(() => null);
  if (r) radios.value = r.radios ?? [];
}
onMounted(loadRadios);
function reload(): void { load(); loadRadios(); }
const optionRows = computed<{ key: OptionKey; label: string; help: string }[]>(() => [
  { key: 'log_frames', label: t('Écoute RF permanente'), help: t('Active les trames en direct, le suivi de position par la vraie télécommande et le dataset MQTT. Coupée : radio libre, moins de bruit.') },
  { key: 'mqtt_obey', label: t('Obéir aux ordres MQTT'), help: t('Cette carte émet-elle quand Home Assistant commande un volet ? À couper sur une carte secondaire qui partage les mêmes volets : une seule émet.') },
  { key: 'debug', label: t('Debug console'), help: t('Détaille chaque capture dans la console série. Pour diagnostiquer « ça ne capte pas ». À laisser coupé en usage normal.') },
]);
/* ui_pass n'est envoye que si le champ est rempli : un champ vide ne desactive rien (il est vide par defaut, le
   mot de passe n'etant jamais reaffiche). La desactivation passe par le bouton dedie. */
async function save(): Promise<void> {
  const newPassword = password.value !== '';
  const offset = ioOffset.value === null ? null : Math.round(Number(ioOffset.value));
  if (offset !== null && !(offset >= IO_OFFSET_KHZ.min && offset <= IO_OFFSET_KHZ.max)) {
    toast(t('Correction io : un entier de {0} à {1} kHz', IO_OFFSET_KHZ.min, IO_OFFSET_KHZ.max));
    return;
  }
  try {
    await api.saveConfig({ device: name.value.trim(), ...options, ...(offset !== null ? { io_freq_offset_khz: offset } : {}),
      ...(newPassword ? { ui_pass: password.value } : {}), reboot: reboot.value });
  } catch { toast(t('Échec de l\'enregistrement')); return; }
  password.value = '';
  if (newPassword) {
    /* Le firmware ferme toutes les sessions quand le mot de passe change : on se reconnecte. */
    toast(t('Mot de passe enregistré, reconnexion…'));
    setTimeout(sessionClosed, SESSION_CLOSE_DELAY_MS);
    return;
  }
  toast(reboot.value ? t('Enregistré, redémarrage…') : t('Enregistré'));
  reload();
}
const confirmRemove = ref(false);
async function removeProtection(): Promise<void> {
  confirmRemove.value = false;
  await api.saveConfig({ ui_pass: '' }).catch(() => {});
  toast(t('Protection retirée : interface ouverte'));
  protectionRemoved();
  reload();
}
</script>

<template>
  <div class="grid">
    <OpCard :title="t('Affichage')">
      <div class="form">
        <OpField :label="t('Langue de l\'interface')" control="lang-select" :hint="t('Gardée dans ce navigateur.')">
          <OpSelect id="lang-select" :model-value="i18n.lang" :options="langOptions" @update:model-value="chooseLang" />
        </OpField>
        <OpField :label="t('Curseur des volets')" control="layout-select">
          <OpSelect id="layout-select" :model-value="positionLayout" :options="layoutOptions" @update:model-value="chooseLayout" />
          <!-- une ligne par choix, son nom en gras (espace insecable avant les deux-points, qui ne commencent jamais une
               ligne), puis ou le choix est garde : chaque navigateur a le sien, le telephone peut rester a l'horizontale -->
          <template #hint>
            <span class="hint-line"><RichText :text="t('<b>Horizontal</b>\u00a0: une jauge sous les boutons.')" /></span>
            <span class="hint-line"><RichText :text="t('<b>Vertical</b>\u00a0: le volet dessiné à côté des boutons.')" /></span>
            <span class="hint-line">{{ t('Gardé dans ce navigateur.') }}</span>
          </template>
        </OpField>
      </div>
    </OpCard>

    <OpCard :title="t('Appareil')">
      <div class="form">
      <OpStatline v-if="failed" :tone="TONE.danger"><RichText :text="t('<b>Configuration non lue</b> : rien ne peut être enregistré pour l\'instant.')" />{{ ' ' }}
        <OpButton small @click="load">{{ t('Réessayer') }}</OpButton></OpStatline>
        <OpField :label="t('Nom de l\'appareil')" control="sys-name" :hint="t('Son nom dans Home Assistant et son adresse sur le réseau (.local).')">
          <input id="sys-name" v-model="name" class="op-input" :placeholder="config?.mdns_default || 'openprofalux'">
        </OpField>
        <OpField :label="t('Mot de passe de l\'interface')" control="sys-pass"
                 :hint="t('Protège cette interface et l\'API contre les autres appareils du réseau, dont l\'envoi de firmware. Sans effet sur Home Assistant, qui passe par MQTT.')">
          <!-- Protege ou ouvert : un seul des deux etats s'affiche. -->
          <template v-if="config?.ui_auth">
            <OpStatline :tone="TONE.ok"><RichText :text="t('<b>Protection active.</b> Le mot de passe enregistré n\'est jamais réaffiché : saisis-en un nouveau pour le remplacer.')" />{{ ' ' }}
              <OpButton small :variant="BUTTON.ghost" @click="confirmRemove = true">{{ t('Retirer la protection') }}</OpButton></OpStatline>
            <OpStatline v-if="confirmRemove" :tone="TONE.warning">{{ t('Retirer le mot de passe ? L\'interface et l\'API redeviendront accessibles à tout appareil du réseau, y compris pour envoyer un firmware.') }}
              <OpButton small :variant="BUTTON.danger" @click="removeProtection">{{ t('Retirer') }}</OpButton><OpButton small @click="confirmRemove = false">{{ t('Annuler') }}</OpButton></OpStatline>
          </template>
          <OpStatline v-else-if="config" :tone="TONE.warning"><RichText :text="t('<b>Interface ouverte</b> : tout appareil du réseau peut piloter les volets et envoyer un firmware.')" /></OpStatline>
          <input id="sys-pass" v-model="password" class="op-input" type="password" autocomplete="new-password"
                 :placeholder="config?.ui_auth ? t('nouveau mot de passe (vide = inchangé)') : t('choisir un mot de passe')">
        </OpField>
        <div v-for="o in optionRows" :key="o.key" class="option">
          <OpSwitch v-model="options[o.key]">{{ o.label }}</OpSwitch>
          <p class="hint">{{ o.help }}</p>
        </div>
        <OpField v-if="ioOffset !== null" :label="t('Correction de fréquence io (kHz)')" control="sys-io-offset"
                 :hint="t('Correction du quartz, pour l\'io seulement. 0 par défaut ; mets l\'écart mesuré sur cette carte (le même que celui de la porteuse Profalux trouvée par le balayage).')">
          <input id="sys-io-offset" v-model.number="ioOffset" class="op-input mono" type="number" :min="IO_OFFSET_KHZ.min" :max="IO_OFFSET_KHZ.max" step="1">
        </OpField>
        <div class="row end">
          <OpSwitch v-model="reboot">{{ t('Redémarrer après') }}</OpSwitch>
          <OpButton :variant="BUTTON.primary" :disabled="!config" @click="save">{{ t('Enregistrer') }}</OpButton>
        </div>
      </div>
    </OpCard>

    <OpCard :title="t('Radios')" :sub="t('La réception de chaque puce. L\'émission, elle, se règle par appareil (Appareils › Mes appareils).')">
      <div class="form">
        <!-- Une carte a une seule radio : rien a repartir, la liste ne sert pas (comme aujourd'hui). -->
        <RadioList v-if="radios.length > 1" :radios="radios" />
        <div class="grid two">
          <RadioCard v-for="r in radios" :key="r.idx" :radio="r" :several="radios.length > 1" @saved="reload" />
        </div>
      </div>
    </OpCard>
  </div>
</template>

<style scoped>
.form{display:grid;gap:14px}
.hint-line{display:block}
.option{display:grid;gap:4px}
.option .hint{padding-left:48px}
</style>
