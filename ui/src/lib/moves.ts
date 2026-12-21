// Les commandes d'un pave (montee, arret, descente) telles que le boitier les rapporte en CSV ("up,stop,down") :
// celles trouvees et celles qui manquent, et leurs symboles. Une seule lecture, pour « Telecommandes captees » et
// pour l'enrolement.
import { COMMAND, MOVE_COMMANDS, type MoveCommand } from '../domain';

export const MOVE_SYMBOL = { [COMMAND.up]: '▲', [COMMAND.stop]: '■', [COMMAND.down]: '▼' } satisfies Record<MoveCommand, string>;

/* Commandes presentes dans le CSV et commandes absentes, dans l'ordre du pave. */
export function movesOf(csv: string | undefined): { found: MoveCommand[]; missing: MoveCommand[] } {
  const listed = (csv ?? '').split(',').filter(Boolean);
  return { found: MOVE_COMMANDS.filter(m => listed.includes(m)), missing: MOVE_COMMANDS.filter(m => !listed.includes(m)) };
}
export const symbols = (list: readonly MoveCommand[]): string => list.map(m => MOVE_SYMBOL[m]).join(' ');
