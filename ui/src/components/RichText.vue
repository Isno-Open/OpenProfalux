<script setup lang="ts">
// Une phrase traduite qui porte du balisage au milieu : « Active-la dans <link>Système › Appareil</link>. ». La phrase
// reste UNE cle du dictionnaire, et la traduction place le balisage ou sa grammaire le veut. <b> et <code> sont rendus
// tels quels ; toute autre balise appelle la fente du meme nom, avec son texte ({ text }). Les valeurs de args
// remplacent {0}, {1}... APRES la lecture des balises : un nom de fichier ou de reseau ne peut pas en ajouter. Rien ne
// passe par v-html.
import { h, type VNodeChild } from 'vue';
import { fill } from '../i18n/core';

const props = withDefaults(defineProps<{ text: string; args?: readonly (string | number)[] }>(), { args: () => [] });
const slots = defineSlots<Record<string, (scope: { text: string }) => VNodeChild>>();

const PLAIN_TAGS: readonly string[] = ['b', 'code'];
const TAGGED = /<([a-z]+)>(.*?)<\/\1>/g;

function content(): VNodeChild[] {
  const out: VNodeChild[] = [];
  let last = 0;
  for (const m of props.text.matchAll(TAGGED)) {
    const [whole, tag = '', inner = ''] = m;
    out.push(fill(props.text.slice(last, m.index), props.args));
    const text = fill(inner, props.args);
    out.push(PLAIN_TAGS.includes(tag) ? h(tag, text) : slots[tag]?.({ text }) ?? text);
    last = m.index + whole.length;
  }
  out.push(fill(props.text.slice(last), props.args));
  return out;
}
</script>

<template><content /></template>
