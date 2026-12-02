<script setup lang="ts">
// Onglet Appareils : la section choisie dans l'adresse (#remotes/add, #remotes/devices...), l'ajout d'un appareil
// (#remotes/ajout/<profil>, la procedure de son protocole) et la gestion des captures (#remotes/learn/-/<appareil>).
import { route } from '../router';
import { SECTION } from '../domain';
import AddDevice from '../components/domain/AddDevice.vue';
import CaptureFlow from './devices/CaptureFlow.vue';
import AddFlow from './devices/AddFlow.vue';
import DeviceListSection from './devices/DeviceListSection.vue';
import CentralSection from './devices/CentralSection.vue';
import CalibrationSection from './devices/CalibrationSection.vue';
import CapturedSection from './devices/CapturedSection.vue';
import ProfilesSection from './devices/ProfilesSection.vue';
</script>

<template>
  <CaptureFlow v-if="route.section === SECTION.learn || route.section === SECTION.replay" :key="`cap-${route.rest.join('/')}`" />
  <AddFlow v-else-if="route.section === SECTION.procedure" :key="`add-${route.rest.join('/')}`" />
  <DeviceListSection v-else-if="route.section === SECTION.devices" />
  <CentralSection v-else-if="route.section === SECTION.central" />
  <CalibrationSection v-else-if="route.section === SECTION.calibration" />
  <CapturedSection v-else-if="route.section === SECTION.captured" />
  <ProfilesSection v-else-if="route.section === SECTION.profiles" :key="`prof-${route.rest.join('/')}`" />
  <AddDevice v-else />
</template>
