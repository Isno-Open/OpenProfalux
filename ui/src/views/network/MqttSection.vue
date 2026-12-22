<script setup lang="ts">
// Reseau › MQTT : le pont vers Home Assistant. Broker (avec detection mDNS), identifiants, TLS. Les secrets
// enregistres ne sont jamais reaffiches : seule leur longueur l'est.
import { computed, reactive, ref } from 'vue';
import { useConfig } from '../../config';
import { state, toast } from '../../store';
import api from '../../api/index';
import { navigate } from '../../router';
import type { ConfigUpdate } from '../../api/types';
import { BUTTON, CERT_ERROR, SECTION, TAB, TONE } from '../../domain';
import { ICON } from '../../icons';
import OpCard from '#isno-ui/components/OpCard.vue';
import OpField from '#isno-ui/components/OpField.vue';
import OpSwitch from '#isno-ui/components/OpSwitch.vue';
import OpButton from '#isno-ui/components/OpButton.vue';
import OpStatline from '#isno-ui/components/OpStatline.vue';
import OpDetails from '#isno-ui/components/OpDetails.vue';
import { t } from '../../i18n/index';
import RichText from '../../components/RichText.vue';

const HTTP_BAD_REQUEST = 400;
const RELOAD_AFTER_REBOOT_MS = 8000;
/* Textes avec « // » : hors du gabarit, vue-tsc lit mal un « // » dans un attribut statique de composant. */
const brokerHint = (): string => t('mqtt://adresse, ou mqtts:// pour chiffrer (voir TLS).');
const tlsHint = (): string => t('Préfixe le broker par <code>mqtts://</code> pour chiffrer. Colle le certificat de l\'autorité du broker, obligatoire pour un broker auto-signé. Pour le TLS mutuel, ajoute le certificat et la clé du client. Un champ laissé vide ne change pas ce qui est enregistré.');
const TLS_TITLE = 'TLS (mqtts://)';
type CertKey = 'ca' | 'cert' | 'key';
const form = reactive({ uri: '', user: '', pass: '' });
const certs = reactive<Record<CertKey, string>>({ ca: '', cert: '', key: '' });
const erase = reactive<Record<CertKey, boolean>>({ ca: false, cert: false, key: false });
const discovery = ref('');
const { config, failed, load } = useConfig(c => { form.uri = c.mqtt_uri || ''; form.user = c.mqtt_user || ''; });

async function discover(): Promise<void> {
  discovery.value = t('Recherche sur le réseau…');
  const r = await api.discoverMqtt().catch(() => null);
  if (r?.uri) { form.uri = r.uri; discovery.value = t('Trouvé : {0}', r.uri); } else discovery.value = t('Aucun broker trouvé.');
}
const certFields = computed<{ key: CertKey; label: string; placeholder: string; eraseLabel: string }[]>(() => [
  { key: 'ca', label: t('Certificat de l\'autorité (CA) du broker'), placeholder: '-----BEGIN CERTIFICATE-----', eraseLabel: t('Effacer le certificat enregistré (revenir au bundle public)') },
  { key: 'cert', label: t('Certificat client (TLS mutuel)'), placeholder: '-----BEGIN CERTIFICATE-----', eraseLabel: t('Effacer le certificat client enregistré') },
  { key: 'key', label: t('Clé privée client'), placeholder: '-----BEGIN PRIVATE KEY-----', eraseLabel: t('Effacer la clé enregistrée') },
]);
/* Le boitier refuse ou perd des certificats (champ err de /api/config, mots CLOUD_WORD_* du firmware). */
const certErrors = (): Record<string, string> => ({
  [CERT_ERROR.noRoom]: t('MQTT non enregistré : certificat trop volumineux, ou mémoire de réglages pleine. L\'ancienne configuration MQTT est gardée.'),
  [CERT_ERROR.lost]: t('Mémoire de réglages pleine : les anciens certificats MQTT sont perdus. Faites de la place (un appareil inutile), puis recollez-les.'),
  [CERT_ERROR.noMemory]: t('MQTT non enregistré : le boîtier manque de mémoire en ce moment. L\'ancienne configuration MQTT est gardée, réessayez dans un instant.'),
});
const savedLength = (key: CertKey): number => config.value?.[`mqtt_${key}_len`] ?? 0;
async function save(): Promise<void> {
  const body: ConfigUpdate = { mqtt_uri: form.uri.trim(), mqtt_user: form.user.trim() };
  if (form.pass) body.mqtt_pass = form.pass;
  /* Certificats : rempli = remplace ; « effacer » = envoie "" (supprime cote firmware) ; sinon inchange. */
  for (const { key } of certFields.value) {
    if (erase[key]) body[`mqtt_${key}`] = '';
    else if (certs[key].trim()) body[`mqtt_${key}`] = certs[key].trim();
  }
  body.reboot = true;   // le pont MQTT repart sur les nouveaux reglages
  try {
    const r = await api.saveConfig(body);
    if (r?.ok === 0) { toast((r.err && certErrors()[r.err]) || t('Échec de l\'enregistrement MQTT ({0})', r.err || '?')); return; }
  } catch (e) {
    /* 400 = corps refuse (certificats trop volumineux) : ne pas dire « enregistre » sur un echec. */
    toast(e === HTTP_BAD_REQUEST ? t('Échec : requête invalide') : t('Échec de l\'enregistrement MQTT'));
    return;
  }
  form.pass = '';
  Object.assign(certs, { ca: '', cert: '', key: '' });
  Object.assign(erase, { ca: false, cert: false, key: false });
  toast(t('MQTT enregistré, redémarrage…'));
  setTimeout(async () => { config.value = await api.config().catch(() => config.value); }, RELOAD_AFTER_REBOOT_MS);
}
const connected = (): boolean => !!state.status?.mqtt;
</script>

<template>
  <OpCard title="MQTT" :sub="t('Le pont vers Home Assistant : le boîtier publie l\'état des volets et reçoit les commandes.')">
    <div class="form">
      <OpStatline :tone="connected() ? TONE.ok : TONE.danger"><b>{{ connected() ? t('Connecté') : t('Déconnecté') }}</b>
        <template v-if="connected() && config?.mqtt_uri"> · {{ config.mqtt_uri }}</template>
        <template v-else-if="!connected()"> · {{ config?.mqtt_uri ? config.mqtt_uri : t('aucun broker') }}</template></OpStatline>
      <OpField label="Broker" control="mqtt-uri" :hint="brokerHint()">
        <input id="mqtt-uri" v-model="form.uri" class="op-input mono" placeholder="mqtt://192.168.1.10" autocomplete="off">
        <div class="row"><OpButton small :variant="BUTTON.ghost" @click="discover">{{ t('Détecter le broker (mDNS)') }}</OpButton><span class="hint" role="status">{{ discovery }}</span></div>
      </OpField>
      <div class="grid two">
        <OpField :label="t('Utilisateur')" control="mqtt-user"><input id="mqtt-user" v-model="form.user" class="op-input" :placeholder="t('(facultatif)')" autocomplete="off"></OpField>
        <OpField :label="t('Mot de passe')" control="mqtt-pass">
          <input id="mqtt-pass" v-model="form.pass" class="op-input" type="password" autocomplete="new-password"
                 :placeholder="config?.mqtt_pass_len ? t('•••••••• ({0} caractères enregistrés, vide = inchangé)', config.mqtt_pass_len) : t('mot de passe du broker')">
        </OpField>
      </div>
      <OpDetails :title="TLS_TITLE" :icon="ICON.system">
        <p class="hint"><RichText :text="tlsHint()" /></p>
        <OpField v-for="c in certFields" :key="c.key" :label="c.label" :control="`mqtt-${c.key}`">
          <textarea :id="`mqtt-${c.key}`" v-model="certs[c.key]" class="op-input mono" rows="3" spellcheck="false"
                    :placeholder="savedLength(c.key) ? t('{0} octets enregistrés, vide = inchangé', savedLength(c.key)) : c.placeholder" />
          <OpSwitch v-if="savedLength(c.key)" v-model="erase[c.key]">{{ c.eraseLabel }}</OpSwitch>
        </OpField>
      </OpDetails>
      <p class="hint"><RichText :args="[config?.device || config?.mdns_default || 'OpenProfalux']"
        :text="t('Nom de l\'appareil dans Home Assistant : <b>{0}</b>, réglé dans <link>Système › Appareil</link>.')">
        <template #link="{ text }"><button type="button" class="back-link" @click="navigate(`${TAB.system}/${SECTION.device}`)">{{ text }}</button></template></RichText></p>
      <OpStatline v-if="failed" :tone="TONE.danger"><RichText :text="t('<b>Configuration non lue</b> : rien ne peut être enregistré pour l\'instant.')" />{{ ' ' }}
        <OpButton small @click="load">{{ t('Réessayer') }}</OpButton></OpStatline>
      <div class="row end"><OpButton :variant="BUTTON.primary" :disabled="!config" @click="save">{{ t('Enregistrer le MQTT') }}</OpButton></div>
    </div>
  </OpCard>
</template>

<style scoped>
.form{display:grid;gap:14px}
</style>
