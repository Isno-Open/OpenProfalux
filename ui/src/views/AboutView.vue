<script setup lang="ts">
// A propos : le projet, ses liens, la version, et les licences de l'interface.
import { computed, onMounted, ref } from 'vue';
import api from '../api/index';
import OpCard from '#isno-ui/components/OpCard.vue';
import AppLogo from '../components/domain/AppLogo.vue';
import { t } from '../i18n/index';
import RichText from '../components/RichText.vue';
const version = ref('');
onMounted(async () => { const s = await api.otaStatus().catch(() => null); version.value = s ? s.version : ''; });
const links = computed(() => [
  { href: 'https://www.isno.fr/projets/openprofalux', text: t('Projet et guide sur isno.fr') },
  { href: 'https://www.isno.fr/boutique/isno-super', text: t('Carte ISNO Super, toute faite et sans câblage (en précommande)') },
  { href: 'https://github.com/Isno-Open/OpenProfalux', text: t('Code source sur GitHub') },
  { href: 'https://github.com/Isno-Open/OpenProfalux/releases', text: t('Dernières versions') },
]);
</script>

<template>
  <OpCard>
    <div class="about">
      <div class="head">
        <AppLogo class="logo" />
        <div><h2>OpenProfalux</h2><p class="hint">Firmware v{{ version || '…' }}</p></div>
      </div>
      <p>{{ t('Pilotage local des volets Profalux (868 MHz), des portails CAME et des moteurs Somfy RTS (433 MHz), sans clé constructeur.') }}</p>
      <ul class="links">
        <li v-for="l in links" :key="l.href"><a :href="l.href" target="_blank" rel="noopener">{{ l.text }}<span aria-hidden="true">↗</span></a></li>
      </ul>
      <!-- Deux lignes : le copyright, puis les credits (projet, interface), chacun avec le lien de son compte GitHub. -->
      <p class="hint">© 2026 <a href="https://www.isno.fr" target="_blank" rel="noopener">isno.fr</a><br>
        <RichText :text="t('Projet open source : Olivier (<shad>Shad107</shad>) · Interface web : <akkeoss>Akkeoss</akkeoss>, construite avec Vue (licence MIT)')">
          <template #shad="{ text }"><a href="https://github.com/Shad107" target="_blank" rel="noopener">{{ text }}</a></template>
          <template #akkeoss="{ text }"><a href="https://github.com/Akkeoss" target="_blank" rel="noopener">{{ text }}</a></template>
        </RichText></p>
    </div>
  </OpCard>
</template>

<style scoped>
.about{display:grid;gap:14px}
.head{display:flex;align-items:center;gap:14px}
.logo{width:52px;height:52px}
p{margin:0}
.links{list-style:none;margin:0;padding:0;display:grid;gap:8px}
.links a{display:flex;justify-content:space-between;align-items:center;gap:10px;padding:11px 14px;border:1px solid var(--border);border-radius:var(--radius-sm);background:var(--surface-2);color:var(--text);text-decoration:none;font-weight:550}
.links a:hover{border-color:var(--accent);color:var(--accent)}
</style>
