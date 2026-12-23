// 仓库洁癖：没有 Rust、没有 CommonJS、没有二进制垃圾、所有文档日期不带时区；家目录的 zig 缓存一个字节都没涨。
import { existsSync, readFileSync, readdirSync, statSync } from 'node:fs';
import { homedir } from 'node:os';
import { join, relative } from 'node:path';
import { check, finish, note, ROOT } from './lib.mjs';
const walk = d => readdirSync(d, { withFileTypes: true }).flatMap(e => (e.isDirectory() ? (e.name === '.git' ? [] : walk(join(d, e.name))) : e.isSymbolicLink() ? [] : [join(d, e.name)])), size = fs => fs.reduce((s, f) => s + statSync(f).size, 0);
const all = walk(ROOT), rel = f => relative(ROOT, f), mine = all.filter(f => /^(native|packages|examples|tests|docs)\/|^[^/]+$/.test(rel(f))), code = mine.filter(f => /\.(ts|tsx|mjs|js|vue|json)$/.test(f)), docs = all.filter(f => f.endsWith('.md'));
check('没有未归类顶层目录或散落文件', mine.length === all.length, all.filter(f => !mine.includes(f)).map(rel));
check('没有 Rust / Cargo 文件', !all.some(f => /\.rs$|Cargo\.(toml|lock)$/.test(f)), all.filter(f => /\.rs$|Cargo/.test(f)).map(rel));
check('没有 .cjs，所有 package.json 都是 "type": "module"', !all.some(f => f.endsWith('.cjs')) && all.filter(f => f.endsWith('package.json')).every(f => JSON.parse(readFileSync(f, 'utf8')).type === 'module'));
const word = ['requi', 're\\('].join(''), cjs = code.filter(f => new RegExp(`(^|[^\\w.'"])${word}|\\bmodule\\.exports\\b`, 'm').test(readFileSync(f, 'utf8').replace(/`[^`]*`/g, '').replace(/\/\/.*$/gm, '')) && !f.endsWith('hygiene.mjs')); check('没有 CommonJS 写法', !cjs.length, cjs.map(rel));
const junk = all.filter(f => /\.(o|obj|exe|dll|dylib|pdb|a|node|wasm)$/.test(f) || /(^|\/)\.DS_Store$/.test(rel(f)) || (statSync(f).size > 1 << 20 && !/\.(md|png|jpg|yaml)$/.test(f))); check('没有 .o、.exe、.DS_Store 或大体积二进制', !junk.length, junk.map(rel));
check('没有 node_modules、target、poc', !existsSync(join(ROOT, 'node_modules')) && !existsSync(join(ROOT, 'poc')) && !readdirSync(join(ROOT, 'packages')).some(p => existsSync(join(ROOT, 'packages', p, 'node_modules'))) && !all.some(f => /(^|\/)(node_modules|target|poc)\//.test(rel(f))));
const tz = docs.filter(f => /\d{4}-\d{2}-\d{2}[T ]\d{2}:\d{2}|(UTC|GMT|JST|CST)[+-]?\d*|[+-]\d{2}:\d{2}/.test(readFileSync(f, 'utf8'))); check('全部 Markdown 文档日期不带时间和时区', !tz.length, tz.map(rel));
note(`正式仓库 ${all.length} 个文件 ${(size(all) / 1024).toFixed(0)} KB（含 README.md 与 docs/）`);
const zig = join(homedir(), '.cache/zig'), now = existsSync(zig) ? size(walk(zig)) : 0, base = process.env.KUAW_ZIG_BASE; if (base) check(`~/.cache/zig 增长 0 字节`, now === +base, `${base} → ${now}`); else note(`~/.cache/zig 现在 ${now} 字节（没给基线，用 KUAW_ZIG_BASE 传）`);
finish();
