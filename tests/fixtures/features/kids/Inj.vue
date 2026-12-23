<script setup>
import { inject } from "vue"
const v = inject("k")
</script>
<template><text>{{ v }}</text></template>
