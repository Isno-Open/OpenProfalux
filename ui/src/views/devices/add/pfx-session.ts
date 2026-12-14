// Enrolement KeeLoq (Profalux) : le boitier devient une nouvelle telecommande, que le moteur apprend. L'identite vit
// dans le boitier (/api/pfx) : une identite en cours se reprend apres un F5. L'etat est ici, hors des ecrans, qui
// sont demontes a chaque changement d'onglet : l'emission faite ne se refait pas pour un aller-retour.
import { computed, ref, shallowRef } from 'vue';
import api from '../../../api/index';
import type { PfxState } from '../../../api/types';
import { FLAG, TRISTATE, type TxFieldName } from '../../../domain';
import type { ProfileView } from '../../../profiles';
import type TxParamsPanel from '../../../components/domain/TxParamsPanel.vue';

export const pfx = ref<PfxState | null>(null);       // /api/pfx
export const model = ref<string | number>(0);         // modele de moteur choisi (index de pfx.models)
export const profile = shallowRef<ProfileView | null>(null);
/* Le panneau des reglages d'emission, dans l'etape « identifier » : ses valeurs partent a la capture ET a
   l'emission (issue #159, une valeur changee apres la capture part dans la trame d'apprentissage). */
export const panel = shallowRef<InstanceType<typeof TxParamsPanel> | null>(null);
/* Reglages saisis et pas encore envoyes, par marque : ils survivent a un aller-retour sur un autre onglet. */
export const draft = ref<{ brand: string; values: Partial<Record<TxFieldName, number>> } | null>(null);

export const active = computed(() => !!pfx.value?.active);

/* Ordre des lectures de /api/pfx : une reponse partie avant un etat deja applique (une lecture plus recente, ou le
   debut d'une capture) arrive trop tard et ne doit pas republier l'ancien etat (#145). */
let requested = 0;
let applied = 0;
export async function read(): Promise<void> {
  const ticket = ++requested;
  const d = await api.pfxState().catch(() => null);
  if (!d || ticket < applied) return;
  applied = ticket;
  pfx.value = d;
  if (d.active) model.value = d.model ?? 0;
}
/* Le boitier deselectionne l'identite au debut d'une capture : l'etat garde ici aussi, pour qu'un ecran rouvert
   pendant l'attente ne la croie pas encore active ; les lectures parties avant arrivent trop tard. */
export function captureStarted(): void {
  applied = ++requested;
  if (pfx.value?.active) pfx.value = { ...pfx.value, active: FLAG.off };
}

/* Reglages du panneau -> corps de /api/pfx/capture et de /api/pfx/learn : le firmware lit des booleens, une option
   absente reste « heriter », une frequence ou un TE a 0 n'est pas envoye. */
export function txBody(): Record<string, unknown> {
  const v = panel.value ? panel.value.read() : {}, body: Record<string, unknown> = {};
  if (v.freq_khz) body.freq_khz = v.freq_khz;
  if (v.te_us) body.te_us = v.te_us;
  if (v.tx_rpt) body.tx_repeat_bit = v.tx_rpt === TRISTATE.yes;
  if (v.tx_rmt) body.tx_rmt = v.tx_rmt === TRISTATE.yes;
  if (profile.value) { body.marque = profile.value.brand; body.profile = profile.value.id; }
  return body;
}
/* Les reglages viennent d'etre envoyes au boitier, ou la session est finie : la suite se lit dans sa session. */
export function dropDraft(): void { draft.value = null; }
