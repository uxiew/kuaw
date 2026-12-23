import { defineComponent, onMounted, ref } from 'vue';
import { Text, View } from '@kuaw/vue';
import Box from './kids/Box.vue';
import Scoped from './kids/Scoped.vue';

const Plus = (p: { n: number }, { slots }: any) => <View>{slots.default?.()}<Text>+{p.n}</Text></View>;
export default defineComponent(() => {
  const n = ref(0);
  onMounted(() => { n.value = 3; });
  return () => (
    <View>
      散在容器里的 {n.value}
      <Box><Plus n={n.value}><Text>插槽</Text></Plus></Box>
      <Scoped>{{ item: ({ x }: { x: number }) => <Text>{x === 7 && n.value === 3 ? 'OK' : 'NO'}</Text> }}</Scoped>
    </View>
  );
});
