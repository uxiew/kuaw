# @kuaw/kuav-target

让 kuav 写的组件能在 kuaw 里跑：把 `.vue` 提前编译成内核指令，运行时不再比对整棵界面。**所有应用共用这一份，不要拷进应用里。**

## 怎么用

把 kuav 仓库放到 kuaw 旁边，在 kuav 里跑一次 `pnpm build`，然后：

```bash
node <kuaw>/packages/kuav-target/src/sync.mjs <放 .vue 的目录> <输出目录>
```

产物要提交进应用仓库，这样别人出包时不需要 kuav。加 `--check` 只检查产物是不是最新的；加 `--ui badge,kbd` 另外带上 `@kuav/ui` 里的组件。

在普通 Vue 页面里这样接：

```ts
import { kuavWrapper } from './generated/vue.ts';
import * as rt from './generated/runtime.mjs';
import { mountAppList } from './generated/index.mjs';
export const AppList = kuavWrapper(rt)<{ rows: readonly Row[]; onPick?: (r: Row) => void }>(mountAppList, 'AppList');
```

## 写法

- **颜色**用 `var(--ui-line, #e2e8f0)`，就是 kuaw 主题里的 `line`，深浅色自动跟着换。
- **读屏**用 `role`、`aria-label`、`aria-hidden`，图片还认 `alt`，和 `@kuaw/vue` 一样。
- **按下变色**写在 `<style>` 里的 `:active`，不是 `active-class`。两处能点的元素平时长得一模一样、却只有一处写了 `:active` 时，编译会报错：中间表示里分不出是哪一处。
- **还不支持动态 `:style`**，会提醒但不会生效。颜色有限几种就写成几个 class 来切；宽度要跟着数据走的（如进度条）先用普通 `.vue`。

## 什么时候用

同一个列表，200 行、每行 8 个节点，跑在和正式包一样的 QuickJS 里（`pnpm bench`，看比例，绝对值跟机器走）：

| 写法 | 首次显示 | 全部换数据 | 改一行 |
| --- | --- | --- | --- |
| 手写 `h()`（`@kuaw/ui` 现在的写法） | 27.7 ms | 16.2 ms | 1.6 ms |
| 普通 `.vue` | 14.0 ms | 7.3 ms | 1.5 ms |
| 在 Vue 的 `v-for` 里逐行包 kuav 组件 | 23.5 ms | 10.4 ms | 1.6 ms |
| 整块 kuav，每行是一个 kuav 子组件 | 5.6 ms | 2.9 ms | 0.7 ms |
| 整块 kuav，行直接写在列表里 | **2.4 ms** | **1.6 ms** | **0.5 ms** |

行里有 `v-if`、嵌套的 `v-for` 时差距会小一些。实例：Duxe 的应用列表，每行有图标、几个标签，180 行，切到这个分类的脚本耗时从 90 ms 降到 24 ms，其中 36 ms 是顺手把排序挪出了筛选。

- **整块的东西用**：长列表、表格、频繁刷新的面板。
- **别在 Vue 的 `v-for` 里逐行包 kuav 组件**：慢在每行都要跨一次 Vue 和 kuav，比直接写 `.vue` 还慢。整块放进 kuav，里面再拆 kuav 子组件就没有这份开销。
- **几百行以上先考虑 `<VirtualList>`**：只画看得见的十几行。
