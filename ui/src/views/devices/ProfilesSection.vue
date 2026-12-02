<script setup lang="ts">
// Appareils › Profils : les profils livres (on en derive) et ceux de l'utilisateur (on les modifie, on les supprime),
// docs/PROFILES.md, section 5. La suite de l'adresse choisit l'ecran : la liste, ou l'editeur (PROFILE_ACTION).
import { computed, ref } from 'vue';
import OpCard from '../../components/base/OpCard.vue';
import OpBadge from '../../components/base/OpBadge.vue';
import OpButton from '../../components/base/OpButton.vue';
import OpStatline from '../../components/base/OpStatline.vue';
import ProfileEditor from './ProfileEditor.vue';
import { route, navigate } from '../../router';
import api from '../../api/index';
import { state, reloadUserProfiles, toast } from '../../store';
import { profiles, typeView, mhz, type ProfileView } from '../../profiles';
import { BUTTON, PROFILE_ACTION, SECTION, TAB, TONE, type ProfileAction } from '../../domain';

const action = computed<ProfileAction | null>(() => Object.values(PROFILE_ACTION).find(a => a === route.rest[0]) ?? null);
const target = computed(() => decodeURIComponent(route.rest[1] ?? ''));
const base = (): string => `${TAB.remotes}/${SECTION.profiles}`;
const go = (a: ProfileAction, id = ''): void => navigate(`${base()}/${a}${id ? `/${encodeURIComponent(id)}` : ''}`);

const builtins = computed(() => profiles().filter(p => !p.user));
const mine = computed(() => profiles().filter(p => p.user));
/* Les appareils qui suivent un profil : le modifier les change tous (docs/PROFILES.md, section 6). */
const usedBy = (id: string): number => (state.status?.volets ?? []).filter(d => d.profile === id).length;
const summary = (p: ProfileView): string => [p.brand, typeView(p.type).label, mhz(p.freq_khz)].join(' · ');

const refusal = ref('');
async function remove(p: { id: string; name: string }): Promise<void> {
  refusal.value = '';
  const r = await api.deleteUserProfile(p.id).catch(() => null);
  if (r?.ok) { await reloadUserProfiles(); toast(`Profil « ${p.name} » supprimé`); }
  else refusal.value = r?.err ? `Suppression refusée : ${r.err}` : 'Suppression impossible : le boîtier ne répond pas';
}
</script>

<template>
  <!-- L'editeur lit le catalogue et les profils de l'utilisateur a son ouverture : il attend qu'ils soient lus (F5). -->
  <template v-if="action"><ProfileEditor v-if="state.profiles" :action="action" :target="target" @done="navigate(base())" /></template>
  <div v-else class="profiles">
    <OpCard title="Mes profils" sub="Un profil à toi dérive d'un profil existant et ne garde que ce qu'il change. Le modifier change tous les appareils qui le suivent.">
      <OpStatline v-if="refusal" :tone="TONE.danger">{{ refusal }}</OpStatline>
      <p v-if="!mine.length && !state.orphanProfiles.length" class="empty">Aucun profil à toi pour l'instant : dérive un des profils ci-dessous.</p>
      <ul class="list">
        <li v-for="p in mine" :key="p.id" class="item">
          <div class="text">
            <span class="top"><b>{{ p.name }}</b><OpBadge v-if="!p.tested" :tone="TONE.warning">non testé</OpBadge>
              <OpBadge v-if="usedBy(p.id)" :tone="TONE.neutral">{{ usedBy(p.id) }} appareil{{ usedBy(p.id) > 1 ? 's' : '' }}</OpBadge></span>
            <span class="sub">{{ summary(p) }}</span>
          </div>
          <div class="actions">
            <OpButton small @click="go(PROFILE_ACTION.edit, p.id)">Modifier</OpButton>
            <OpButton small @click="go(PROFILE_ACTION.derive, p.id)">Dériver</OpButton>
            <OpButton small :variant="BUTTON.danger" :disabled="usedBy(p.id) > 0" @click="remove(p)">Supprimer</OpButton>
          </div>
        </li>
        <!-- Sa base manque a ce firmware (une sauvegarde restauree) : le boitier l'a saute, il ne reste qu'a le supprimer. -->
        <li v-for="p in state.orphanProfiles" :key="p.id" class="item">
          <div class="text">
            <span class="top"><b>{{ p.name }}</b><OpBadge :tone="TONE.danger">base absente</OpBadge>
              <OpBadge v-if="usedBy(p.id)" :tone="TONE.neutral">{{ usedBy(p.id) }} appareil{{ usedBy(p.id) > 1 ? 's' : '' }}</OpBadge></span>
            <span class="sub">Dérive de « {{ p.inherits }} », que ce firmware ne connaît pas : le boîtier l'ignore.</span>
          </div>
          <div class="actions">
            <OpButton small :variant="BUTTON.danger" :disabled="usedBy(p.id) > 0" @click="remove(p)">Supprimer</OpButton>
          </div>
        </li>
      </ul>
      <div class="row end"><OpButton @click="go(PROFILE_ACTION.import)">Importer un profil (JSON)</OpButton></div>
    </OpCard>
    <OpCard title="Profils livrés" sub="Ils viennent avec le firmware et ne se modifient pas. Pour en changer un réglage, dérive-le.">
      <ul class="list">
        <li v-for="p in builtins" :key="p.id" class="item">
          <div class="text">
            <span class="top"><b>{{ p.name }}</b><OpBadge v-if="!p.tested" :tone="TONE.warning">non testé</OpBadge></span>
            <span class="sub">{{ summary(p) }}</span>
          </div>
          <div class="actions"><OpButton small @click="go(PROFILE_ACTION.derive, p.id)">Dériver</OpButton></div>
        </li>
      </ul>
    </OpCard>
  </div>
</template>

<style scoped>
.profiles{display:grid;gap:16px}
.list{list-style:none;margin:0;padding:0;display:grid;gap:8px}
.item{display:grid;gap:10px;padding:10px 12px;border:1px solid var(--border);border-radius:var(--radius-sm)}
.text{display:grid;gap:3px;min-width:0}
.top{display:flex;flex-wrap:wrap;gap:6px;align-items:center}
.sub{font-size:.82rem;color:var(--muted)}
.actions{display:flex;flex-wrap:wrap;gap:6px}
.empty{margin:0;color:var(--muted);font-size:.88rem}
.row.end{display:flex;justify-content:flex-end;margin-top:10px}
</style>
