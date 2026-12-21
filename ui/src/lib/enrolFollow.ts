// La telecommande d'origine d'un volet enrole, dans l'ecran d'enrolement : ce que le boitier a entendu pendant la
// session (/api/pfx, heard), puis ce qu'il en a fait a l'enregistrement (/api/pfx/save_volet, follow). Le boitier
// decide ; ce module ne fait que le dire, et proposer ce qui reste a faire (completer, choisir).
import { FLAG, FOLLOW, TONE, type MoveCommand, type Tone } from '../domain';
import type { PfxHeardRemote, PfxSaveReply } from '../api/types';
import { movesOf, symbols } from './moves';

export interface FollowView {
  tone: Tone;
  text: string;
  /* Telecommande associee a qui il manque des commandes : « Completer le suivi » les range une fois appuyees. */
  complete?: { serial: string; missing: MoveCommand[] };
  /* Plusieurs telecommandes entendues : l'utilisateur choisit celle du volet. */
  choices?: PfxHeardRemote[];
  /* Une telecommande est (ou sera) associee, mais l'ecoute RF permanente est coupee : sans elle, le boitier
     n'entend pas la telecommande, et la position ne suit pas. L'ecran dit ou l'activer. */
  listeningOff?: boolean;
}

const LATER = 'Associe-la plus tard dans Télécommandes captées (« Associer à un volet »).';
/* Le boitier entend les gestes sur la porteuse de sa radio, celle du suivi de position (web_ui.c, eremote_open). */
const CARRIER = 'Le boîtier écoute sur la porteuse de sa radio, celle du suivi de position : si ta télécommande n\'y est jamais entendue, vérifie le profil radio dans Système › Appareil.';

/* Une telecommande associee au volet `device`, avec les commandes rangees (CSV du boitier). */
export function attachedView(serial: string, device: string, learned: string | undefined): FollowView {
  const { found, missing } = movesOf(learned);
  if (!missing.length) {
    return { tone: TONE.ok, text: `Télécommande d'origine ${serial} associée à « ${device} » : ${symbols(found)} suivis. Quand tu t'en sers, le boîtier suit la position du volet.` };
  }
  return {
    tone: TONE.warning,
    text: `Télécommande d'origine ${serial} associée à « ${device} » : ${found.length ? `${symbols(found)} suivis, ` : ''}${symbols(missing)} pas entendu${missing.length > 1 ? 's' : ''} pendant l'enrôlement. Appuie sur ${symbols(missing)} de cette télécommande, puis clique « Compléter le suivi ».`,
    complete: { serial, missing },
  };
}

/* La reponse de l'enregistrement. null : un boitier qui ne rapporte rien de la telecommande (rien a afficher).
   listening : l'ecoute RF permanente du boitier (status.listening). */
export function followView(reply: PfxSaveReply, device: string, listening: boolean): FollowView | null {
  switch (reply.follow) {
    case FOLLOW.attached:
      return { ...attachedView(reply.remote ?? '', device, reply.learned), listeningOff: !listening };
    case FOLLOW.choose:
      return { tone: TONE.warning, text: 'Plusieurs télécommandes entendues pendant l\'enrôlement (celle d\'un voisin ?). Choisis celle de ce volet : le boîtier suivra sa position quand tu t\'en sers.', choices: reply.candidates ?? [], listeningOff: !listening };
    case FOLLOW.failed:
      return { tone: TONE.danger, text: `Volet enregistré, mais la télécommande ${reply.remote ?? ''} n'a pas pu lui être associée (${reply.why ?? 'refus'}). ${LATER}` };
    case FOLLOW.none:
      return { tone: TONE.neutral, text: `Aucune télécommande entendue pendant l'enrôlement : le boîtier ne suivra pas la position quand tu te sers de ta télécommande. ${LATER} ${CARRIER}` };
    default:
      return null;
  }
}

/* Libelle d'une telecommande proposee au choix : serial, nom connu, capture, commandes vues. */
export function choiceLabel(remote: PfxHeardRemote, name: string): string {
  const seen = symbols(movesOf(remote.moves).found);
  return `${remote.serial}${name ? ` « ${name} »` : ''}${remote.captured === FLAG.on ? ' · captée' : ''}${seen ? ` · ${seen}` : ''}`;
}

/* Pendant la session (avant l'enregistrement) : ce qui sera associe, et ce qui manque encore. */
export function heardView(heard: readonly PfxHeardRemote[] | undefined): FollowView {
  const list = heard ?? [];
  const only = list.length === 1 ? list[0] : undefined;
  if (!list.length) {
    return { tone: TONE.neutral, text: `Aucune télécommande entendue pour l'instant. Le boîtier associera au volet celle que tu manies pendant l'enrôlement, pour suivre sa position. ${CARRIER}` };
  }
  if (!only) {
    return { tone: TONE.warning, text: `${list.length} télécommandes entendues (${list.map(r => r.serial).join(', ')}) : tu choisiras la bonne après l'enregistrement.` };
  }
  const { found, missing } = movesOf(only.moves);
  return {
    tone: missing.length ? TONE.warning : TONE.ok,
    text: `Télécommande d'origine ${only.serial} entendue (${symbols(found)}) : elle sera associée au volet.${missing.length ? ` Appuie aussi sur ${symbols(missing)} pour que le boîtier suive ${missing.length > 1 ? 'ces commandes' : 'cette commande'}.` : ''}`,
  };
}
