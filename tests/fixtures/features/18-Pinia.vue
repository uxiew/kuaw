<script setup>
import { defineStore, createPinia, setActivePinia } from 'pinia'
setActivePinia(createPinia())
const use = defineStore('s', { state: () => ({ n: 1 }), getters: { d: s => s.n * 2 }, actions: { inc() { this.n++ } } }), s = use(); s.inc()
</script>
<template><view><text>{{ s.d === 4 ? 'OK' : 'NO' }}</text></view></template>
