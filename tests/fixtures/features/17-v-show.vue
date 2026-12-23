<script setup>
import { ref } from 'vue'
const on = ref(true)
</script>
<template><view><text v-show="on">OK</text></view></template>
