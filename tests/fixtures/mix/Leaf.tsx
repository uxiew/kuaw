import { inject, type Ref } from 'vue';
import { Button } from '@kuaw/vue';
import { useCount } from './store';

export function Leaf(p: { from: string }, { emit }: { emit: (e: 'poke', from: string) => void }) {
  const s = useCount(), theme = inject<Ref<string>>('theme')!;
  return <Button onClick={() => { s.add(); emit('poke', p.from); }}>{p.from} ({s.n}) {theme.value}</Button>;
}
Leaf.props = ['from'];
Leaf.emits = ['poke'];
