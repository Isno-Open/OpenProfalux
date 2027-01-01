<script lang="ts">
// Creer un volet Bubendorff (868,95 MHz) et l'enroler : le boitier devient un emetteur supplementaire. Les gestes cote
// volet viennent des notices Bubendorff ; docs/BUBENDORFF.md dit ce qui reste a verifier sur un vrai volet.
import { ref } from 'vue';
import type { Tone } from '../../domain';

/* Comme pour Somfy : le volet en cours vit hors de l'ecran, pour etre retrouve apres un changement d'onglet. */
const name = ref('');
const created = ref('');          // id du volet cree
const message = ref<{ tone: Tone; text: string } | null>(null);
const presented = ref(false);     // le premier appui est parti
const tested = ref(false);        // le volet a repondu, d'apres l'utilisateur
function startOver(): void {
  name.value = ''; created.value = ''; message.value = null; presented.value = false; tested.value = false;
}
</script>

<script setup lang="ts">
import { computed } from 'vue';
import { navigate } from '../../router';
import { state, sendCommand, refresh, typeOf, withRadio } from '../../store';
import { hasComma, nameMax, nameTooLong, nameTooLongText } from '../../profiles';
import api from '../../api/index';
import { BUTTON, COMMAND, DEVICE_TYPE, DEVICE_TYPE_CODE, FAILURE, SECTION, TAB, TONE, type Command } from '../../domain';
import { ICON } from '../../icons';
import OpCard from '#isno-ui/components/OpCard.vue';
import OpField from '#isno-ui/components/OpField.vue';
import OpButton from '#isno-ui/components/OpButton.vue';
import OpStatline from '#isno-ui/components/OpStatline.vue';
import OpSteps from '#isno-ui/components/OpSteps.vue';
import ShutterControl from '../../components/domain/ShutterControl.vue';
import { firmwareText, t } from '../../i18n/index';
import RichText from '../../components/RichText.vue';

/* Le volet en cours a ete supprime entre-temps (Appareils) : plus rien a enroler. */
if (created.value && state.status && !state.status.volets.some(d => d.id === created.value)) startOver();
const step = computed(() => (!created.value ? 0 : !tested.value ? 1 : 2));
const dpad = computed(() => typeOf({ type: DEVICE_TYPE_CODE.shutter }).dpad ?? {});
const sending = computed<Command | ''>(() => (state.sending && state.sending.id === created.value ? state.sending.cmd : ''));

async function create(): Promise<void> {
  const n = name.value.trim();
  if (!n || hasComma(n)) { message.value = { tone: TONE.danger, text: t('Donne un nom au volet, sans virgule.') }; return; }
  if (nameTooLong(n)) { message.value = { tone: TONE.danger, text: nameTooLongText() }; return; }
  try {
    await api.bubendorffCreate(n);
    created.value = n;
    message.value = { tone: TONE.ok, text: t('Volet « {0} » créé. Enrôle maintenant le boîtier.', n) };
    refresh();
  } catch (e) {
    message.value = { tone: TONE.danger, text: typeof e === 'string' ? t('Refusé : {0}', firmwareText(e)) : t('Échec de la création.') };
  }
}
/* Un clic, un appui : jamais de repetition automatique. Un emetteur deja connu que l'on presente de nouveau est
   SUPPRIME par le volet. */
async function press(cmd: Command): Promise<void> {
  try {
    const r = await withRadio(() => api.sendShutter({ id: created.value, cmd }));
    if (!r.ok) { message.value = { tone: TONE.danger, text: t('Rien n\'est parti : réessaie dans un instant.') }; return; }
    presented.value = true;
    message.value = { tone: TONE.ok, text: t('Appui émis. Regarde le volet.') };
  } catch (e) {
    if (e === FAILURE.busy) return;
    presented.value = true;
    message.value = { tone: TONE.warning, text: t('Réponse perdue : l\'appui est peut-être parti. Regarde le volet avant de recliquer.') };
  }
}
</script>

<template>
  <OpCard :title="t('Créer un volet Bubendorff')" :sub="t('Volet radio Bubendorff, 868,95 MHz. Le boîtier devient un émetteur supplémentaire, la télécommande principale continue de marcher.')">
    <template #before><button type="button" class="back-link" @click="navigate(`${TAB.remotes}/${SECTION.add}/${DEVICE_TYPE.shutter}`)">{{ t('‹ Ajouter un appareil') }}</button></template>
    <div class="flow">
      <OpStatline :tone="TONE.warning">{{ t('En test : personne n\'a encore piloté un volet avec cette méthode. Garde ta télécommande principale à portée de main.') }}</OpStatline>
      <OpSteps :steps="[t('Créer'), t('Enrôler'), t('Tester')]" :current="step" />
      <OpField :label="t('Nom du volet')" control="bubendorff-name">
        <input id="bubendorff-name" v-model="name" class="op-input" :placeholder="t('ex : Volet salon')" :maxlength="nameMax()" :disabled="!!created">
      </OpField>
      <div class="row">
        <OpButton :variant="BUTTON.primary" :disabled="!!created" @click="create">{{ t('Créer le volet') }}</OpButton>
        <OpButton v-if="created" :variant="BUTTON.ghost" @click="startOver">{{ t('Créer un autre volet') }}</OpButton>
      </div>
      <OpStatline v-if="message" :tone="message.tone">{{ message.text }}</OpStatline>

      <section v-if="created" class="step">
        <h3 class="section-title">{{ t('Enrôler le boîtier') }}</h3>
        <ol class="hint gestures">
          <li>{{ t('Au disjoncteur, coupe le courant du volet pendant 7 secondes, puis remets-le. Tu as alors 40 minutes. Pour un volet solaire, pas de coupure.') }}</li>
          <li>{{ t('Sur la télécommande principale (celle qui porte un numéro de série) : tiens les trois touches ensemble plus de 4 secondes, le volet répond. Puis tiens montée plus d\'une seconde, il répond encore. Certains modèles demandent un autre geste : suis ta notice.') }}</li>
          <li>{{ t('Clique Premier appui et attends quelques secondes. Si le volet n\'a pas bougé, clique Second appui.') }}</li>
          <li>{{ t('Va-et-vient court : le boîtier est ajouté, ne clique plus. Va-et-vient long : il vient d\'être supprimé, refais Premier appui.') }}</li>
          <li>{{ t('Sur la télécommande principale, un appui court sur descente pour valider. Le volet fait un va-et-vient par émetteur en mémoire.') }}</li>
        </ol>
        <div class="row">
          <OpButton :variant="presented ? BUTTON.normal : BUTTON.primary" :icon="ICON.remote" :disabled="state.radioBusy" @click="press(COMMAND.prog)">{{ t('Premier appui') }}</OpButton>
          <OpButton :icon="ICON.remote" :disabled="state.radioBusy || !presented" @click="press(COMMAND.up)">{{ t('Second appui') }}</OpButton>
          <OpButton v-if="presented" :variant="BUTTON.ghost" @click="tested = true">{{ t('Le volet a répondu, tester') }}</OpButton>
        </div>
      </section>
      <section v-if="tested" class="step">
        <h3 class="section-title">{{ t('Tester') }}</h3>
        <ShutterControl class="test-pad" :labels="dpad" :sending="sending" :disabled="state.radioBusy" @command="cmd => sendCommand({ id: created, cmd })" />
        <p class="hint"><RichText :text="t('Le volet est aussi dans l\'onglet <b>Volets</b> et pilotable depuis Home Assistant.')" /></p>
      </section>
    </div>
  </OpCard>
</template>

<style scoped>
.flow{display:grid;gap:14px}
.step{display:grid;gap:12px;padding-left:14px;border-left:2px solid var(--accent-line)}
.gestures{margin:0;padding-left:1.3em;display:grid;gap:6px}
.test-pad{max-width:360px}
</style>
