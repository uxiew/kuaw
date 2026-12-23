import { defineStore } from 'pinia';
export const useCount = defineStore('count', { state: () => ({ n: 0 }), actions: { add() { this.n++; } } });
