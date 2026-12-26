// SemVer 2.0.0 版本解析与防降级比较器（1.2.3-alpha.1 < 1.2.3-beta.1 < 1.2.3，忽略 +build 元数据）

export interface ParsedSemver {
  readonly major: number;
  readonly minor: number;
  readonly patch: number;
  readonly prerelease: readonly (number | string)[];
  readonly build: string;
}

const SEMVER_RE = /^v?(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)(?:-([0-9A-Za-z.-]+))?(?:\+([0-9A-Za-z.-]+))?$/;

export function parseSemver(raw: string): ParsedSemver | null {
  const m = SEMVER_RE.exec(String(raw ?? '').trim());
  if (!m) return null;
  const major = Number(m[1]), minor = Number(m[2]), patch = Number(m[3]);
  if (![major, minor, patch].every(Number.isSafeInteger)) return null;
  let prerelease: (number | string)[] = [];
  if (m[4]) {
    const parts = m[4].split('.');
    if (parts.some(p => !p || (/^\d+$/.test(p) && p.length > 1 && p.startsWith('0')))) return null;
    prerelease = parts.map(p => (/^\d+$/.test(p) ? Number(p) : p));
  }
  return { major, minor, patch, prerelease, build: m[5] ?? '' };
}

/** SemVer 2.0.0 严格序比较：a > b 返回 1，a < b 返回 -1，相等返回 0；格式非法抛错 */
export function compareSemver(a: string, b: string): -1 | 0 | 1 {
  const pa = parseSemver(a);
  if (!pa) throw Error(`非法 SemVer 版本号: "${a}"`);
  const pb = parseSemver(b);
  if (!pb) throw Error(`非法 SemVer 版本号: "${b}"`);
  if (pa.major !== pb.major) return pa.major > pb.major ? 1 : -1;
  if (pa.minor !== pb.minor) return pa.minor > pb.minor ? 1 : -1;
  if (pa.patch !== pb.patch) return pa.patch > pb.patch ? 1 : -1;
  const ra = pa.prerelease, rb = pb.prerelease;
  if (!ra.length && !rb.length) return 0;
  if (!ra.length) return 1; // 正式版 > 同号预发布版
  if (!rb.length) return -1;
  const len = Math.max(ra.length, rb.length);
  for (let i = 0; i < len; i++) {
    const ia = ra[i], ib = rb[i];
    if (ia === undefined) return -1;
    if (ib === undefined) return 1;
    if (ia === ib) continue;
    const na = typeof ia === 'number', nb = typeof ib === 'number';
    if (na && nb) return ia > ib ? 1 : -1;
    if (na !== nb) return na ? -1 : 1; // 纯数字标识符优先级低于字母标识符
    return String(ia) > String(ib) ? 1 : -1;
  }
  return 0;
}

export function isNewerVersion(candidate: string, current: string): boolean {
  return compareSemver(candidate, current) > 0;
}
