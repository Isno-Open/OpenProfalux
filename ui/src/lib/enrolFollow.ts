// La telecommande d'origine d'un volet enrole, dans l'ecran d'enrolement : ce que le boitier a entendu pendant la
// session (/api/pfx, heard), puis ce qu'il en a fait a l'enregistrement (/api/pfx/save_volet, follow). Le boitier
// decide ; ce module ne fait que le dire, et proposer ce qui reste a faire (completer, choisir).
import { FLAG, FOLLOW, TONE, type MoveCommand, type Tone } from '../domain';
import type { PfxHeardRemote, PfxSaveReply } from '../api/types';
import { movesOf, symbols } from './moves';
import { firmwareText, t } from '../i18n/index';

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

/* Ou se regle la radio du boitier (onglet Systeme, section Appareil). */
export const deviceSettingsLabel = (): string => t('Système › Appareil');
const later = (): string => t('Associe-la plus tard dans Télécommandes captées (« Associer à un volet »).');
/* Le boitier entend les gestes sur la porteuse de sa radio, celle du suivi de position (web_ui.c, eremote_open). */
const carrier = (): string => t('Le boîtier écoute sur la porteuse de sa radio, celle du suivi de position : si ta télécommande n\'y est jamais entendue, vérifie le profil radio dans {0}.', deviceSettingsLabel());
/* Des phrases entieres a la suite ; une phrase vide ne compte pas. */
const sentences = (...parts: string[]): string => parts.filter(Boolean).join(' ');
/* L'ecoute RF permanente du boitier (status.listening) : coupee seulement si l'etat le dit. Pas encore lu, rien
   n'est affirme. */
export const listeningOff = (listening: boolean | undefined): boolean => listening === false;

/* Une telecommande associee au volet `device`, avec les commandes rangees (CSV du boitier). */
export function attachedView(serial: string, device: string, learned: string | undefined, listening: boolean | undefined): FollowView {
  const { found, missing } = movesOf(learned);
  const off = listeningOff(listening);
  if (!missing.length) {
    return { tone: TONE.ok, text: t('Télécommande d\'origine {0} associée à « {1} » : {2} suivis. Quand tu t\'en sers, le boîtier suit la position du volet.', serial, device, symbols(found)), listeningOff: off };
  }
  const notHeard = missing.length > 1 ? t('{0} pas entendus pendant l\'enrôlement', symbols(missing)) : t('{0} pas entendu pendant l\'enrôlement', symbols(missing));
  return {
    tone: TONE.warning,
    text: sentences(
      t('Télécommande d\'origine {0} associée à « {1} » : {2}.', serial, device, found.length ? t('{0} suivis, {1}', symbols(found), notHeard) : notHeard),
      t('Appuie sur {0} de cette télécommande, puis clique « Compléter le suivi ».', symbols(missing)),
    ),
    complete: { serial, missing },
    listeningOff: off,
  };
}

/* La reponse de l'enregistrement, pour le volet `device` (l'identifiant que le boitier a cree). null : un boitier
   qui ne rapporte rien de la telecommande (rien a afficher). listening : status.listening. */
export function followView(reply: PfxSaveReply, device: string, listening: boolean | undefined): FollowView | null {
  switch (reply.follow) {
    case FOLLOW.attached:
      return attachedView(reply.remote ?? '', device, reply.learned, listening);
    case FOLLOW.choose: {
      const choices = reply.candidates ?? [];
      /* La captee n'est pas parmi elles : le suivi ne l'a pas entendue, la porteuse est peut-etre en cause. */
      const capturedHeard = choices.some(c => c.captured === FLAG.on);
      return { tone: TONE.warning, text: sentences(t('Plusieurs télécommandes entendues pendant l\'enrôlement, ou une autre que celle captée (celle d\'un voisin ?). Choisis celle de ce volet : le boîtier suivra sa position quand tu t\'en sers.'), capturedHeard ? '' : carrier()), choices, listeningOff: listeningOff(listening) };
    }
    case FOLLOW.failed:
      return { tone: TONE.danger, text: sentences(reply.why
        ? t('Volet enregistré, mais la télécommande {0} n\'a pas pu lui être associée ({1}).', reply.remote ?? '', firmwareText(reply.why))
        : t('Volet enregistré, mais la télécommande {0} n\'a pas pu lui être associée.', reply.remote ?? ''), later()) };
    case FOLLOW.none:
      return { tone: TONE.neutral, text: sentences(t('Aucune télécommande entendue par l\'écoute du suivi pendant l\'enrôlement : le boîtier ne suivra pas la position quand tu te sers de ta télécommande.'), later(), carrier()) };
    default:
      return null;
  }
}

/* L'ecoute de complement (listen_s) est finie : les appuis ne sont plus forcement entendus. */
export const followUpOverText = (): string => t('L\'écoute de complément est finie. Appuie sur les boutons manquants avec l\'écoute RF permanente active ({0}), puis utilise « Compléter le suivi » dans Télécommandes captées.', deviceSettingsLabel());
/* Le volet a ete renomme ou supprime depuis l'enregistrement. */
export function goneView(device: string): FollowView {
  return { tone: TONE.danger, text: sentences(t('Le volet « {0} » n\'existe plus (renommé ou supprimé).', device), later()) };
}

/* Libelle d'une telecommande proposee au choix : serial, nom connu, capture, commandes vues. */
export function choiceLabel(remote: PfxHeardRemote, name: string): string {
  const seen = symbols(movesOf(remote.moves).found);
  return [
    name ? t('{0} « {1} »', remote.serial, name) : remote.serial,
    remote.captured === FLAG.on ? t('captée') : '',
    seen,
  ].filter(Boolean).join(' · ');
}

/* Pendant la session (avant l'enregistrement) : ce qui sera associe, et ce qui manque encore. Seule la telecommande
   captee, seule entendue par l'ecoute du suivi, s'associe d'office (enrol_remote.c, er_decide). */
export function heardView(heard: readonly PfxHeardRemote[] | undefined): FollowView {
  const list = heard ?? [];
  const only = list.length === 1 ? list[0] : undefined;
  if (!list.length) {
    return { tone: TONE.neutral, text: sentences(t('Ta télécommande n\'a pas encore été entendue par l\'écoute du suivi. Manie-la (▲ ■ ▼) : le boîtier l\'associera au volet, pour suivre sa position.'), carrier()) };
  }
  if (!only || only.captured !== FLAG.on) {
    const capturedHeard = list.some(r => r.captured === FLAG.on);
    const serials = list.map(r => r.serial).join(', ');
    return { tone: TONE.warning, text: sentences(list.length > 1
      ? t('{0} télécommandes entendues ({1}) : tu choisiras la bonne après l\'enregistrement.', list.length, serials)
      : t('Une autre télécommande que celle captée a été entendue ({0}) : tu choisiras la bonne après l\'enregistrement.', serials), capturedHeard ? '' : carrier()) };
  }
  const { found, missing } = movesOf(only.moves);
  return {
    tone: missing.length ? TONE.warning : TONE.ok,
    text: sentences(
      t('Télécommande d\'origine {0} entendue ({1}) : elle sera associée au volet.', only.serial, symbols(found)),
      !missing.length ? '' : missing.length > 1 ? t('Appuie aussi sur {0} pour que le boîtier suive ces commandes.', symbols(missing)) : t('Appuie aussi sur {0} pour que le boîtier suive cette commande.', symbols(missing)),
    ),
  };
}
