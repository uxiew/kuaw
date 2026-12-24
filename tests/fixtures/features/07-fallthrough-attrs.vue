<script setup>
import { ref } from 'vue'
import Plain from './kids/Plain.vue'
const n = ref(0)
</script>
<template><view><Plain @click="n++" /><text>{{ n ? 'OK' : 'NO' }}</text></view></template>
