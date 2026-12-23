import type { InjectionKey, Ref } from 'vue';

export const pausedKey: InjectionKey<Ref<boolean>> = Symbol('paused');
