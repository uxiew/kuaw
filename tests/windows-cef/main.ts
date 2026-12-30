import { createApp } from '@kuaw/vue';
import Bench from '../fixtures/webview-sidecar/Bench.vue';
import Check from './Check.vue';

declare const kuaw: { getEnv(k: string): string };
createApp(kuaw.getEnv('KUAW_CHECK_PAGE') === 'bench' ? Bench : Check).mount(); // bench 就是 m32 那份业务页面，三个平台跑同一份
