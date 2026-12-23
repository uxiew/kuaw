<script setup>
import { ref } from 'vue'
const v = ref('')
</script>
<template><view><input class="w-300 h-28" v-model="v" /><text>{{ v === '你好' ? 'OK' : 'NO' }}</text></view></template>
