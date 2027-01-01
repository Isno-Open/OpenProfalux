// Les onglets et leurs sections. Les identifiants sont ceux des adresses d'aujourd'hui (#control,
// #remotes/add, #sys/log...) : favoris, liens de la documentation et portail captif restent valides.
// Wi-Fi, MQTT et Cloud deviennent les sections de Reseau.
import { SECTION, TAB, type SectionId, type TabId } from './domain';
import { ICON } from './icons';
import type { TabItem } from '#isno-ui/nav';
import { t } from './i18n/index';

export interface Section {
  id: SectionId;
  label: string;
  hidden?: boolean;          // un parcours d'ajout : pas de sous-onglet a lui
  parent?: SectionId;        // le sous-onglet qu'il allume
}
/* Un onglet de la barre (OpTabs, isno-ui : libelle, libelle court, icone, pastille), et ses sections. */
export interface Tab extends TabItem<TabId> {
  sections?: Section[];
}

/* Une fonction : les libelles suivent la langue choisie. */
export const allTabs = (): Tab[] => [
  { id: TAB.control, label: t('Volets'), icon: ICON.shutter },
  { id: TAB.schedule, label: t('Programmations'), short: t('Horaires'), icon: ICON.schedule },
  {
    id: TAB.remotes, label: t('Appareils'), icon: ICON.devices,
    sections: [
      { id: SECTION.add, label: t('Ajouter un appareil') },
      { id: SECTION.devices, label: t('Mes appareils') },
      { id: SECTION.central, label: t('Centrale') },
      { id: SECTION.calibration, label: t('Calibration') },
      { id: SECTION.captured, label: t('Captées') },
      // Les parcours d'ajout : pas de sous-onglet a eux, ils allument « Ajouter un appareil ».
      { id: SECTION.learn, label: t('Capturer'), hidden: true, parent: SECTION.add },
      { id: SECTION.replay, label: t('Capturer'), hidden: true, parent: SECTION.add },
      { id: SECTION.enrol, label: t('Télécommande virtuelle'), hidden: true, parent: SECTION.add },
      { id: SECTION.somfy, label: 'Somfy RTS', hidden: true, parent: SECTION.add },
      { id: SECTION.bubendorff, label: 'Bubendorff', hidden: true, parent: SECTION.add },
      { id: SECTION.io, label: t('Volet io'), hidden: true, parent: SECTION.add },
    ],
  },
  {
    id: TAB.network, label: t('Réseau'), icon: ICON.network,
    sections: [{ id: SECTION.wifi, label: 'Wi-Fi' }, { id: SECTION.mqtt, label: 'MQTT' }, { id: SECTION.cloud, label: 'Cloud' }],
  },
  { id: TAB.ota, label: 'OTA', icon: ICON.ota },
  {
    id: TAB.system, label: t('Système'), icon: ICON.system,
    sections: [
      { id: SECTION.device, label: t('Appareil') },
      { id: SECTION.click, label: t('Carte Click') },   // seulement si la carte a un mikroBUS (App.vue)
      { id: SECTION.health, label: t('État') },
      { id: SECTION.radio, label: 'Radio' },
      { id: SECTION.backup, label: t('Sauvegarde') },
      { id: SECTION.rf, label: 'RF (debug)' },
      { id: SECTION.log, label: t('Journal') },
    ],
  },
  { id: TAB.support, label: t('Support'), icon: ICON.support },
  { id: TAB.about, label: t('À propos'), icon: ICON.info },
];
