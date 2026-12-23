<script setup>
import { ref, onMounted } from 'vue'
const el = ref(null), ok = ref(false); onMounted(() => { ok.value = !!el.value })
</script>
<template><view><view ref="el" /><text>{{ ok ? 'OK' : 'NO' }}</text></view></template>
