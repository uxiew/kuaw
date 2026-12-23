<script>
let made = 0
</script>
<script setup>
const nth = ++made
</script>
<template><text>{{ nth === 1 ? "OK" : "NO" }}</text></template>
