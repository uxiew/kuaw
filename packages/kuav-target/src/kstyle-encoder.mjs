// 样式 → 内核的 48 字节 KStyle（12 个 32 位数）；放不下的部分另走 OP_STYLE_MORE。

const f32 = new Float32Array(1);
const u32 = new Uint32Array(f32.buffer);
const f32Bits = v => ((f32[0] = v), u32[0]);

const isThemeTokenRef = v => typeof v === 'object' && v !== null && v.kind === 'token';

const JUSTIFY_MAP = {
  'flex-start': 0, start: 0, center: 1, 'flex-end': 2, end: 2,
  'space-between': 3, 'space-around': 4, 'space-evenly': 5,
};
const ALIGN_MAP = {
  stretch: 0, 'flex-start': 1, start: 1, center: 2, 'flex-end': 3, end: 3, baseline: 1,
};
const TEXT_ALIGN_MAP = { center: 1, right: 2, left: 3 };
const NAMED_COLORS = { transparent: 0, white: 0xffffffff, black: 0x000000ff, red: 0xff0000ff };

export function parseCssColorToRgbaU32(raw) {
  const s = String(raw ?? '').trim().toLowerCase();
  if (!s) return 0;
  if (NAMED_COLORS[s] !== undefined) return NAMED_COLORS[s];
  if (s.startsWith('#')) {
    let h = s.slice(1);
    if (h.length === 3) h = h[0] + h[0] + h[1] + h[1] + h[2] + h[2];
    else if (h.length === 4) h = h[0] + h[0] + h[1] + h[1] + h[2] + h[2] + h[3] + h[3];
    if (h.length === 6) h += 'ff';
    return /^[\da-f]{8}$/i.test(h) ? parseInt(h, 16) >>> 0 : 0;
  }
  const rgbMatch = /^rgba?\(\s*([\d.]+)\s*,\s*([\d.]+)\s*,\s*([\d.]+)(?:\s*[,/]\s*([\d.]+))?\s*\)$/.exec(s);
  if (rgbMatch) {
    const r = Math.max(0, Math.min(255, Math.round(Number(rgbMatch[1]))));
    const g = Math.max(0, Math.min(255, Math.round(Number(rgbMatch[2]))));
    const b = Math.max(0, Math.min(255, Math.round(Number(rgbMatch[3]))));
    const a = rgbMatch[4] !== undefined ? Math.max(0, Math.min(255, Math.round(Number(rgbMatch[4]) * 255))) : 255;
    return ((r << 24) | (g << 16) | (b << 8) | a) >>> 0;
  }
  return 0;
}

function numPx(val, allowNeg = false) {
  if (val === undefined) return 0;
  const raw = isThemeTokenRef(val) ? val.fallback : val;
  let n = 0;
  if (typeof raw === 'number') n = raw;
  else if (typeof raw === 'string') {
    const m = /^(-?\d+(?:\.\d+)?)(?:px)?$/i.exec(raw.trim());
    n = m ? Number(m[1]) : 0;
  }
  if (!Number.isFinite(n) || (!allowNeg && n < 0)) return 0;
  return Math.abs(n) <= 1e6 ? n : 0;
}

const clampByte = n => Math.max(0, Math.min(255, Math.round(n)));
const packFourBytes = (l, r, t, b) =>
  (clampByte(l) | (clampByte(r) << 8) | (clampByte(t) << 16) | (clampByte(b) << 24)) >>> 0;
const allFourEqual = a => a[0] === a[1] && a[1] === a[2] && a[2] === a[3];

function resolveColorField(val, defaultRgba, wordIndex, tokensOut, moreIndex) {
  if (val === undefined) return defaultRgba;
  if (isThemeTokenRef(val)) {
    const fb = parseCssColorToRgbaU32(String(val.fallback));
    tokensOut.push({
      wordIndex,
      ...(moreIndex !== undefined ? { moreIndex } : {}),
      cssName: val.cssName,
      fallbackRgba: fb,
    });
    return fb;
  }
  return parseCssColorToRgbaU32(val);
}

export function encodeCanonicalStyleToKStyle(props) {
  let flags = 0;
  const setBits = (at, width, v) => {
    flags = (flags & ~(((1 << width) - 1) << at)) | (v << at);
  };
  if (props.flexDirection === 'row' || props.flexDirection === 'row-reverse') setBits(0, 1, 1);
  if (props.flexWrap === 'wrap' || props.flexWrap === 'wrap-reverse') setBits(1, 1, 1);
  if ((props.flexGrow ?? 0) > 0) setBits(2, 1, 1);
  if (props.justifyContent) setBits(3, 3, JUSTIFY_MAP[props.justifyContent] ?? 0);
  if (props.alignItems) setBits(6, 3, ALIGN_MAP[props.alignItems] ?? 0);
  if (props.fontWeight === 'bold' || (typeof props.fontWeight === 'number' && props.fontWeight >= 600)) setBits(9, 1, 1);
  if (props.textOverflow === 'ellipsis') setBits(10, 1, 1);
  if (props.textAlign) setBits(11, 2, TEXT_ALIGN_MAP[props.textAlign] ?? 0);
  if (props.fontFamily && /mono/i.test(props.fontFamily)) setBits(13, 1, 1);

  const w = numPx(props.width);
  const h = numPx(props.height);
  const minW = numPx(props.minWidth);
  const minH = numPx(props.minHeight);
  const maxW = numPx(props.maxWidth);
  const maxH = numPx(props.maxHeight);

  const pad = [
    Math.round(numPx(props.paddingLeft)),
    Math.round(numPx(props.paddingRight)),
    Math.round(numPx(props.paddingTop)),
    Math.round(numPx(props.paddingBottom)),
  ];
  const mar = [
    Math.round(numPx(props.marginLeft, true)),
    Math.round(numPx(props.marginRight, true)),
    Math.round(numPx(props.marginTop, true)),
    Math.round(numPx(props.marginBottom, true)),
  ];
  const bw = [
    clampByte(numPx(props.borderLeftWidth)),
    clampByte(numPx(props.borderRightWidth)),
    clampByte(numPx(props.borderTopWidth)),
    clampByte(numPx(props.borderBottomWidth)),
  ];
  const effectiveBorderColor =
    props.borderColor ?? props.borderTopColor ?? props.borderRightColor ?? props.borderBottomColor ?? props.borderLeftColor;
  if (effectiveBorderColor !== undefined && !bw.some(Boolean) && props.borderStyle !== 'none') {
    bw[0] = bw[1] = bw[2] = bw[3] = 1;
  }
  const rad = [
    clampByte(numPx(props.borderTopLeftRadius)),
    clampByte(numPx(props.borderTopRightRadius)),
    clampByte(numPx(props.borderBottomRightRadius)),
    clampByte(numPx(props.borderBottomLeftRadius)),
  ];

  const gap = Math.max(0, Math.min(65535, Math.round(numPx(props.gap ?? props.columnGap ?? props.rowGap))));
  const fontRaw = Math.round(numPx(props.fontSize));
  const font = fontRaw > 0 ? Math.min(126, fontRaw) : 13;

  const tokens = [];
  const bg = resolveColorField(props.backgroundColor, 0, 9, tokens);
  const fg = resolveColorField(props.color, 0x0f172aff, 10, tokens);
  const line = resolveColorField(effectiveBorderColor, 0xe2e8f0ff, 11, tokens);

  const uniformBw = allFourEqual(bw) ? bw[0] : 0;
  const uniformRad = allFourEqual(rad) ? rad[0] : 0;

  const words = [
    (flags | (uniformBw << 16) | (uniformRad << 24)) >>> 0,
    f32Bits(w),
    f32Bits(h),
    f32Bits(minW),
    f32Bits(minH),
    f32Bits(maxW),
    packFourBytes(pad[0], pad[1], pad[2], pad[3]),
    packFourBytes(mar[0], mar[1], mar[2], mar[3]),
    (gap | (font << 16)) >>> 0,
    bg,
    fg,
    line,
  ];

  const more = [0];
  const pushMore = (bit, vals) => {
    more[0] |= bit;
    more.push(...vals);
  };
  if (maxH > 0) pushMore(1, [f32Bits(maxH)]);
  if (props.zIndex !== undefined && props.zIndex !== 0) {
    pushMore(4, [Math.max(-32768, Math.min(32767, Math.round(props.zIndex))) >>> 0]);
  }
  if (props.boxShadow) {
    const sh = props.boxShadow;
    const shColor = resolveColorField(sh.color, 0x00000026, -1, tokens, more.length + 3);
    pushMore(8, [
      f32Bits(Math.round(sh.x)),
      f32Bits(Math.round(sh.y)),
      f32Bits(Math.max(0, Math.min(256, Math.round(sh.blur)))),
      shColor,
    ]);
  }
  if (!allFourEqual(bw)) pushMore(16, bw.map(f32Bits));
  if (!allFourEqual(rad)) pushMore(32, rad.map(f32Bits));
  if (pad.some(v => v < 0 || v > 255)) pushMore(64, pad.map(f32Bits));
  if (mar.some(v => v < 0 || v > 255)) pushMore(128, mar.map(f32Bits));
  if (
    props.left !== undefined ||
    props.right !== undefined ||
    props.top !== undefined ||
    props.bottom !== undefined
  ) {
    const posOpt = v => (v === undefined ? f32Bits(Number.NaN) : f32Bits(Math.round(numPx(v, true))));
    pushMore(256, [posOpt(props.left), posOpt(props.right), posOpt(props.top), posOpt(props.bottom)]);
  }
  if (props.position === 'absolute' || props.position === 'fixed') more[0] |= 512;

  return {
    words,
    ...(more[0] !== 0 ? { more } : {}),
    ...(tokens.length > 0 ? { tokens } : {}),
  };
}

export function encodeStyleTableForKuaw(styleTable) {
  const statics = styleTable.staticStyles.map(encodeCanonicalStyleToKStyle);
  const groups = styleTable.variantGroups.map(group => {
    const baseProps = styleTable.staticStyles[group.baseStyleId] ?? {};
    const baseEncoded = statics[group.baseStyleId] ?? encodeCanonicalStyleToKStyle({});
    const baseMoreJson = JSON.stringify(baseEncoded.more ?? null);
    const baseTokenKey = new Map();
    for (const bt of baseEncoded.tokens ?? []) {
      baseTokenKey.set(`${bt.wordIndex}:${bt.moreIndex ?? -1}`, `${bt.cssName}|${bt.fallbackRgba}`);
    }
    const patch = rule => {
      const mergedEncoded = encodeCanonicalStyleToKStyle({ ...baseProps, ...rule.props });
      const wordPatches = [];
      for (let i = 0; i < 12; i++) {
        if (mergedEncoded.words[i] !== baseEncoded.words[i]) wordPatches.push([i, mergedEncoded.words[i]]);
      }
      const nextMore = mergedEncoded.more ?? null;
      const moreDelta = JSON.stringify(nextMore) === baseMoreJson ? null : nextMore;
      const tokenDelta = (mergedEncoded.tokens ?? []).filter(
        t => baseTokenKey.get(`${t.wordIndex}:${t.moreIndex ?? -1}`) !== `${t.cssName}|${t.fallbackRgba}`,
      );
      if (tokenDelta.length > 0) return [rule.guardMask, rule.forbidMask ?? 0, wordPatches, moreDelta, tokenDelta];
      if (moreDelta !== null) return [rule.guardMask, rule.forbidMask ?? 0, wordPatches, moreDelta];
      return [rule.guardMask, rule.forbidMask ?? 0, wordPatches];
    };
    const rules = group.rules.map(patch);
    return group.states?.active ? [group.baseStyleId, rules, patch({ guardMask: 0, props: group.states.active })] : [group.baseStyleId, rules];
  });
  return { statics, groups };
}
