<script setup>
import { ref, onMounted } from 'vue'
import Field from './kids/Field.vue'
import Plain from './kids/Plain.vue'
const a = ref(true); onMounted(() => { a.value = false })
</script>
<template><view><KeepAlive><Field v-if="a" /><Plain v-else /></KeepAlive><text>OK</text></view></template>
