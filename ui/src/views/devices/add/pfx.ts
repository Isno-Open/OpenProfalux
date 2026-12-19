// Le pilote de l'enrolement KeeLoq (Profalux) pour l'ecran d'ajout. L'etat de la session : pfx-session.ts.
import { computed, ref } from 'vue';
import { state, toast } from '../../../store';
import api from '../../../api/index';
import { OUT_OF_BAND, OUT_OF_BAND_TEXT, TONE, type Command } from '../../../domain';
import { STEP_KIND } from '../../../lib/procedure';
import { dropDraft, pfx, read, txBody } from './pfx-session';
import type { AddDriver, Outcome } from './driver';
import PfxIdentify from './PfxIdentify.vue';
import PfxSave from './PfxSave.vue';

const sending = ref<Command | ''>('');

async function emitEnrol(): Promise<Outcome> {
  /* La radio est reservee toute l'emission (~5 s) : un second clic ne relance pas un apprentissage. */
  if (state.radioBusy) return { ok: false, tone: TONE.danger, text: 'Radio occupée, réessaie dans un instant.' };
  state.radioBusy = true;
  try {
    const r = await api.pfxLearn(txBody());
    dropDraft();
    if (r && r.ok) return { ok: true, tone: TONE.ok, text: 'Émission finie.' };
    return { ok: false, tone: TONE.danger, text: r?.err === OUT_OF_BAND ? OUT_OF_BAND_TEXT : r && r.err ? r.err : 'Échec (radio occupée ?)' };
  } catch { return { ok: false, tone: TONE.danger, text: 'Radio occupée, réessaie dans un instant.' }; }
  finally { state.radioBusy = false; await read(); }
}

async function command(cmd: Command): Promise<void> {
  if (state.radioBusy) return;
  state.radioBusy = true; sending.value = cmd;
  try { await api.pfxCommand(cmd); } catch { toast('Radio occupée, réessaie dans un instant'); }
  finally { sending.value = ''; state.radioBusy = false; read(); }
}

export const pfxDriver: AddDriver = {
  steps: { [STEP_KIND.identify]: PfxIdentify },
  finish: PfxSave,
  emit: { seconds: 5, allowed: computed(() => !!pfx.value?.learn_ok), run: emitEnrol },
  command,
  sending: computed(() => sending.value),
};
