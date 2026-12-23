#!/usr/bin/env node
// Node 24 起能直接跑 .ts，CLI 不用先编译
import { main } from '../src/cli.ts';
main(process.argv.slice(2)).catch(e => { console.error(e.message); process.exitCode = 1; });
