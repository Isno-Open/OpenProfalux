// Le pilote de la copie pour l'ecran d'ajout : on capture chaque bouton de la telecommande d'origine (clone KeeLoq ou
// rejeu brut, d'apres le profil), puis on teste l'appareil qui porte ces captures.
import { computed } from 'vue';
import { state, sendCommand } from '../../../store';
import type { Command } from '../../../domain';
import { STEP_KIND } from '../../../lib/procedure';
import type { AddDriver } from './driver';
import { device } from './copy-session';
import CopyCapture from './CopyCapture.vue';


export const copyDriver: AddDriver = {
  steps: { [STEP_KIND.capture]: CopyCapture },
  command: async (cmd: Command, button?: string) => { await sendCommand({ id: device.value, cmd, button }); },
  sending: computed(() => (state.sending && state.sending.id === device.value ? state.sending.key : '')),
};
