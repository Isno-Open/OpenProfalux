// Le pilote de l'enrolement Somfy RTS pour l'ecran d'ajout : pas de telecommande d'origine a identifier, le boitier
// choisit une adresse (preambule) et le moteur l'apprend en mode appairage (commande prog).
import { computed } from 'vue';
import { state, sendCommand } from '../../../store';
import { COMMAND, TONE, type Command } from '../../../domain';
import type { AddDriver } from './driver';
import { created } from './somfy-session';
import SomfyPrelude from './SomfyPrelude.vue';

export const somfyDriver: AddDriver = {
  steps: {},
  prelude: SomfyPrelude,
  emit: {
    seconds: 0,
    allowed: computed(() => !!created.value),
    async run() {
      if (await sendCommand({ id: created.value, cmd: COMMAND.prog })) return { ok: true, tone: TONE.ok, text: 'Appairage émis.' };
      return { ok: false, tone: TONE.danger, text: 'Appairage non émis : rien n\'est parti, réessaie.' };
    },
  },
  command: async (cmd: Command, button?: string) => { await sendCommand({ id: created.value, cmd, button }); },
  sending: computed(() => (state.sending && state.sending.id === created.value ? state.sending.key : '')),
};
