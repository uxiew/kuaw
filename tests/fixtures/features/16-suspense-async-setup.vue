<script setup>
import Later from './kids/Later.vue'
</script>
<template><view><Suspense><Later /><template #fallback><text>NO</text></template></Suspense></view></template>
