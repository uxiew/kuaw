import { Icon, ScrollView, Text, View } from '@kuaw/vue';
import { formatCurl, type Packet } from './packets';

const HEADERS = [
  ['Accept', 'application/json, text/plain, */*'],
  ['Accept-Encoding', 'gzip, deflate, br, zstd'],
  ['Cache-Control', 'no-cache'],
  ['Connection', 'keep-alive'],
  ['User-Agent', 'kuaw-inspector/1.2 (Native Yoga/QuickJS Microkernel)'],
  ['X-Trace-Protocol', 'KUAW-Wire-v1'],
] as const;

export function PacketDetail(props: {
  packet?: Packet;
  index: number;
  note: string;
  onDismiss?: () => void;
  onCopyCurl?: (p: Packet) => void;
  onExportOne?: (p: Packet) => void;
}) {
  const p = props.packet;
  return (
    <ScrollView
      selectable
      class="col grow gap-8 p-10 border-1 border-line rounded-6 bg-panel"
      onContextmenu={e => {
        e.stopPropagation();
        props.onDismiss?.();
      }}
    >
      {props.note ? (
        <View class="row items-center gap-6 px-8 py-4 rounded-6 bg-control border-1 border-accent">
          <Icon name="check" size={13} class="text-accent" />
          <Text class="text-12 text-accent bold ellipsis">{props.note}</Text>
        </View>
      ) : null}
      {!p ? (
        <View class="col gap-6 p-8 rounded-6 bg-surface border-1 border-line">
          <View class="row items-center gap-6">
            <Icon name="file" size={14} class="text-accent" />
            <Text class="text-13 bold">报文详情面板</Text>
          </View>
          <Text class="text-12 text-muted wrap">点击或右键左侧列表任意一行调出原生菜单（复制 cURL / 导出 JSON）；按住中间分隔条可无延迟拖拽分栏宽度。</Text>
        </View>
      ) : (
        <View class="col gap-8">
          <View class="row items-center justify-between gap-6">
            <Text class="grow text-12 text-muted ellipsis">选中 {p.url}</Text>
            <View class="row items-center gap-6">
              <View class="row items-center gap-4 px-8 h-24 rounded-5 bg-control border-1 border-line" hoverClass="bg-surface border-accent" onClick={() => props.onCopyCurl?.(p)}>
                <Icon name="copy" size={12} class="text-accent" />
                <Text class="text-12">复制 cURL</Text>
              </View>
              <View class="row items-center gap-4 px-8 h-24 rounded-5 bg-control border-1 border-line" hoverClass="bg-surface border-accent" onClick={() => props.onExportOne?.(p)}>
                <Icon name="download" size={12} class="text-accent" />
                <Text class="text-12">导出此条</Text>
              </View>
            </View>
          </View>
          <View class="col gap-4 p-8 rounded-6 bg-surface border-1 border-line" hoverClass="bg-control border-accent">
            <Text class="text-12 bold">概览 #{props.index}</Text>
            <Text class="text-12 text-accent wrap">{p.method} https://{p.url}</Text>
            <Text class={p.status >= 400 ? 'text-12 text-bad bold' : 'text-12 text-ok bold'}>状态 {p.status} · 耗时 {p.ms} ms</Text>
          </View>
          <View class="col gap-4 p-8 rounded-6 bg-surface border-1 border-line" hoverClass="bg-control border-accent">
            <Text class="text-12 bold">请求与响应头</Text>
            {HEADERS.map(([k, v]) => (
              <Text key={k} class="text-12 text-muted wrap">{k}: {v}</Text>
            ))}
          </View>
          <View class="col gap-4 p-8 rounded-6 bg-surface border-1 border-line" hoverClass="bg-control border-accent">
            <Text class="text-12 bold">响应载荷（JSON）</Text>
            <Text class="text-12 wrap">{`{\n  "id": ${p.id},\n  "ok": ${p.status < 400},\n  "status": ${p.status},\n  "latencyMs": ${p.ms},\n  "endpoint": "https://${p.url}"\n}`}</Text>
          </View>
          <View class="col gap-4 p-8 rounded-6 bg-surface border-1 border-line" hoverClass="bg-control border-accent">
            <View class="row items-center gap-4">
              <Icon name="code" size={13} class="text-accent" />
              <Text class="text-12 bold">命令行重放（cURL）</Text>
            </View>
            <Text class="text-12 text-muted wrap">{formatCurl(p)}</Text>
          </View>
        </View>
      )}
    </ScrollView>
  );
}
