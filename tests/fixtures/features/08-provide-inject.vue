<script setup>
import { provide } from 'vue'
import Inj from './kids/Inj.vue'
provide('k', 'OK')
</script>
<template><view><Inj /></view></template>
