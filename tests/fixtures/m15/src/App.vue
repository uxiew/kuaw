<script setup lang="ts">
import { onMounted, ref } from 'vue'
import { Button, fs, getExecutablePath, getPlatformTarget, Text, View } from '@kuaw/vue'
import { useUpdater } from '@kuaw/updater'

declare const __APP_VERSION__: string
declare const __UPDATE_URL__: string
declare const __UPDATE_PUBKEY__: string
declare const __APP_ID__: string
declare const __PROOF_FILE__: string
declare const __AUTO_UPDATE__: boolean

const ver = typeof __APP_VERSION__ !== 'undefined' ? __APP_VERSION__ : '1.0.0'
const manifestUrl = typeof __UPDATE_URL__ !== 'undefined' ? __UPDATE_URL__ : ''
const publicKey = typeof __UPDATE_PUBKEY__ !== 'undefined' ? __UPDATE_PUBKEY__ : ''
const appId = typeof __APP_ID__ !== 'undefined' ? __APP_ID__ : 'dev.kuaw.selfupdate'
const proofFile = typeof __PROOF_FILE__ !== 'undefined' ? __PROOF_FILE__ : ''
const autoRun = typeof __AUTO_UPDATE__ !== 'undefined' ? __AUTO_UPDATE__ : false

const replacedDone = ref(false)

const updater = useUpdater({
  manifestUrl,
  currentVersion: ver,
  publicKey,
  appId,
  beforeRestart() {
    if (proofFile) {
      fs.writeText(`${proofFile}.before`, `leaving-${ver}`)
    }
  },
})

async function doApplyNoRestart() {
  const ok = await updater.install({ restart: false })
  if (ok) replacedDone.value = true
}

onMounted(() => {
  const exe = getExecutablePath()
  const plat = getPlatformTarget()
  if (proofFile) {
    const oldLeft = exe ? fs.exists(`${exe}.old`) : false
    fs.writeText(proofFile, JSON.stringify({ version: ver, exe, plat, oldLeft }))
  }
  if (autoRun && ver === '1.0.0') {
    setTimeout(() => {
      void updater.updateNow({ restart: true })
    }, 25)
  }
})
</script>

<template>
  <View class="col grow gap-10 p-16 bg-surface">
    <Text class="text-16 bold">应用版本 {{ ver }}</Text>
    <Text class="text-12 text-muted">状态 {{ updater.status.value }}</Text>
    <Text v-if="updater.latest.value?.available" class="text-13 text-accent">
      发现新版本 {{ updater.latest.value.latestVersion }} · {{ updater.latest.value.notes }}
    </Text>
    <Text v-if="updater.progress.value" class="text-12 font-mono">
      进度 {{ updater.progress.value.percent }}% ({{ updater.progress.value.transferredBytes }}/{{ updater.progress.value.totalBytes }})
    </Text>
    <Text v-if="updater.readyToRestart.value" class="text-13 bold">
      已就绪 {{ updater.staged.value?.version }}
    </Text>
    <Text v-if="replacedDone" class="text-13 bold">
      已替换落盘
    </Text>
    <Text v-if="updater.error.value" class="text-12">
      错误 {{ updater.error.value.code }}: {{ updater.error.value.message }}
    </Text>
    <View class="row gap-8">
      <Button @click="updater.check">检查更新</Button>
      <Button @click="updater.download">下载并暂存</Button>
      <Button @click="doApplyNoRestart">替换不重启</Button>
      <Button @click="() => updater.install({ restart: true })">安装并重启</Button>
      <Button @click="updater.cancel">取消下载</Button>
    </View>
  </View>
</template>
