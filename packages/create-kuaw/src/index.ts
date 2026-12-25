// npm create kuaw@latest <目录>：不用克隆 kuaw 仓库，生成一个能直接 npm install 的独立项目。
// 模板和 kuaw init 是同一份，发包时由 kuaw npm-pack 打进 dist，所以这个包没有任何依赖。
import { readFileSync } from 'node:fs';
import { relative } from 'node:path';
import { parseArgs } from 'node:util';
import { initProject } from '../../cli/src/init.ts';

const HELP = '用法：npm create kuaw@latest <目录> -- [--title 窗口标题]';

export function main(argv: string[]): void {
  const { values: v, positionals: [dir] } = parseArgs({ args: argv, allowPositionals: true, options: { title: { type: 'string' }, version: { type: 'boolean', short: 'v' }, help: { type: 'boolean', short: 'h' } } });
  const { version } = JSON.parse(readFileSync(new URL('../package.json', import.meta.url), 'utf8'));
  if (v.version) return console.log(version);
  if (v.help) return console.log(HELP);
  if (!dir) throw Error(`要给一个目录名。\n${HELP}`);
  const r = initProject({ dir, title: v.title, version });
  const cd = relative(process.cwd(), r.dir);
  console.log(`已生成 ${r.dir}（${r.files.length} 个文件）。接下来：${cd ? `\n  cd ${cd}` : ''}\n  npm install\n  npm run dev      打开窗口，改代码立刻生效\n  npm run pack     打成单文件程序，不需要 C 编译器`);
}
