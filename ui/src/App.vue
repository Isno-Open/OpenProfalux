<script setup lang="ts">
import { computed, ref, onMounted, watch } from 'vue';
import { state, start, refresh, login } from './store';
import { usesMockData } from './api/index';
import { APP_ICON_SYMBOLS } from './icons';
import { route, navigate } from './router';
import { TABS, type Tab } from './nav';
import { SECTION, TAB, THEME, THEME_STORAGE_KEY, type SectionId, type Theme } from './domain';
import IconSprite from '#isno-ui/components/IconSprite.vue';
import OpTabs from '#isno-ui/components/OpTabs.vue';
import OpSubtabs from '#isno-ui/components/OpSubtabs.vue';
import OpToast from '#isno-ui/components/OpToast.vue';
import OpNotice from '#isno-ui/components/OpNotice.vue';
import OpLogin from '#isno-ui/components/OpLogin.vue';
import AppHeader from './components/domain/AppHeader.vue';
import AppLogo from './components/domain/AppLogo.vue';
import ShuttersView from './views/ShuttersView.vue';
import SchedulesView from './views/SchedulesView.vue';
import DevicesView from './views/DevicesView.vue';
import NetworkView from './views/NetworkView.vue';
import OtaView from './views/OtaView.vue';
import SystemView from './views/SystemView.vue';
import SupportView from './views/SupportView.vue';
import AboutView from './views/AboutView.vue';

const html = document.documentElement;
const theme = ref<Theme>(html.dataset.theme === THEME.light ? THEME.light : THEME.dark);

function remember(key: string, value: string): void { try { localStorage.setItem(key, value); } catch { /* navigation privee */ } }
function chooseTheme(t: Theme): void { theme.value = t; html.dataset.theme = t; remember(THEME_STORAGE_KEY, t); }

const tab = computed(() => TABS.find(t => t.id === route.tab));
const sections = computed(() => tab.value?.sections ?? []);
const visibleSections = computed(() => sections.value.filter(s => !s.hidden));
/* Un parcours d'ajout (learn, enrol...) allume le sous-onglet dont il part. */
const activeSection = computed<SectionId | null>(() => {
  const s = sections.value.find(x => x.id === route.section);
  return s?.parent ?? route.section;
});
/* Pastille sur l'onglet OTA quand une mise a jour attend. */
const tabs = computed<Tab[]>(() => TABS.map(t => (t.id === TAB.ota && state.updateAvailable ? { ...t, badge: 'Mise à jour disponible' } : t)));

/* Statut relu a chaque changement d'onglet ou de section, comme aujourd'hui (ex. RF debug). */
watch(() => `${route.tab}/${route.section}`, () => refresh());
const lastOkTime = computed(() => (state.statusOkAt ? new Date(state.statusOkAt).toLocaleTimeString('fr-FR') : ''));

/* Ou se lit le detail d'une radio absente (PARTNUM, VERSION, test d'emission). */
const RADIO_PATH = `${TAB.system}/${SECTION.radio}`;

/* Sur les fausses donnees, l'ecran de connexion dit quoi taper. */
const MOCK_LOGIN_NOTE = 'Fausses données : n\'importe quel mot de passe, sauf « faux ».';

onMounted(start);
</script>

<template>
  <IconSprite :symbols="APP_ICON_SYMBOLS" />
  <template v-if="state.ready">
  <OpLogin v-if="state.isProtected && !state.loggedIn" title="OpenProfalux" :login="login"
           :note="usesMockData ? MOCK_LOGIN_NOTE : ''">
    <template #logo><AppLogo /></template>
  </OpLogin>
  <div v-else class="page">
    <AppHeader :theme="theme" @toggle-theme="chooseTheme(theme === THEME.dark ? THEME.light : THEME.dark)" />
    <OpNotice v-if="state.status?.unsaved">Configuration non enregistrée : la mémoire du boîtier est pleine. Les derniers changements seront perdus au redémarrage. La place restante est dans Système, État.</OpNotice>
    <OpNotice v-if="state.offline">Boîtier injoignable : nouvelle tentative toutes les 3 s.<template v-if="lastOkTime"> Affiché : l'état de {{ lastOkTime }}.</template></OpNotice>
    <OpNotice v-for="r in state.missingRadios" :key="r.idx">
      Radio {{ r.band }} MHz non détectée : le module ne répond pas, vérifie son câblage. Rien ne peut être capté ni émis sur cette bande.
      <a :href="`#${RADIO_PATH}`" @click.prevent="navigate(RADIO_PATH)">Voir le diagnostic</a>
    </OpNotice>
    <OpTabs :tabs="tabs" :active="route.tab" @choose="id => navigate(id)" />
    <main class="content">
      <OpSubtabs v-if="visibleSections.length" :items="visibleSections" :active="activeSection" @choose="id => navigate(`${route.tab}/${id}`)" />
      <ShuttersView v-if="route.tab === TAB.control" />
      <SchedulesView v-else-if="route.tab === TAB.schedule" />
      <DevicesView v-else-if="route.tab === TAB.remotes" />
      <NetworkView v-else-if="route.tab === TAB.network" />
      <OtaView v-else-if="route.tab === TAB.ota" />
      <SystemView v-else-if="route.tab === TAB.system" />
      <SupportView v-else-if="route.tab === TAB.support" />
      <AboutView v-else />
    </main>
  </div>
  </template>
  <OpToast />
</template>

