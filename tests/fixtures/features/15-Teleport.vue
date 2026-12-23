<script setup>
import { ref, onMounted } from 'vue'
const to = ref(null), on = ref(false); onMounted(() => { on.value = true })
</script>
<template><view><view ref="to" /><Teleport v-if="on" :to="to"><text>OK</text></Teleport></view></template>
