<script setup>
import Scoped from './kids/Scoped.vue'
</script>
<template><view><Scoped><template #item="{ x }"><text>{{ x === 7 ? 'OK' : 'NO' }}</text></template></Scoped></view></template>
