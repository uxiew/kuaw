import { Text, View } from '@kuaw/vue';

/** 泛型徽标：值是什么类型，tone 收到的就是什么类型 */
export function StatusBadge<T extends string | number>(props: { value: T; label?: string; tone: (v: T) => 'ok' | 'bad' | 'idle' }) {
  const tone = props.tone(props.value), color = { ok: 'text-ok', bad: 'text-bad', idle: 'text-muted' }[tone];
  return (
    <View class="row items-center gap-4 px-8 h-22 rounded-11 bg-control border-1 border-line">
      {props.label && <Text class="text-12 text-muted">{props.label}</Text>}
      <Text class={['text-12 bold', color]}>{props.value}</Text>
    </View>
  );
}
