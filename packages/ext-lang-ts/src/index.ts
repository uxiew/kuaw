// @kuaw-ext/lang-ts：按需拆分的独立 Tree-sitter TypeScript 语法包。
// 通过 dladdr / GetModuleFileNameW 自定位已提取或已签名的动态库路径，并挂载至 @kuaw-ext/editor。
import { callExtensionSync, hasExtension } from '@kuaw/runtime';

export interface GrammarLibraryInfo {
  readonly language: 'typescript';
  readonly symbol: 'tree_sitter_typescript';
  readonly libraryPath: string;
}

export interface GrammarLoadResult {
  readonly ok: boolean;
  readonly cached?: boolean;
  readonly abi?: number;
  readonly symbols?: number;
}

/** 查询当前进程内已加载的 @kuaw-ext/lang-ts 原生语法库绝对路径与导出符号 */
export function getTypeScriptGrammarInfo(): GrammarLibraryInfo {
  const r = callExtensionSync('lang_ts', 'info');
  return JSON.parse(r.text) as GrammarLibraryInfo;
}

/** 将 TypeScript 语法表注册到 @kuaw-ext/editor（支持幂等重复调用） */
export function registerTypeScriptGrammar(aliasLanguage = 'typescript'): GrammarLoadResult {
  if (!hasExtension('editor')) {
    throw Error('注册 TypeScript 语法前需先安装并加载 @kuaw-ext/editor 插件');
  }
  const info = getTypeScriptGrammarInfo();
  if (!info.libraryPath) {
    throw Error('@kuaw-ext/lang-ts 未能定位自身动态库路径');
  }
  const r = callExtensionSync(
    'editor',
    'loadGrammar',
    JSON.stringify({
      language: aliasLanguage,
      libraryPath: info.libraryPath,
      symbol: info.symbol,
    }),
  );
  return JSON.parse(r.text) as GrammarLoadResult;
}
