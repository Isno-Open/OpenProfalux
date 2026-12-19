// Volet Somfy RTS en cours de creation : il existe dans le boitier des le preambule (nom et adresse), et l'appairage
// ne s'emet que depuis l'ecran d'ajout. L'etat vit ici, hors de l'ecran demonte a chaque changement d'onglet :
// revenir avant d'appairer retrouve le volet.
import { ref } from 'vue';
import type { Tone } from '../../../domain';

export const name = ref('');
export const address = ref('');
export const created = ref('');   // id du volet cree ; vide = rien de cree
/* Le profil avec lequel il a ete cree : un autre profil Somfy (un autre format de trame) repart d'un formulaire vide,
   au lieu d'appairer le volet du premier (revue de la PR #156). */
export const createdWith = ref('');
export const message = ref<{ tone: Tone; text: string } | null>(null);
export function startOver(): void { name.value = ''; address.value = ''; created.value = ''; createdWith.value = ''; message.value = null; }
