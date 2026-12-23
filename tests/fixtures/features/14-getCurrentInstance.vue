<script setup>
import { getCurrentInstance } from 'vue'
const i = getCurrentInstance()
</script>
<template><view><text>{{ i && i.uid >= 0 ? 'OK' : 'NO' }}</text></view></template>
