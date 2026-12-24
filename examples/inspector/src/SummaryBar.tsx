import { inject } from 'vue';
import { Text, View } from '@kuaw/vue';
import { Sparkline } from '@kuaw/charts';
import { StatusBadge } from './StatusBadge';
import { pausedKey } from './keys';
export function SummaryBar(props: { matched: number; total: number; errors: number; latencies?: readonly number[] }) {
  const paused = inject(pausedKey);
  const percent = props.total ? Math.round((props.matched / props.total) * 100) : 0;
  return (
    <View class="row items-center justify-between gap-12 h-24">
      <View class="row items-center gap-12">
        <Text class="text-12 text-muted">已匹配 {props.matched} / 共 {props.total} 条</Text>
        <StatusBadge label="占比" value={percent} tone={v => (v === 0 ? 'idle' : 'ok')} />
        <StatusBadge label="出错" value={props.errors} tone={v => (v ? 'bad' : 'ok')} />
        {paused?.value && <Text class="text-12 text-warn">已暂停抓包</Text>}
      </View>
      {props.latencies && props.latencies.length > 1 && (
        <View class="row items-center gap-6">
          <Text class="text-11 text-muted">耗时趋势</Text>
          <Sparkline data={props.latencies} width={92} height={18} class="text-accent" ariaLabel="耗时趋势折线" />
        </View>
      )}
    </View>
  );
}
