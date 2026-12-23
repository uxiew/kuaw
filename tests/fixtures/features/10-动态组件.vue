<script setup>
import { shallowRef } from 'vue'
import Def from './kids/Def.vue'
const c = shallowRef(Def)
</script>
<template><view><component :is="c" /></view></template>
