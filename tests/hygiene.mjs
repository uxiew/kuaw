// 仓库洁癖：没有 Rust、没有 CommonJS、没有二进制垃圾、没有受 Git 追踪的 node_modules/target/poc、所有文档日期不带时区；家目录的 zig 缓存一个字节都没涨。
import { execFileSync } from 'node:child_process';
import { existsSync, readFileSync, readdirSync, statSync } from 'node:fs';
import { homedir } from 'node:os';
import { join, relative } from 'node:path';
import { check, finish, note, ROOT } from './lib.mjs';
const skipRootDir = (d, name) => d === ROOT && (name === '.gld' || name === '.idea' || name === '.vscode');
const walk = d => readdirSync(d, { withFileTypes: true }).flatMap(e => (e.isDirectory() ? (e.name === '.git' || e.name === 'node_modules' || skipRootDir(d, e.name) ? [] : walk(join(d, e.name))) : e.isSymbolicLink() ? [] : [join(d, e.name)])), size = fs => fs.reduce((s, f) => s + statSync(f).size, 0);
const all = walk(ROOT), rel = f => relative(ROOT, f), mine = all.filter(f => /^(\.github|native|packages|examples|tests|docs)\/|^[^/]+$/.test(rel(f))), code = mine.filter(f => /\.(ts|tsx|mjs|js|vue|json)$/.test(f)), docs = all.filter(f => f.endsWith('.md'));
const tracked = execFileSync('git', ['ls-files'], { cwd: ROOT, encoding: 'utf8' }).split('\n').filter(Boolean);
check('没有未归类顶层目录或散落文件', mine.length === all.length, all.filter(f => !mine.includes(f)).map(rel));
check('没有 Rust / Cargo 文件', !all.some(f => /\.rs$|Cargo\.(toml|lock)$/.test(f)), all.filter(f => /\.rs$|Cargo/.test(f)).map(rel));
check('没有 .cjs，所有 package.json 都是 "type": "module"', !all.some(f => f.endsWith('.cjs')) && all.filter(f => f.endsWith('package.json')).every(f => JSON.parse(readFileSync(f, 'utf8')).type === 'module'));
const word = ['requi', 're\\('].join(''), cjs = code.filter(f => new RegExp(`(^|[^\\w.'"])${word}|\\bmodule\\.exports\\b`, 'm').test(readFileSync(f, 'utf8').replace(/`[^`]*`/g, '').replace(/\/\/.*$/gm, '')) && !f.endsWith('hygiene.mjs')); check('没有 CommonJS 写法', !cjs.length, cjs.map(rel));
const junk = all.filter(f => /\.(o|obj|exe|dll|dylib|pdb|a|node|wasm)$/.test(f) || /(^|\/)\.DS_Store$/.test(rel(f)) || (statSync(f).size > 1 << 20 && !/\.(md|png|jpg|yaml)$/.test(f))); check('没有 .o、.exe、.DS_Store 或大体积二进制', !junk.length, junk.map(rel));
const badTracked = tracked.filter(f => /(^|\/)(node_modules|target|poc)\//.test(f));
check('没有 target、poc 或被 Git 追踪的 node_modules', !existsSync(join(ROOT, 'poc')) && !existsSync(join(ROOT, 'target')) && !badTracked.length && !all.some(f => /(^|\/)(target|poc)\//.test(rel(f))), badTracked);
// CI 用 --frozen-lockfile 安装，新增的包没进锁文件的话三个平台全都装不上；本机平时不带这个参数，看不出来
const lock = readFileSync(join(ROOT, 'pnpm-lock.yaml'), 'utf8'), unlocked = ['packages', 'examples'].flatMap(d => readdirSync(join(ROOT, d)).filter(n => existsSync(join(ROOT, d, n, 'package.json')) && !lock.includes(`\n  ${d}/${n}:`)).map(n => `${d}/${n}`));
check('工作区的包全都在 pnpm-lock.yaml 里', !unlocked.length, unlocked);
const nonAscii = all.map(rel).filter(p => /[^\x20-\x7e]/.test(p));
check('全部受管文件路径均为跨平台安全 ASCII 命名（零八进制转义风险）', !nonAscii.length, nonAscii);
const tz = docs.filter(f => /\d{4}-\d{2}-\d{2}[T ]\d{2}:\d{2}|(UTC|GMT|JST|CST)[+-]?\d*|[+-]\d{2}:\d{2}/.test(readFileSync(f, 'utf8'))); check('全部 Markdown 文档日期不带时间和时区', !tz.length, tz.map(rel));
// 系统区域是德语、法语时 C 库会把 1.5 写成 1,5、读成 1。%.0f 没有小数点，不受影响；报错只给人看，也放过；自检里 st_check 的说明在引号里，写成逗号也不坏
const floaty = mine.filter(f => /^native\/(core|platform|ext|js)\/.*\.(c|h|m|cpp)$/.test(rel(f)) && !/core\/num\.c$/.test(f)).flatMap(f => readFileSync(f, 'utf8').split('\n').flatMap((l, i) => (/%(\.[1-9]\d*|\.\*)?l?[fgeE][^\w]|\b(strto[df]|atof)\(/.test(l.replace(/\/\/ .*$/, '')) && !/st_check\(|stderr|sqlite3_snprintf\(|hygiene:ok/.test(l) ? [`${rel(f)}:${i + 1}`] : [])));
check('原生代码收发小数都走 core/num.c，不用跟着系统区域变的 printf / sscanf / strtod', !floaty.length, floaty);
note(`正式仓库 ${all.length} 个文件 ${(size(all) / 1024).toFixed(0)} KB（含 README.md 与 docs/）`);
const zig = join(homedir(), '.cache/zig'), now = existsSync(zig) ? size(walk(zig)) : 0, base = process.env.KUAW_ZIG_BASE; if (base) check(`~/.cache/zig 增长 0 字节`, now === +base, `${base} → ${now}`); else note(`~/.cache/zig 现在 ${now} 字节（没给基线，用 KUAW_ZIG_BASE 传）`);
finish();
