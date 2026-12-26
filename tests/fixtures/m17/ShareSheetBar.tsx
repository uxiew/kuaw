import { defineComponent, ref, type PropType } from 'vue';
import { Button, share, Text, useAppLifecycle, useViewport, View, type ShareResult } from '@kuaw/vue';

export const ShareSheetBar = defineComponent({
  name: 'ShareSheetBar',
  props: {
    reportTitle: { type: String, required: true },
    reportBody: { type: String, required: true },
    attachments: { type: Array as PropType<readonly string[]>, default: () => [] },
  },
  setup(props) {
    const vp = useViewport();
    const life = useAppLifecycle();
    const lastResult = ref<ShareResult>({ shared: false, activity: 'idle' });

    async function triggerShare() {
      lastResult.value = await share({
        title: props.reportTitle,
        text: props.reportBody,
        files: props.attachments,
        anchor: { x: 180, y: 42 },
      });
    }

    return () => (
      <View class="row items-center justify-between gap-8 px-12 py-8 bg-#f8fafc border-1 border-#cbd5e1 rounded-6">
        <Text class="text-12 text-#334155">
          {`LIFE:${life.state}|BG:${life.backgroundCount}|MEM:${life.memoryWarnings}|KB:${vp.keyboardOpen ? Math.round(vp.keyboardHeight) : 0}`}
        </Text>
        <Text class="text-12 text-#0f172a">
          {`SHARE:${lastResult.value.shared}:${lastResult.value.activity || 'none'}`}
        </Text>
        <Button class="px-10 py-6 rounded-6 bg-#2563eb text-#ffffff text-12 bold" onClick={() => { void triggerShare(); }}>
          系统分享
        </Button>
      </View>
    );
  },
});
