// Les icones de l'interface : celles communes a toutes les interfaces ISNO (isno-ui, ui/shared : Reseau, OTA,
// Systeme, Support, A propos, Cloud, Programmations), plus celles d'OpenProfalux, dessinees pour le projet
// (assets/icons.svg.txt, symboles « i-<nom> », posees par IconSprite dans App.vue).
import { ISNO_ICON } from '#isno-ui/icons';
import symbols from './assets/icons.svg.txt?raw';

const APP_ICON = {
  shutter: 'shutter', remote: 'remote', central: 'central', battery: 'battery', batteryLow: 'battery-low', zone: 'zone', gate: 'gate',
  devices: 'devices',
} as const;
type AppIconName = (typeof APP_ICON)[keyof typeof APP_ICON];

/* Les noms d'OpenProfalux entrent au registre d'isno-ui : OpIcon, OpButton... refusent un nom dessine nulle part. */
declare module '#isno-ui/icons' {
  interface IconRegistry extends Record<AppIconName, true> {}
}

export const ICON = { ...ISNO_ICON, ...APP_ICON } as const;
export type { IconName } from '#isno-ui/icons';

/* Les dessins des icones d'OpenProfalux, ajoutes par IconSprite a ceux d'isno-ui. */
export const APP_ICON_SYMBOLS: string = symbols;
