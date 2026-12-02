// La procedure d'ajout d'un profil, telle que l'ecran unique la deroule (#134, etape 8). Le protocole declare ses
// etapes (profiles.json, protocols[].procedures[methode]) ; le profil fournit les textes qui changent d'un moteur a
// l'autre (profiles[].instructions). Ce module ne fait que les assembler : il ne connait ni l'API ni l'ecran, et ses
// essais tournent sous node (scripts/procedure.test.ts).
import type { Profile, Step } from '../api/catalog.generated';

/* Les genres d'etape (schema, $defs/Step.step). */
export type StepKind = Step['step'];
export const STEP_KIND = {
  identify: 'identify', instruction: 'instruction', capture: 'capture', emitEnrol: 'emit-enrol', confirm: 'confirm', test: 'test',
} as const satisfies Record<string, StepKind>;

/* Ou une consigne prend son texte dans le profil (schema, $defs/Step.from). */
export type InstructionSource = NonNullable<Step['from']>;
export const INSTRUCTION_SOURCE = { before: 'before', gestures: 'gestures' } as const satisfies Record<string, InstructionSource>;

/* Le libelle de chaque genre dans la frise. Un Record sur StepKind : un genre ajoute au schema sans libelle ne compile
   pas. Une consigne tiree du profil prend le libelle de sa source. */
const STEP_LABEL = {
  [STEP_KIND.identify]: 'Identifier', [STEP_KIND.instruction]: 'Préparer', [STEP_KIND.capture]: 'Capturer',
  [STEP_KIND.emitEnrol]: 'Émettre', [STEP_KIND.confirm]: 'Confirmer', [STEP_KIND.test]: 'Tester',
} as const satisfies Record<StepKind, string>;
const SOURCE_LABEL = {
  [INSTRUCTION_SOURCE.before]: 'Préparer', [INSTRUCTION_SOURCE.gestures]: 'Gestes',
} as const satisfies Record<InstructionSource, string>;

export type Instructions = NonNullable<Profile['instructions']>;

/* Une etape prete a montrer : son texte (une phrase) ou sa liste (des gestes), et ce qu'elle permet. */
export interface ProcedureStep {
  kind: StepKind;
  label: string;
  text: string;
  list: string[];
  retry: boolean;   // l'etape peut etre recommencee (une emission ratee)
  waitS: number;    // attente avant de pouvoir confirmer
}

/* Les etapes de `steps`, avec les textes du profil. Une consigne facultative dont le profil n'a pas le texte est
   sautee ; une consigne exigee sans texte, le generateur l'a deja refusee (gen-catalog.ts), elle reste donc vide. */
export function resolveProcedure(steps: readonly Step[] | undefined, instructions: Instructions): ProcedureStep[] {
  const out: ProcedureStep[] = [];
  for (const s of steps ?? []) {
    let text = s.text ?? '';
    let list: string[] = [];
    if (s.from) {
      const v = instructions[s.from];
      if (v === undefined && s.optional) continue;
      if (typeof v === 'string') text = v;
      else if (v) list = [...v];
    }
    out.push({ kind: s.step, label: s.from ? SOURCE_LABEL[s.from] : STEP_LABEL[s.step], text, list, retry: !!s.retry, waitS: s.wait_s ?? 0 });
  }
  return out;
}

/* Recommencer depuis une etape plus loin : on revient a la derniere etape recommencable avant `i` (une emission), ou on
   reste la s'il n'y en a pas. */
export function retryFrom(steps: readonly ProcedureStep[], i: number): number {
  for (let k = Math.min(i, steps.length - 1); k >= 0; k--) if (steps[k]?.retry) return k;
  return i;
}
