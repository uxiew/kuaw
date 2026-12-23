<script setup>
import { ref, onMounted, nextTick } from 'vue'
import Count from './kids/Count.vue'
import Plain from './kids/Plain.vue'
const a = ref(true); onMounted(async () => { a.value = false; await nextTick(); a.value = true })
</script>
<template><view><KeepAlive><Count v-if="a" /><Plain v-else /></KeepAlive></view></template>
