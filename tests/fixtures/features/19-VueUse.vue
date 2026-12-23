<script setup>
import { useCounter, useToggle, refDebounced } from '@vueuse/core'
import { ref } from 'vue'
const { count, inc } = useCounter(1), [on, flip] = useToggle(), src = ref('a'), late = refDebounced(src, 20); inc(); flip(); src.value = 'b'
</script>
<template><view><text>{{ count === 2 && on && late === 'b' ? 'OK' : 'NO' }}</text></view></template>
