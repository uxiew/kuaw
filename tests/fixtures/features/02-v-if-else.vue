<script setup>
import { ref, onMounted } from 'vue'
const n = ref(0); onMounted(() => { n.value = 2 })
</script>
<template><view><text v-if="n === 0">NO0</text><text v-else-if="n === 1">NO1</text><text v-else>OK</text></view></template>
