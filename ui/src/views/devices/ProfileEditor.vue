<script setup lang="ts">
// L'editeur d'un profil de l'utilisateur (docs/PROFILES.md, section 5 ; issue #134, section 9). Un profil derive ne
// garde que ce qu'il change : un champ vide HERITE de la base (sa valeur s'affiche en grise), un champ rempli la
// REMPLACE. Deux modes : des champs, ou le JSON tel qu'il sera enregistre (pour le copier, le coller, l'importer).
// C'est le boitier qui decide : il controle le profil et dit pourquoi il le refuse.
import { computed, reactive, ref } from 'vue';
import OpCard from '../../components/base/OpCard.vue';
import OpField from '../../components/base/OpField.vue';
import OpSelect from '../../components/base/OpSelect.vue';
import OpSwitch from '../../components/base/OpSwitch.vue';
import OpButton from '../../components/base/OpButton.vue';
import OpStatline from '../../components/base/OpStatline.vue';
import OpSubtabs from '../../components/base/OpSubtabs.vue';
import api from '../../api/index';
import { state, reloadUserProfiles, toast } from '../../store';
import { frameBitsOf, profileById, txFields, types, typeView, mhz, type TxField } from '../../profiles';
import { resolveProfiles } from '../../lib/detection';
import { PROFILE_ID, TEST_STATUS, contributionText, contributionUrl, isProfileShape, baseValues, idFromName, toDraft, toProfile, type BaseValues, type Draft } from '../../lib/user-profile';
import { BUTTON, CONTRIB_DIR, MODULATION, MODULATIONS_WITH_DEVIATION, PROFILE_ACTION, PROJECT_BRANCH, PROJECT_REPO, TONE, TX_FIELD, type ProfileAction, type TxFieldName } from '../../domain';
import type { Modulation, Profile } from '../../api/catalog.generated';

const props = defineProps<{ action: ProfileAction; target: string }>();
const emit = defineEmits<{ done: [] }>();

const MODE = { fields: 'fields', json: 'json' } as const;
type Mode = (typeof MODE)[keyof typeof MODE];
const MODES: { id: Mode; label: string }[] = [{ id: MODE.fields, label: 'Champs' }, { id: MODE.json, label: 'JSON' }];

const importing = props.action === PROFILE_ACTION.import;
const saved: Profile | undefined = props.action === PROFILE_ACTION.edit ? state.userProfiles.find(p => p.id === props.target) : undefined;
const baseId = props.action === PROFILE_ACTION.derive ? props.target : saved?.inherits ?? '';
const baseProfile = resolveProfiles(state.profiles).find(p => p.id === baseId);
const base: BaseValues | null = baseProfile ? baseValues(baseProfile) : null;
const baseView = profileById(baseId);
const draft = reactive<Draft>(base ? toDraft(base, saved) : toDraft({ id: '', name: '', type: '', freq_khz: 0 }));
if (base && !saved) draft.name = '';
const idTouched = ref(!!saved);
const mode = ref<Mode>(importing ? MODE.json : MODE.fields);
const jsonText = ref('');
const refusal = ref('');
const busy = ref(false);

const title = importing ? 'Importer un profil' : saved ? `Modifier « ${saved.name} »` : `Dériver « ${base?.name ?? baseId} »`;
/* L'identifiant d'un profil neuf suit son nom, tant qu'on ne l'a pas ecrit soi-meme. */
function setName(name: string): void {
  draft.name = name;
  if (!idTouched.value) draft.id = idFromName(name);
}

/* Les champs du brouillon que remplissent les reglages d'emission, par genre de saisie : un nombre, oui / non, un choix. */
const DRAFT_NUMBER = { frequency: 'freq_khz', te: 'te_us' } as const satisfies Record<string, keyof Draft>;
const DRAFT_TOGGLE = { repeat: 'repeat_bit', rmt: 'rmt' } as const satisfies Record<string, keyof Draft>;
const DRAFT_CHOICE = { frameBits: 'frame_bits' } as const satisfies Record<string, keyof Draft>;
type DraftNumber = (typeof DRAFT_NUMBER)[keyof typeof DRAFT_NUMBER];
type DraftToggle = (typeof DRAFT_TOGGLE)[keyof typeof DRAFT_TOGGLE];
const isNumberField = (k: keyof Draft): k is DraftNumber => Object.values(DRAFT_NUMBER).some(x => x === k);
const isToggleField = (k: keyof Draft): k is DraftToggle => Object.values(DRAFT_TOGGLE).some(x => x === k);
/* Les reglages d'emission que la base declare (txFields), relies aux champs du brouillon. */
const TX_DRAFT = {
  [TX_FIELD.frequency]: DRAFT_NUMBER.frequency, [TX_FIELD.te]: DRAFT_NUMBER.te,
  [TX_FIELD.repeat]: DRAFT_TOGGLE.repeat, [TX_FIELD.rmt]: DRAFT_TOGGLE.rmt, [TX_FIELD.frameBits]: DRAFT_CHOICE.frameBits,
} as const satisfies Record<TxFieldName, keyof Draft>;
const fields = computed<TxField[]>(() => txFields(baseView));
const inputValue = (e: Event): string => (e.target instanceof HTMLInputElement || e.target instanceof HTMLTextAreaElement ? e.target.value : '');
function setNumber(f: TxField, e: Event): void {
  const text = inputValue(e).trim(), n = Number(text), key = TX_DRAFT[f.name];
  if (isNumberField(key)) draft[key] = text === '' || !Number.isFinite(n) ? undefined : n;
}
/* Oui / non / herite, pour un reglage booleen ; un choix parmi des valeurs, pour le format de trame. */
const INHERIT = '';
const YES = 'oui', NO = 'non';
const boolOptions = (f: TxField) => [{ value: INHERIT, label: `Hérité (${f.defaultValue ? 'oui' : 'non'})` }, { value: YES, label: 'Oui' }, { value: NO, label: 'Non' }];
const boolValue = (f: TxField): string => { const v = draft[TX_DRAFT[f.name]]; return v === undefined ? INHERIT : v ? YES : NO; };
function setBool(f: TxField, v: string | number): void {
  const key = TX_DRAFT[f.name];
  if (isToggleField(key)) draft[key] = v === INHERIT ? undefined : v === YES;
}
const choiceOptions = (f: TxField) => [{ value: INHERIT, label: `Hérité (${f.options?.find(o => o.value === f.defaultValue)?.label ?? f.defaultValue})` },
  ...(f.options ?? []).map(o => ({ value: o.value, label: o.label }))];
const frameModel = computed<string | number>({
  get: () => draft.frame_bits ?? INHERIT,
  set: v => { draft.frame_bits = frameBitsOf(v); },
});
const typeOptions = computed(() => [{ value: INHERIT, label: `Hérité (${typeView(base?.type ?? '').label})` },
  ...Object.keys(types()).map(k => ({ value: k, label: typeView(k).label }))]);
const typeModel = computed<string | number>({ get: () => draft.type ?? INHERIT, set: v => { draft.type = v === INHERIT ? undefined : String(v); } });
/* La modulation : seul un profil de copie la choisit (son protocole n'en impose pas). Une FSK declare sa deviation. */
const modulationOptions = computed(() => [{ value: INHERIT, label: `Héritée (${baseView?.modulation ?? ''})` },
  ...Object.values(MODULATION).map(m => ({ value: m, label: m }))]);
const isModulation = (v: string | number): v is Modulation => Object.values(MODULATION).some(m => m === v);
const modulationModel = computed<string | number>({
  get: () => draft.modulation ?? INHERIT,
  set: v => {
    draft.modulation = isModulation(v) ? v : undefined;
    if (!withDeviation.value) draft.deviation_khz = undefined;   /* l'OOK n'en a pas : le boitier la refuserait */
  },
});
const withDeviation = computed(() => MODULATIONS_WITH_DEVIATION.includes(draft.modulation ?? baseView?.modulation ?? MODULATION.ook));
function setDeviation(e: Event): void {
  const text = inputValue(e).trim(), n = Number(text);
  draft.deviation_khz = text === '' || !Number.isFinite(n) ? undefined : n;
}
const gesturesText = computed(() => (draft.gestures ?? []).join('\n'));
function setGestures(e: Event): void {
  const lines = inputValue(e).split('\n').map(l => l.trim()).filter(Boolean);
  const [first, ...rest] = lines;
  draft.gestures = first === undefined ? undefined : [first, ...rest];
}
const setText = (key: 'description' | 'brand' | 'before', e: Event): void => { const v = inputValue(e).trim(); draft[key] = v || undefined; };

/* Le profil tel qu'il partira : depuis les champs, ou depuis le JSON. */
function profileToSave(): Profile | string {
  if (mode.value === MODE.json) {
    try {
      const p: unknown = JSON.parse(jsonText.value);
      return isProfileShape(p) ? p : 'Le JSON doit être un seul profil, avec au moins id et name.';
    } catch { return 'JSON illisible.'; }
  }
  if (!base) return 'Base introuvable.';
  if (!draft.name.trim()) return 'Donne un nom au profil.';
  if (!PROFILE_ID.test(draft.id)) return 'Identifiant : minuscules, chiffres et tirets.';
  return toProfile(draft, base);
}
function chooseMode(m: Mode): void {
  if (m === mode.value) return;
  if (m === MODE.json) {
    const p = profileToSave();
    jsonText.value = typeof p === 'string' ? jsonText.value : JSON.stringify(p, null, 2);
  } else if (base) {
    let parsed: unknown = null;
    try { parsed = JSON.parse(jsonText.value); } catch { parsed = null; }
    if (isProfileShape(parsed)) Object.assign(draft, toDraft(base, parsed));
    else refusal.value = 'JSON illisible : les champs gardent leurs valeurs.';
  }
  mode.value = m;
}
async function save(): Promise<void> {
  refusal.value = '';
  const p = profileToSave();
  if (typeof p === 'string') { refusal.value = p; return; }
  busy.value = true;
  const r = await api.saveUserProfile(p).catch(() => null);
  busy.value = false;
  if (r?.ok) { await reloadUserProfiles(); toast(`Profil « ${p.name} » enregistré`); emit('done'); }
  else refusal.value = r?.err ? `Refusé par le boîtier : ${r.err}` : 'Le boîtier ne répond pas.';
}
async function copyJson(): Promise<void> {
  const p = profileToSave();
  const text = typeof p === 'string' ? jsonText.value : JSON.stringify(p, null, 2);
  try { await navigator.clipboard.writeText(text); toast('JSON copié'); } catch { chooseMode(MODE.json); toast('Copie refusée par le navigateur : sélectionne le JSON'); }
}
const usedBy = computed(() => (saved ? (state.status?.volets ?? []).filter(d => d.profile === saved.id).length : 0));
const placeholder = (v: unknown): string => (v === undefined ? '' : String(v));
/* Proposer au projet : le profil ENREGISTRE (celui que le boitier a accepte), montre tel qu'il partira. */
const proposing = ref(false);
const contribFile = (p: Profile): string => `${CONTRIB_DIR}/${p.id}.json`;
const CONTRIBUTION = { repo: PROJECT_REPO, branch: PROJECT_BRANCH, dir: CONTRIB_DIR };
</script>

<template>
  <OpCard :title="title" :sub="base ? `Dérivé de « ${base.name} » : un champ vide garde la valeur de la base.` : 'Colle un profil exporté : le boîtier le contrôle avant de l\'enregistrer.'">
    <div class="editor">
      <OpStatline v-if="!base && !importing" :tone="TONE.danger">Profil de base « {{ baseId }} » introuvable.</OpStatline>
      <OpStatline v-if="usedBy" :tone="TONE.warning">Utilisé par {{ usedBy }} appareil{{ usedBy > 1 ? 's' : '' }} : ils suivront ce que tu enregistres.</OpStatline>
      <OpSubtabs v-if="!importing" :items="MODES" :active="mode" @choose="chooseMode" />

      <template v-if="mode === MODE.fields && base">
        <div class="grid">
          <OpField label="Nom" control="up-name"><input id="up-name" class="op-input" :value="draft.name" :placeholder="base.name" @input="setName(inputValue($event))"></OpField>
          <OpField label="Identifiant" control="up-id" hint="Minuscules, chiffres et tirets ; il ne change plus une fois enregistré.">
            <input id="up-id" v-model="draft.id" class="op-input mono" :disabled="!!saved" @input="idTouched = true">
          </OpField>
          <OpField label="Marque" control="up-brand"><input id="up-brand" class="op-input" :value="draft.brand ?? ''" :placeholder="placeholder(base.brand)" @input="setText('brand', $event)"></OpField>
          <OpField label="Type d'appareil" control="up-type"><OpSelect id="up-type" v-model="typeModel" :options="typeOptions" /></OpField>
        </div>
        <OpField label="Description" control="up-desc"><input id="up-desc" class="op-input" :value="draft.description ?? ''" :placeholder="placeholder(base.description)" @input="setText('description', $event)"></OpField>

        <div class="grid">
          <OpField v-for="f in fields" :key="f.name" :label="f.label" :control="`up-${f.name}`" :hint="f.fixed ? 'Fixée par la norme du protocole.' : ''">
            <input v-if="f.name === TX_FIELD.frequency || f.name === TX_FIELD.te" :id="`up-${f.name}`" class="op-input mono" type="number"
                   :value="draft[TX_DRAFT[f.name]] ?? ''" :placeholder="f.name === TX_FIELD.frequency ? `${f.defaultValue} (${mhz(Number(f.defaultValue))})` : String(f.defaultValue)"
                   :disabled="f.fixed" @input="setNumber(f, $event)">
            <OpSelect v-else-if="f.name === TX_FIELD.frameBits" :id="`up-${f.name}`" v-model="frameModel" :options="choiceOptions(f)" />
            <OpSelect v-else :id="`up-${f.name}`" :model-value="boolValue(f)" :options="boolOptions(f)" @update:model-value="setBool(f, $event)" />
          </OpField>
        </div>

        <div v-if="baseView?.modulationFree" class="grid">
          <OpField label="Modulation" control="up-modulation" hint="Celle de ta télécommande : la capture et le rejeu se font dans celle-ci.">
            <OpSelect id="up-modulation" v-model="modulationModel" :options="modulationOptions" />
          </OpField>
          <OpField v-if="withDeviation" label="Déviation (kHz)" control="up-deviation" hint="L'écart de fréquence entre un 0 et un 1.">
            <input id="up-deviation" class="op-input mono" type="number" :value="draft.deviation_khz ?? ''" :placeholder="placeholder(baseView?.deviation_khz)" @input="setDeviation">
          </OpField>
        </div>

        <OpField label="Consigne avant d'émettre" control="up-before"><textarea id="up-before" class="op-input" rows="2" :value="draft.before ?? ''" :placeholder="placeholder(base.before)" @input="setText('before', $event)" /></OpField>
        <OpField label="Gestes, un par ligne" control="up-gestures"><textarea id="up-gestures" class="op-input" rows="3" :value="gesturesText" :placeholder="(base.gestures ?? []).join('\n')" @input="setGestures" /></OpField>
        <OpField label="Testé sur un vrai appareil" hint="Un profil créé ou modifié part « non testé » : passe-le à « testé » quand ton appareil répond.">
          <OpSwitch v-model="draft.tested" />
        </OpField>
      </template>

      <OpField v-else label="Le profil (JSON)" control="up-json" hint="Un profil dérivé : id, inherits, name, et seulement ce qu'il change.">
        <textarea id="up-json" v-model="jsonText" class="op-input mono" rows="14" spellcheck="false" />
      </OpField>

      <OpStatline v-if="refusal" :tone="TONE.danger">{{ refusal }}</OpStatline>
      <div v-if="saved" class="propose">
        <OpButton v-if="!proposing" @click="proposing = true">Ajouter à OpenProfalux</OpButton>
        <template v-else>
          <p class="hint">GitHub va ouvrir, depuis ton compte, une proposition (PR) qui ajoute ce fichier au projet. Les mainteneurs la relisent ;
            acceptée, ton profil arrive chez tout le monde à la mise à jour suivante. Voici exactement ce qui part : <b>{{ contribFile(saved) }}</b></p>
          <OpStatline v-if="saved.test?.status !== TEST_STATUS.tested" :tone="TONE.warning">Ce profil est « non testé » : il sera proposé comme tel. Teste-le sur ton appareil avant, si tu peux.</OpStatline>
          <pre class="json">{{ contributionText(saved) }}</pre>
          <div class="row end">
            <OpButton :variant="BUTTON.ghost" @click="proposing = false">Fermer</OpButton>
            <OpButton :variant="BUTTON.primary" :href="contributionUrl(saved, CONTRIBUTION)">Ouvrir la proposition sur GitHub</OpButton>
          </div>
        </template>
      </div>
      <div class="row end">
        <OpButton :variant="BUTTON.ghost" @click="emit('done')">Annuler</OpButton>
        <OpButton @click="copyJson">Copier le JSON</OpButton>
        <OpButton :variant="BUTTON.primary" :disabled="busy || (!base && !importing)" @click="save">Enregistrer</OpButton>
      </div>
    </div>
  </OpCard>
</template>

<style scoped>
.editor{display:grid;gap:14px}
.grid{display:grid;gap:14px}
@media (min-width:620px){.grid{grid-template-columns:1fr 1fr}}
.mono{font-family:var(--mono);font-variant-numeric:tabular-nums}
textarea.op-input{resize:vertical;min-height:2.5em}
.row.end{display:flex;flex-wrap:wrap;gap:8px;justify-content:flex-end}
.propose{display:grid;gap:10px;border-top:1px solid var(--border);padding-top:14px}
.hint{margin:0;font-size:.85rem;color:var(--muted)}
.json{margin:0;padding:10px 12px;max-height:16em;overflow:auto;font-family:var(--mono);font-size:.8rem;background:color-mix(in srgb,var(--muted) 10%,transparent);border-radius:var(--radius-sm)}
</style>
