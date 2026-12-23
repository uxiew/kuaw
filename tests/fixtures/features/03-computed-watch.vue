<script setup>
import { ref, computed, watch } from 'vue'
const n = ref(1), d = computed(() => n.value * 2), got = ref(0); watch(d, v => { got.value = v }); n.value = 5
</script>
<template><view><text>{{ got === 10 ? 'OK' : 'NO' }}</text></view></template>
