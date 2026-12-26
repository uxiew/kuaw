import { WebView, type WebViewErrorEvent, type WebViewLoadEvent } from '@kuaw/vue';

export interface PreviewCardProps {
  html: string;
  onReady?: (title: string) => void;
}

export function PreviewCard(props: PreviewCardProps) {
  const handleLoad = (ev: WebViewLoadEvent) => {
    props.onReady?.(ev.title);
  };
  const handleErr = (_ev: WebViewErrorEvent) => {};
  return (
    <WebView
      class="grow rounded-6 border-1 border-line"
      html={props.html}
      onLoad={handleLoad}
      onError={handleErr}
      onMessage={(data, ev) => {
        const _check: [string, number] = [data, ev.nodeId];
        void _check;
      }}
      onTitleChange={(title) => {
        const _t: string = title;
        void _t;
      }}
    />
  );
}
