// Ce qu'une methode d'ajout apporte a l'ecran unique (AddFlow, #134 etape 8). Les ETAPES viennent du protocole
// (profiles.json, procedures) ; une methode ne fournit que ce qui parle a son API : identifier la telecommande,
// capturer ses commandes, emettre la trame d'apprentissage, piloter le nouvel appareil, l'enregistrer.
//
// Les composants d'etape recoivent `profile` et `step`, et emettent :
// - `started` : l'etape repart (une capture, une emission), les suivantes sont a refaire ;
// - `done`    : l'etape est faite, on passe a la suivante ;
// - `resumed` : l'etape etait deja faite (une session en cours retrouvee apres un F5), on garde l'avancement.
import type { Component, ComputedRef } from 'vue';
import type { Command, Flow, Tone } from '../../../domain';
import type { StepKind } from '../../../lib/procedure';

export interface Outcome { ok: boolean; tone: Tone; text: string }

export interface AddDriver {
  /* Les etapes propres a la methode. Les autres genres (consigne, emission, confirmation, test) sont communs. */
  steps: Partial<Record<StepKind, Component>>;
  /* Ce que la methode demande avant la premiere etape (le nom et l'adresse d'un volet Somfy) ; emet `done`. */
  prelude?: Component;
  /* L'enregistrement sous un nom, quand l'appareil n'existe qu'a la fin (enrolement Profalux). Sans lui, il existe
     deja a la fin des etapes. */
  finish?: Component;
  /* Emettre la trame d'apprentissage (etape « emettre ») : sa duree (le compte a rebours de l'ecran), si elle est
     permise, et l'emission. Une methode sans emission n'en a pas. */
  emit?: { seconds: number; allowed: ComputedRef<boolean>; run: () => Promise<Outcome> };
  /* Piloter le nouvel appareil (etape « tester ») ; `sending` : la commande en cours d'emission. */
  command: (cmd: Command, button?: string) => Promise<void>;
  sending: ComputedRef<string>;   // padKey du bouton en cours, '' sinon
}

/* Le pilote de chaque methode : un Record sur Flow, une methode ajoutee sans pilote ne compile pas. */
export type Drivers = Record<Flow, AddDriver>;
