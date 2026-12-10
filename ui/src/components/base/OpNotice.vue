<script setup lang="ts">
// Bandeau d'alerte en tete de page : un defaut qui empeche l'interface de servir (boitier injoignable, radio
// absente). Le cadre est le meme pour tous, seul le texte change.
</script>

<template>
  <div class="notice" role="status"><slot /></div>
</template>

<style scoped>
.notice{margin-top:10px;padding:9px 12px;border-radius:var(--radius-sm);background:color-mix(in srgb,var(--danger) 14%,var(--surface));border:1px solid color-mix(in srgb,var(--danger) 40%,var(--border));color:var(--text);font-size:.86rem}
.notice :deep(a){color:inherit;font-weight:600;white-space:nowrap}
</style>
