// 把 kuav 编译出来的中间表示变成 kuaw 内核的指令：静态结构收成一份蓝图，样式提前编成 48 字节，动的地方各挂一个监听。
// Kex、Duxe 这些应用都用这一份，别再往应用里拷：以前各有一份，kuav 修过的列表更新错误这边就没跟上。

import { encodeStyleTableForKuaw } from './kstyle-encoder.mjs';

const KOP = { CREATE: 1, STYLE: 2, INSERT: 3, REMOVE: 5, HOVER: 16, IMAGE: 21 };
const KKIND = { BOX: 0, TEXT: 1, INPUT: 3, VLIST: 4, SCROLL: 5, IMAGE: 8 };
const KFLAG = {
  CLICK: 1 << 16, HIDE: 2 << 16, CTX: 8 << 16, PASS: 16 << 16,
  MULTI: 32 << 16, FLOAT: 64 << 16, SELECT: 256 << 16,
};
const KSLOT_STATIC = 4;

const toPascalIdent = name => {
  const clean = String(name).replace(/[^A-Za-z0-9_$]/g, '');
  return clean ? clean[0].toUpperCase() + clean.slice(1) : 'Component';
};

function mapPrimitiveToKuawKind(kind) {
  switch (kind) {
    case 'View':
    case 'Overlay': return KKIND.BOX;
    case 'Text':
    case 'Span': return KKIND.TEXT;
    case 'Input': return KKIND.INPUT;
    case 'VirtualList': return KKIND.VLIST;
    case 'ScrollView': return KKIND.SCROLL;
    case 'Image': return KKIND.IMAGE;
    default: return KKIND.BOX;
  }
}

function computeStaticNodeFlags(node, hasPressListener, hasContextListener) {
  let flags = 0;
  const attrs = node.staticAttrs ?? {};
  if (hasPressListener) flags |= KFLAG.CLICK;
  if (hasContextListener) flags |= KFLAG.CTX;
  if (node.kind === 'Overlay') {
    flags |= KFLAG.FLOAT;
    if (String(attrs.mode ?? 'modal') !== 'popover') flags |= KFLAG.CLICK;
  }
  if (attrs.selectable) flags |= KFLAG.SELECT;
  if (node.kind === 'Input') {
    if (attrs.password) flags |= KFLAG.PASS;
    if (attrs.multiline) flags |= KFLAG.MULTI;
  }
  return flags;
}

function canUseNativeDefBp(bp) {
  if (bp.nodes.length < 1 || bp.nodes.length > 256) return false;
  for (let i = 0; i < bp.nodes.length; i++) {
    const n = bp.nodes[i];
    if (mapPrimitiveToKuawKind(n.kind) > KKIND.VLIST) return false;
    if (i > 0) {
      const pIdx = n.parentId;
      if (pIdx < 0 || pIdx >= i || mapPrimitiveToKuawKind(bp.nodes[pIdx].kind) !== KKIND.BOX) return false;
    }
  }
  return true;
}

function unwrapPropDefaultFactory(defaultExpr, tsType) {
  const d = String(defaultExpr).trim();
  const isFnProp = /=>|\bFunction\b/i.test(String(tsType));
  return !isFnProp && /^\(\s*\)\s*=>/.test(d) ? `(${d})()` : d;
}

function buildPropsDefaultsCode(ir) {
  const entries = ir.props
    .filter(p => p.defaultExpr !== undefined)
    .map(p => `${JSON.stringify(p.name)}: ${unwrapPropDefaultFactory(p.defaultExpr, p.tsType)}`);
  return entries.length === 0
    ? '  const props = rawProps;'
    : `  const props = withPropDefaults(rawProps, { ${entries.join(', ')} });`;
}

function emitSetupBindingsCode(ir, extractSetupAstBindings) {
  const extracted = extractSetupAstBindings(ir);
  const lines = [];
  const declaredNames = new Set([
    ...ir.setupScript.signals,
    ...ir.setupScript.computeds,
    ...extracted.constants.map(c => c.name),
    ...extracted.functions.map(f => f.name),
    ...(ir.setupScript.injects ?? []).map(i => i.localName),
  ]);
  if (!declaredNames.has('slots')) lines.push('  const slots = __slots;');
  if (!declaredNames.has('toRef') && /\btoRef\s*\(/.test(ir.setupScript.code)) {
    lines.push("  const toRef = (o, k) => ({ get value() { return typeof o === 'function' ? o() : k ? o?.[k] : o?.value ?? o; } });");
  }
  for (const inj of ir.setupScript.injects ?? []) {
    lines.push(`  const ${inj.localName} = inject(${inj.keyExpr}, ${inj.defaultExpr ?? 'undefined'});`);
  }
  for (const decl of extracted.orderedDecls) {
    if (decl.kind === 'constant') {
      lines.push(`  const ${decl.name} = ${decl.initCode};`);
    } else if (decl.kind === 'signal') {
      const s = decl.name;
      const model = extracted.signalModels.get(s);
      if (model) {
        const modelDef = model.defaultExpr !== undefined ? unwrapPropDefaultFactory(model.defaultExpr, model.tsType) : 'undefined';
        lines.push(
          `  const ${s} = (() => {`,
          `    let _prev = rawProps[${JSON.stringify(model.name)}];`,
          `    const _inner = shallowRef(_prev !== undefined ? _prev : (${modelDef}));`,
          `    effect(() => { const _cur = rawProps[${JSON.stringify(model.name)}]; if (_cur !== _prev) { _prev = _cur; if (_cur !== undefined) _inner.value = _cur; } });`,
          `    return {`,
          `      get value() { return _inner.value; },`,
          `      set value(v) { _inner.value = v; rawProps[${JSON.stringify('onUpdate:' + model.name)}]?.(v); }`,
          `    };`,
          `  })();`,
        );
      } else {
        lines.push(`  const ${s} = shallowRef(${extracted.signalInits.get(s) ?? 'null'});`);
      }
    } else {
      lines.push(`  const ${decl.name} = computed(${extracted.computedGetters.get(decl.name) ?? '() => null'});`);
    }
  }
  for (const prov of ir.setupScript.provides ?? []) {
    lines.push(`  provide(${prov.keyExpr}, ${prov.valueExpr});`);
  }
  for (const fn of extracted.functions) {
    lines.push(`  ${fn.async ? 'async ' : ''}function ${fn.name}(${fn.paramsCode}) ${fn.bodyCode}`);
  }
  return lines.join('\n');
}

/** 一个组件里所有写在模板上的节点，连同它们的事件和动态绑定 */
function* eachNode(block, blueprints, indexBlockOperations) {
  if (!block) return;
  const { initByTarget, reactiveByTarget } = indexBlockOperations(block);
  for (const e of block.roots) {
    if (e.kind === 'blueprint') {
      for (const [i, n] of (blueprints.get(e.blueprintId)?.nodes ?? []).entries()) {
        const ref = `${e.instanceVar}:${i}`;
        yield { n, listens: initByTarget.get(ref) ?? [], binds: reactiveByTarget.get(ref) ?? [] };
      }
    }
    for (const b of [e.positive, e.negative, e.body, e.fallback, ...Object.values(e.slots ?? {}).map(x => x.block)]) yield* eachNode(b, blueprints, indexBlockOperations);
  }
}
const clickable = listens => listens.some(o => o.type === 'listen' && (o.event === 'press' || o.event === 'contextMenu'));

/**
 * 只写了 :active、没有动态 class 的节点该用哪组样式：基础样式编号 → 样式组。
 * 中间表示没记这层关系，只能按基础样式对。两个能点的节点长得一样、却只有一个写了 :active 时分不清，
 * 这时报错，不能猜：猜错了就是点这个、那个变色。
 */
function pressGroups(ir, indexBlockOperations) {
  const groups = new Map(), have = new Map(), used = new Map(), count = (m, k) => m.set(k, (m.get(k) ?? 0) + 1);
  for (const g of ir.styles.variantGroups) {
    if (!g.states?.active || g.rules.length) continue;
    const hit = groups.get(g.baseStyleId);
    if (hit && JSON.stringify(hit.states.active) !== JSON.stringify(g.states.active)) throw Error(`${ir.name}：有两处元素平时长得一样、按下的颜色却不同，编译时分不清。给其中一处加点不同的样式`);
    groups.set(g.baseStyleId, g);
    count(have, g.baseStyleId);
  }
  if (!groups.size) return groups;
  for (const { n, listens, binds } of eachNode(ir.rootBlock, new Map(ir.blueprints.map(b => [b.id, b])), indexBlockOperations)) {
    if (groups.has(n.baseStyleId) && clickable(listens) && !binds.some(o => o.type === 'setStyleMask')) count(used, n.baseStyleId);
  }
  for (const [k, c] of used) if (c > have.get(k)) throw Error(`${ir.name}：有两处能点的元素平时长得一样，只有一处写了 :active，编译时分不清。给另一处也写上 :active，或者加点不同的样式`);
  return groups;
}

/** onWarn：遇到这个目标还做不到的写法时叫一声。以前是悄悄忽略，界面少了东西还以为是数据不对 */
export function createKuawTargetAdapter({ defineKuavTarget, extractSetupAstBindings, indexBlockOperations, substituteInlineProps, createRowScope, trackRowReads, onWarn = () => {} }) {
  return defineKuavTarget({
    name: 'kuaw',
    fileExtension: '.mjs',
    defaultRuntimeImport: './runtime.mjs',
    emitComponent(ir, targetCtx) {
      const compIdent = toPascalIdent(ir.name);
      const exportName = `mount${compIdent}`;
      const runtimeImport = targetCtx.runtimeImport ?? './runtime.mjs';

      const styleVarByComp = new Map();
      const styleDecls = [];
      const bpLazyLines = [];
      const externalChildImports = new Map();
      let bpDeclCounter = 0;
      let localVarSeq = 0;

      const ensureCompStyleVar = targetIr => {
        const hit = styleVarByComp.get(targetIr.name);
        if (hit) return hit;
        const varName = `__ST_${styleVarByComp.size}`;
        styleVarByComp.set(targetIr.name, varName);
        const encoded = encodeStyleTableForKuaw(targetIr.styles);
        styleDecls.push(
          `const ${varName} = /* @__PURE__ */ createStyleTableRuntime(${JSON.stringify(encoded.statics)}, ${JSON.stringify(encoded.groups)});`,
        );
        return varName;
      };

      ensureCompStyleVar(ir);

      const pressByComp = new Map();
      const pressOf = compIr => pressByComp.get(compIr) ?? pressByComp.set(compIr, pressGroups(compIr, indexBlockOperations)).get(compIr);
      /** 会重算的表达式：内联组件的 props 换成实参，用到循环变量的跟着那一行更新。事件处理函数不用，它执行时读到的本来就是当前值 */
      const read = (expr, ctx) => trackRowReads(substituteInlineProps(expr, ctx.propSubst), ctx.rows);

      /** 组件最外层有作用域，里面的监听跟着它一起停。v-if、v-for 的内容没有：一行套一层的话，拆一两百行光停作用域就要十毫秒，所以各自记下来自己停 */
      const own = (ctx, call) => (ctx.scoped ? `  ${call};` : `  __disposers.push(${call});`);
      /**
       * 一个会变的值：变了才发 send。列表的行里一块共用一个监听，别处各用各的。
       * 一行的东西都跟着同一条数据变，分开监听没有好处，反而一两百行就是几千个互相引用的小对象，QuickJS 回收时要整堆扫，拆列表比建还慢。
       */
      const bind = (ctx, stmts, value, send) => {
        if (ctx.binds) { const at = `__l[${ctx.binds.length}]`; ctx.binds.push(`    if ((__t = ${value}) !== ${at}) { ${at} = __t; ${send('__t')}; }`); } else stmts.push(own(ctx, `bindValue(() => ${value}, __t => { ${send('__t')}; })`));
      };
      const emitNodeInitAndEffects = (n, nodeIdExpr, staticFlags, iOps, rOps, ctx, stmts) => {
        const attrs = n.staticAttrs ?? {};
        const maskOp = rOps.find(o => o.type === 'setStyleMask');
        const pressGroup = maskOp ? ctx.compIr.styles.variantGroups[maskOp.variantGroupId] : clickable(iOps) ? pressOf(ctx.compIr).get(n.baseStyleId) : undefined;
        const hover = n.hoverStyleId !== undefined ? `${ctx.styleVar}.sid(${n.hoverStyleId})` : '0';
        if (pressGroup?.states?.active) {
          const both = mask => `((${hover} | ${ctx.styleVar}.variantSid(${pressGroup.groupId}, ${mask}, true) << 16) >>> 0)`;
          if (maskOp) bind(ctx, stmts, both(`(${read(maskOp.maskExpr, ctx)}) | 0`), v => `kBatch.op(${KOP.HOVER}, ${nodeIdExpr}, ${v})`);
          else stmts.push(`  kBatch.op(${KOP.HOVER}, ${nodeIdExpr}, ${both(0)});`);
        } else if (hover !== '0') {
          stmts.push(`  kBatch.op(${KOP.HOVER}, ${nodeIdExpr}, ${hover});`);
        }
        if (attrs.activeClass !== undefined) onWarn(`${ctx.compIr.name}：active-class="${attrs.activeClass}" 不起作用，改在 <style> 里写 :active`);

        // 读屏：写死的直接发，会变的挂监听
        const bound = key => rOps.find(o => o.type === 'setProp' && o.key === key);
        const val = key => (bound(key) ? read(bound(key).expr, ctx) : attrs[key] !== undefined ? JSON.stringify(attrs[key]) : undefined);
        const aria = [val('role'), val('ariaLabel') ?? (n.kind === 'Image' ? val('alt') : undefined), val('ariaHidden')];
        if (aria.some(v => v !== undefined)) {
          const live = ['role', 'ariaLabel', 'ariaHidden', 'alt'].some(bound);
          if (live) bind(ctx, stmts, `axKey(${aria.map(v => `(${v})`).join(', ')})`, v => `sendAria(${nodeIdExpr}, ${v})`);
          else stmts.push(`  sendAria(${nodeIdExpr}, axKey(${aria.map(String).join(', ')}));`);
        }
        if (n.kind === 'Input') {
          if (attrs.placeholder !== undefined) stmts.push(`  kBatch.hint(${nodeIdExpr}, ${JSON.stringify(String(attrs.placeholder))});`);
          if (attrs.value !== undefined) stmts.push(`  setKuawInputValue(${nodeIdExpr}, ${JSON.stringify(String(attrs.value))});`);
        } else if (n.kind === 'Image' && attrs.src !== undefined) {
          const fitNum = attrs.fit === 'cover' ? 1 : attrs.fit === 'fill' ? 2 : 0;
          const iw = Number(attrs.intrinsicWidth ?? 0) || 0;
          const ih = Number(attrs.intrinsicHeight ?? 0) || 0;
          stmts.push(`  kBatch.words(${KOP.IMAGE}, [${nodeIdExpr}, ${fitNum}, f32Bits(${iw}), f32Bits(${ih}), ${JSON.stringify(String(attrs.src))}]);`);
        }

        let overlayEscArg = '';
        if (n.kind === 'Overlay') {
          const openChangeOp = iOps.find(o => o.type === 'listen' && o.event === 'openChange');
          if (openChangeOp && attrs.closeOnEscape !== false) {
            const mapped = substituteInlineProps(openChangeOp.handlerExpr, ctx.propSubst);
            const body = /^[A-Za-z_$][\w$]*$/.test(mapped) ? `${mapped}($event)` : mapped;
            overlayEscArg = `, () => { const $event = { open: false, reason: 'escape' }; ${body}; }`;
          }
          stmts.push(`  __disposers.push(() => { syncKuawOverlay(${nodeIdExpr}, false); });`);
        }

        if (iOps.some(o => o.type === 'listen')) stmts.push(`  __disposers.push(() => { unlisten(${nodeIdExpr}); });`);
        for (const iop of iOps) {
          if (iop.type !== 'listen') continue;
          if (!['press', 'contextMenu', 'input', 'submit', 'scroll'].includes(iop.event)) continue;
          const mapped = substituteInlineProps(iop.handlerExpr, ctx.propSubst);
          const body = /^[A-Za-z_$][\w$]*$/.test(mapped) ? `${mapped}($event)` : mapped;
          stmts.push(`  listenKuawNode(${nodeIdExpr}, ${JSON.stringify(iop.event)}, ($event) => { ${body}; });`);
        }

        let hasDynamicOverlayOpen = false;
        for (const rop of rOps) {
          if (rop.type === 'setText') {
            bind(ctx, stmts, `[${read(rop.expr, ctx)}].join('')`, v => `kBatch.text(${nodeIdExpr}, ${v})`);
          } else if (rop.type === 'setStyleMask') {
            bind(ctx, stmts, `${ctx.styleVar}.variantSid(${rop.variantGroupId}, (${read(rop.maskExpr, ctx)}) | 0) | ${staticFlags}`, v => `kBatch.op(${KOP.STYLE}, ${nodeIdExpr}, ${v})`);
          } else if (rop.type === 'setProp') {
            const expr = read(rop.expr, ctx);
            if (n.kind === 'Input' && (rop.key === 'value' || rop.key === 'modelValue')) {
              stmts.push(own(ctx, `effect(() => { setKuawInputValue(${nodeIdExpr}, [${expr}].join('')); })`));
            } else if (n.kind === 'Input' && rop.key === 'placeholder') {
              stmts.push(own(ctx, `effect(() => { kBatch.hint(${nodeIdExpr}, [${expr}].join('')); })`));
            } else if (n.kind === 'Image' && rop.key === 'src') {
              const fitNum = attrs.fit === 'cover' ? 1 : attrs.fit === 'fill' ? 2 : 0;
              bind(ctx, stmts, `[${expr}].join('')`, v => `kBatch.words(${KOP.IMAGE}, [${nodeIdExpr}, ${fitNum}, 0, 0, ${v}])`);
            } else if (n.kind === 'Overlay' && rop.key === 'open') {
              hasDynamicOverlayOpen = true;
              const modalTrap = String(attrs.mode ?? 'modal') !== 'popover';
              stmts.push(own(ctx, `effect(() => { syncKuawOverlay(${nodeIdExpr}, Boolean(${expr}), ${ctx.styleVar}.sid(${n.baseStyleId}) | ${staticFlags}, ${modalTrap}${overlayEscArg}); })`));
            } else if (!['role', 'ariaLabel', 'ariaHidden', 'alt', 'key'].includes(rop.key)) {
              onWarn(`${ctx.compIr.name}：<${n.kind}> 上动态的 ${rop.key} 还不支持，不会生效`);
            }
          } else if (rop.type === 'setDynamicStyle') {
            onWarn(`${ctx.compIr.name}：<${n.kind}> 上动态的 style（${rop.prop}）还不支持，不会生效`);
          }
        }
        if (n.kind === 'Overlay' && !hasDynamicOverlayOpen) {
          const modalTrap = String(attrs.mode ?? 'modal') !== 'popover';
          stmts.push(`  syncKuawOverlay(${nodeIdExpr}, ${Boolean(attrs.open)}, ${ctx.styleVar}.sid(${n.baseStyleId}) | ${staticFlags}, ${modalTrap}${overlayEscArg});`);
        }
      };

      const emitBlockFnBody = (block, parentVar, anchorVar, outer, preambleCode) => {
        const ctx = { ...outer, binds: outer.rows.length ? [] : null, scoped: preambleCode !== undefined };
        const bpMap = new Map(ctx.compIr.blueprints.map(b => [b.id, b]));
        const { initByTarget, reactiveByTarget } = indexBlockOperations(block);
        const nodeExprByRef = new Map();
        const stmts = [
          'const __roots = [];',
          'const __disposers = [];',
          ...(ctx.scoped ? ['const __scope = createEffectScope();', '__scope.run(() => {', preambleCode] : []),
        ];

        for (const entry of block.roots) {
          if (entry.kind === 'blueprint') {
            const bp = bpMap.get(entry.blueprintId);
            if (!bp || bp.nodes.length === 0) continue;
            if (canUseNativeDefBp(bp)) {
              const bpHandleVar = `__BP_${bpDeclCounter++}`;
              const nodeSpecs = [];
              const flagsByLocalId = new Map();
              for (let idx = 0; idx < bp.nodes.length; idx++) {
                const n = bp.nodes[idx];
                const tRef = `${entry.instanceVar}:${idx}`;
                const iOps = initByTarget.get(tRef) ?? [];
                const fl = computeStaticNodeFlags(
                  n,
                  iOps.some(o => o.type === 'listen' && o.event === 'press'),
                  iOps.some(o => o.type === 'listen' && o.event === 'contextMenu'),
                );
                flagsByLocalId.set(idx, fl);
                nodeSpecs.push(
                  `[${mapPrimitiveToKuawKind(n.kind)}, ${idx === 0 ? 0 : n.parentId}, ${ctx.styleVar}.sid(${n.baseStyleId}) | ${fl}, ${n.staticText ? KSLOT_STATIC : 0}, ${JSON.stringify(n.staticText ?? '')}]`,
                );
              }
              bpLazyLines.push(`let ${bpHandleVar} = null;`);
              const baseVar = `__b${localVarSeq++}`;
              stmts.push(
                `  if (!${bpHandleVar}) ${bpHandleVar} = createBlueprintHandle([${nodeSpecs.join(', ')}]);`,
                `  const ${baseVar} = mountBlueprint(${bpHandleVar}, ${parentVar}, ${anchorVar});`,
                `  __roots.push(${baseVar});`,
                `  __disposers.push(__q => { __q || kBatch.op(${KOP.REMOVE}, ${baseVar}); releaseNodeSpan(${baseVar}, ${bp.nodes.length}); });`,
              );
              for (let idx = 0; idx < bp.nodes.length; idx++) {
                const n = bp.nodes[idx];
                const nodeIdExpr = idx === 0 ? baseVar : `(${baseVar} + ${idx})`;
                const tRef = `${entry.instanceVar}:${idx}`;
                nodeExprByRef.set(tRef, nodeIdExpr);
                emitNodeInitAndEffects(n, nodeIdExpr, flagsByLocalId.get(idx) ?? 0, initByTarget.get(tRef) ?? [], reactiveByTarget.get(tRef) ?? [], ctx, stmts);
              }
            } else {
              const idVarByIdx = new Map();
              const textHostByIdx = new Map();
              const textPartsByHost = new Map();
              for (let idx = 0; idx < bp.nodes.length; idx++) {
                const n = bp.nodes[idx];
                const tRef = `${entry.instanceVar}:${idx}`;
                const parentTextHost =
                  idx > 0
                    ? textHostByIdx.get(n.parentId) ?? (mapPrimitiveToKuawKind(bp.nodes[n.parentId].kind) === KKIND.TEXT ? n.parentId : undefined)
                    : undefined;
                if (parentTextHost !== undefined) {
                  textHostByIdx.set(idx, parentTextHost);
                  const list = textPartsByHost.get(parentTextHost) ?? [];
                  if (n.staticText) list.push(JSON.stringify(n.staticText));
                  for (const rop of reactiveByTarget.get(tRef) ?? []) {
                    if (rop.type === 'setText') list.push(`[${read(rop.expr, ctx)}].join('')`);
                  }
                  textPartsByHost.set(parentTextHost, list);
                  continue;
                }
                const nVar = `__n${localVarSeq++}`;
                idVarByIdx.set(idx, nVar);
                nodeExprByRef.set(tRef, nVar);
                const iOps = initByTarget.get(tRef) ?? [];
                const fl = computeStaticNodeFlags(
                  n,
                  iOps.some(o => o.type === 'listen' && o.event === 'press'),
                  iOps.some(o => o.type === 'listen' && o.event === 'contextMenu'),
                );
                const k = mapPrimitiveToKuawKind(n.kind);
                stmts.push(
                  `  const ${nVar} = allocNodeSpan(1);`,
                  `  kBatch.op(${KOP.CREATE}, ${nVar}, ${k}, ${ctx.styleVar}.sid(${n.baseStyleId}) | ${fl});`,
                  `  kBatch.op(${KOP.INSERT}, ${idx === 0 ? parentVar : idVarByIdx.get(n.parentId)}, ${nVar}, ${idx === 0 ? anchorVar : '0'});`,
                );
                if (idx === 0) {
                  stmts.push(`  __roots.push(${nVar});`, `  __disposers.push(__q => { __q || kBatch.op(${KOP.REMOVE}, ${nVar}); releaseNodeSpan(${nVar}, 1); });`);
                } else {
                  stmts.push(`  __disposers.push(() => { releaseNodeSpan(${nVar}, 1); });`);
                }
                if (k === KKIND.TEXT) {
                  const parts = [];
                  if (n.staticText) parts.push(JSON.stringify(n.staticText));
                  for (const rop of reactiveByTarget.get(tRef) ?? []) {
                    if (rop.type === 'setText') parts.push(`[${read(rop.expr, ctx)}].join('')`);
                  }
                  textPartsByHost.set(idx, parts);
                }
                emitNodeInitAndEffects(
                  n,
                  nVar,
                  fl,
                  iOps,
                  (reactiveByTarget.get(tRef) ?? []).filter(o => !(k === KKIND.TEXT && o.type === 'setText')),
                  ctx,
                  stmts,
                );
              }
              for (const [hostIdx, parts] of textPartsByHost.entries()) {
                if (parts.length === 0) continue;
                const hostVar = idVarByIdx.get(hostIdx);
                if (parts.every(p => p.startsWith('"'))) stmts.push(`  kBatch.text(${hostVar}, ${parts.join(' + ')});`);
                else bind(ctx, stmts, parts.join(' + '), v => `kBatch.text(${hostVar}, ${v})`);
              }
            }
          } else {
            const nestedParent = entry.parentRef ? nodeExprByRef.get(entry.parentRef) : undefined;
            const targetParent = nestedParent ?? parentVar;
            // 后面还有兄弟节点时要插在它前面，给 0 的话会跑到最后
            const targetAnchor = nestedParent ? (nodeExprByRef.get(entry.beforeRef) ?? '0') : anchorVar;
            const isTopRoot = !nestedParent;
            if (entry.kind === 'if') {
              const condExpr = read(entry.conditionExpr, ctx);
              const posFn = `(__p, __a) => {\n${emitBlockFnBody(entry.positive, '__p', '__a', ctx)}\n  }`;
              const negFn = entry.negative ? `, (__p, __a) => {\n${emitBlockFnBody(entry.negative, '__p', '__a', ctx)}\n  }` : '';
              const ifVar = `__if${localVarSeq++}`;
              stmts.push(`  const ${ifVar} = mountConditionalBlock(${targetParent}, ${targetAnchor}, () => Boolean(${condExpr}), ${posFn}${negFn});`);
              if (isTopRoot) stmts.push(`  __roots.push(${ifVar});`);
              stmts.push(`  __disposers.push(${isTopRoot ? '__q' : '()'} => ${ifVar}.dispose(${isTopRoot ? '__q' : 'true'}));`);
            } else if (entry.kind === 'for') {
              const srcExpr = read(entry.sourceExpr, ctx);
              const idxParam = entry.indexVar ?? '__idx';
              const forVar = `__for${localVarSeq++}`;
              const listGetter = `() => { const __s = (${srcExpr}); return typeof __s === 'number' ? Array.from({ length: __s > 0 ? __s | 0 : 0 }, (_, __i) => __i + 1) : (__s || []); }`;
              // 一行会比建它时的那条数据活得久：换了数据、key 没变时，把新数据灌进循环变量，再让读过它的地方重算
              const row = createRowScope(entry.itemVar, entry.indexVar, `__v${forVar.slice(5)}`);
              const body = emitBlockFnBody(entry.body, '__p', '__a', { ...ctx, rows: [...ctx.rows, row] });
              const live = row.names.test(body);
              stmts.push(
                `  const ${forVar} = mountForBlock(${targetParent}, ${targetAnchor}, ${listGetter}, (${entry.itemVar}, ${idxParam}) => (${entry.keyExpr}), (${entry.itemVar}, ${idxParam}, __p, __a) => {${live ? ` const ${row.version} = shallowRef(0);` : ''}\n${live ? `const __blk = (() => {\n${body}\n})();\nreturn Object.assign(__blk, { update(...__row) { [${entry.itemVar}, ${idxParam}] = __row; ${row.version}.value = __row; } });` : body}\n  });`,
              );
              if (isTopRoot) stmts.push(`  __roots.push(${forVar});`);
              stmts.push(`  __disposers.push(${isTopRoot ? '__q' : '()'} => ${forVar}.dispose(${isTopRoot ? '__q' : 'true'}));`);
            } else if (entry.kind === 'slotOutlet') {
              const inlineFnExpr = ctx.inlineSlots.get(entry.slotName);
              if (inlineFnExpr) {
                const sVar = `__sl${localVarSeq++}`;
                stmts.push(`  const ${sVar} = (${inlineFnExpr})(${targetParent}, ${targetAnchor}, ${entry.slotPropsExpr ? read(entry.slotPropsExpr, ctx) : '{}'});`);
                if (isTopRoot) stmts.push(`  __roots.push(${sVar});`);
                stmts.push(`  __disposers.push(${isTopRoot ? '__q' : '()'} => ${sVar}.dispose(${isTopRoot ? '__q' : 'true'}));`);
              } else {
                const fbExpr = entry.fallback
                  ? `(() => {\n${emitBlockFnBody(entry.fallback, targetParent, targetAnchor, ctx)}\n  })()`
                  : '{ rootIds: [], dispose() {} }';
                const outVar = `__out${localVarSeq++}`;
                stmts.push(`  const ${outVar} = __slots[${JSON.stringify(entry.slotName)}] ? __slots[${JSON.stringify(entry.slotName)}](${targetParent}, ${targetAnchor}, ${entry.slotPropsExpr ? read(entry.slotPropsExpr, ctx) : '{}'}) : ${fbExpr};`);
                if (isTopRoot) stmts.push(`  __roots.push(${outVar});`);
                stmts.push(`  __disposers.push(${isTopRoot ? '__q' : '()'} => ${outVar}.dispose(${isTopRoot ? '__q' : 'true'}));`);
              }
            } else if (entry.kind === 'component') {
              const inlineTarget = targetCtx.inlineRegistry.get(entry.tag);
              if (inlineTarget && inlineTarget.inlineMode) {
                const childStyleVar = ensureCompStyleVar(inlineTarget);
                const childSubst = new Map();
                for (const pd of inlineTarget.props) if (pd.defaultExpr !== undefined) childSubst.set(pd.name, pd.defaultExpr);
                for (const pb of entry.props) if (pb.key !== 'class' && pb.key !== 'style') childSubst.set(pb.key, substituteInlineProps(pb.expr, ctx.propSubst));
                const childInlineSlots = new Map();
                for (const [sName, sBlk] of Object.entries(entry.slots)) {
                  childInlineSlots.set(sName, `(__p, __a, ${sBlk.paramExpr || '_sp'}) => {\n${emitBlockFnBody(sBlk.block, '__p', '__a', ctx)}\n  }`);
                }
                const inlinedVar = `__inl${localVarSeq++}`;
                stmts.push(`  const ${inlinedVar} = (() => {\n${emitBlockFnBody(inlineTarget.rootBlock, targetParent, targetAnchor, { compIr: inlineTarget, styleVar: childStyleVar, propSubst: childSubst, inlineSlots: childInlineSlots, rows: ctx.rows })}\n  })();`);
                if (isTopRoot) stmts.push(`  __roots.push(${inlinedVar});`);
                stmts.push(`  __disposers.push(${isTopRoot ? '__q' : '()'} => ${inlinedVar}.dispose(${isTopRoot ? '__q' : 'true'}));`);
              } else {
                const childMountFn = `mount${toPascalIdent(entry.tag)}`;
                externalChildImports.set(childMountFn, targetCtx.componentImports[entry.tag] ?? entry.importSource);
                const propGetters = entry.props.map(pb => {
                  const mapped = substituteInlineProps(pb.expr, ctx.propSubst);
                  if (/^on[A-Z]/.test(pb.key)) {
                    const fnBody = /^[A-Za-z_$][\w$]*$/.test(mapped) ? `${mapped}($event)` : mapped;
                    return `${JSON.stringify(pb.key)}: ($event) => { ${fnBody}; }`;
                  }
                  return `get ${JSON.stringify(pb.key)}() { return ${trackRowReads(mapped, ctx.rows)}; }`;
                });
                const slotFns = Object.entries(entry.slots).map(
                  ([sName, sBlk]) => `${JSON.stringify(sName)}: (__p, __a, ${sBlk.paramExpr || '_sp'}) => {\n${emitBlockFnBody(sBlk.block, '__p', '__a', ctx)}\n  }`,
                );
                const cVar = `__cmp${localVarSeq++}`;
                stmts.push(`  const ${cVar} = ${childMountFn}({ ${propGetters.join(', ')} }, ${targetParent}, ${targetAnchor}, { ${slotFns.join(', ')} });`);
                if (isTopRoot) stmts.push(`  __roots.push(${cVar});`);
                stmts.push(`  __disposers.push(${isTopRoot ? '__q' : '()'} => ${cVar}.dispose(${isTopRoot ? '__q' : 'true'}));`);
              }
            }
          }
        }
        if (ctx.binds?.length) stmts.push(`  const __l = [];\n${own(ctx, `effect(() => {\n    let __t;\n${ctx.binds.join('\n')}\n  })`)}`);
        if (ctx.scoped) stmts.push('});');
        stmts.push(`return { get rootIds() { return liveRoots(__roots); }, dispose(__q) { ${ctx.scoped ? '__scope.stop(); ' : ''}for (let i = __disposers.length - 1; i >= 0; i--) __disposers[i](__q); } };`);
        return stmts.join('\n');
      };

      const rootPreamble = [buildPropsDefaultsCode(ir), emitSetupBindingsCode(ir, extractSetupAstBindings)].filter(Boolean).join('\n');
      const rootBody = emitBlockFnBody(
        ir.rootBlock,
        'parentId',
        'anchorId',
        { compIr: ir, styleVar: styleVarByComp.get(ir.name), propSubst: new Map(), inlineSlots: new Map(), rows: [] },
        rootPreamble,
      );

      const childImportLines = [...externalChildImports.entries()].map(
        ([fn, src]) => `import { ${fn} } from ${JSON.stringify(src)};`,
      );

      const code = [
        'import {',
        '  allocNodeSpan, computed, createBlueprintHandle, createEffectScope, createStyleTableRuntime,',
        '  effect, f32Bits, inject, kBatch, KUAW_ROOT, listenKuawNode, mountBlueprint,',
        '  axKey, bindValue, liveRoots, mountConditionalBlock, mountForBlock, provide, releaseNodeSpan, sendAria, setKuawInputValue, unlisten,',
        '  shallowRef, syncKuawOverlay, withPropDefaults,',
        `} from ${JSON.stringify(runtimeImport)};`,
        ...childImportLines,
        '',
        ...styleDecls,
        ...bpLazyLines,
        '',
        `export function ${exportName}(rawProps = {}, parentId = KUAW_ROOT, anchorId = 0, __slots = {}) {`,
        '  const emit = (evName, payload) => {',
        "    const propKey = evName.startsWith('update:') ? 'onUpdate:' + evName.slice(7) : 'on' + evName[0].toUpperCase() + evName.slice(1);",
        '    rawProps[propKey]?.(payload);',
        '  };',
        rootBody,
        '}',
        '',
      ].join('\n');

      return { name: ir.name, exportName, code };
    },
  });
}
