<script setup lang="ts">
// Gerer les captures d'un appareil existant (#remotes/learn, ou #remotes/learn/-/<appareil> depuis Mes appareils ou
// les trames RF) : recapturer une commande, la deplacer, apprendre la telecommande d'origine d'un volet virtuel pour
// suivre sa position. L'ajout d'un appareil passe par la procedure de son protocole (AddFlow).
import { route, navigate } from '../../router';
import { SECTION, TAB } from '../../domain';
import OpCard from '../../components/base/OpCard.vue';
import CaptureStep from '../../components/domain/CaptureStep.vue';

/* L'adresse est lue une fois : l'ecran est reconstruit a chaque adresse (DevicesView). */
const preselected = route.rest[1] ? decodeURIComponent(route.rest[1]) : '';
</script>

<template>
  <OpCard title="Cloner une télécommande" sub="Tu as ta télécommande d'origine : choisis un volet (ou crée-le), puis capture chaque commande en appuyant dessus.">
    <template #before><button type="button" class="back-link" @click="navigate(`${TAB.remotes}/${SECTION.devices}`)">‹ Mes appareils</button></template>
    <CaptureStep :profile="null" :preselected="preselected" />
  </OpCard>
</template>
