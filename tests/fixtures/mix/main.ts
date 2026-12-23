import { createApp } from '@kuaw/vue';
import { createPinia } from 'pinia';
import App from './App.tsx';

createApp(App).use(createPinia()).mount();
