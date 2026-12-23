<script setup>
import { ref } from 'vue'
import Model from './kids/Model.vue'
const m = ref('x')
</script>
<template><view><Model v-model="m" /><text>{{ m === 'y' ? 'OK' : 'NO' }}</text></view></template>
