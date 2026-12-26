import { computed, defineComponent, type PropType } from 'vue';
import { highlightCode, highlightMatches, MAX_RICH_TEXT_CHARS, RichText, ScrollView, Text, View, type SpanRange } from '@kuaw/vue';
import type { TrafficEntry } from './types.ts';

export interface HarViewProps {
  entry?: TrafficEntry;
  keyword: string;
  fontSize: number;
}

export const HarView = defineComponent({
  name: 'HarView',
  props: {
    entry: { type: Object as PropType<TrafficEntry>, default: undefined },
    keyword: { type: String, required: true },
    fontSize: { type: Number, required: true },
  },
  setup(p) {
    const headText = computed(() => {
      const e = p.entry;
      return e ? `${e.method} ${e.path} HTTP/1.1\nHost: ${e.host}\n${e.reqHeaders}` : '';
    });
    const headSpans = computed<SpanRange[]>(() => {
      const t = headText.value;
      if (!t) return [];
      return [
        ...highlightCode(t, 'http'),
        ...(p.keyword ? highlightMatches(t, p.keyword) : []),
      ];
    });
    const bodyText = computed(() => p.entry?.resBody ?? '');
    const bodySpans = computed<SpanRange[]>(() => {
      const raw = bodyText.value;
      if (!raw) return [];
      const vis = raw.length > MAX_RICH_TEXT_CHARS ? raw.slice(0, MAX_RICH_TEXT_CHARS + 16) : raw;
      return [
        ...highlightCode(vis, 'json', undefined, { maxSpans: 16384 }),
        ...(p.keyword ? highlightMatches(vis, p.keyword, undefined, { maxMatches: 4096 }) : []),
      ];
    });

    return () => {
      const e = p.entry;
      if (!e) {
        return (
          <View class="col grow items-center justify-center p-12 rounded-6 border-1 border-line bg-panel">
            <Text class="text-12 text-muted">未选中抓包记录</Text>
          </View>
        );
      }
      return (
        <ScrollView selectable class="col grow gap-8 p-10 rounded-6 border-1 border-line bg-panel">
          <View class="row items-center justify-between gap-8">
            <Text class="text-13 bold">{`#${e.id} ${e.method} ${e.host}${e.path}`}</Text>
            <Text class={e.status >= 400 ? 'text-12 text-bad bold' : 'text-12 text-ok'}>
              {`HTTP ${e.status} · ${e.ms} ms · 字号 ${p.fontSize}px`}
            </Text>
          </View>
          {e.matchedRule ? <Text class="text-11 text-accent">{`命中规则：${e.matchedRule}`}</Text> : null}
          <Text class="text-11 text-muted bold">请求报文头（可划词 Mod+C）</Text>
          <RichText
            selectable
            class="font-mono p-8 rounded-5 bg-surface border-1 border-line wrap"
            style={{ fontSize: p.fontSize }}
            text={headText.value}
            spans={headSpans.value}
          />
          <Text class="text-11 text-muted bold">{`响应载荷（${e.resBody.length} 字符，分段 ${bodySpans.value.length}）`}</Text>
          <RichText
            selectable
            class="font-mono p-8 rounded-5 bg-surface border-1 border-line wrap"
            style={{ fontSize: p.fontSize }}
            text={e.resBody}
            spans={bodySpans.value}
          />
        </ScrollView>
      );
    };
  },
});
