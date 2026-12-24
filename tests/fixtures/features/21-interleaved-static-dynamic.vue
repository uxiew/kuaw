<script setup>
import { ref, onMounted, nextTick } from 'vue'
const a = ref(false), b = ref(true), l = ref([1, 2])
onMounted(async () => { a.value = true; b.value = false; await nextTick(); b.value = true; l.value = [2, 3, 1] })
</script>
<template><view><text>头</text><text v-if="a">甲</text><text v-for="x in l" :key="x">{{ x }}</text><text>中</text><text v-if="b">乙</text><text>OK</text></view></template>
