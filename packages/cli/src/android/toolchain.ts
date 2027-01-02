// 找齐编安卓安装包要的工具：SDK、JDK、Kotlin 编译器、NDK、第三方库。
// 本机有就用本机的；缺的下载到 ANDROID_CACHE，不动全局 SDK，也不装 Gradle。
import { spawn, spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { existsSync, mkdirSync, readdirSync, readFileSync, realpathSync, renameSync, rmSync, symlinkSync, writeFileSync } from 'node:fs';
import { homedir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { crc32, inflateRawSync } from 'node:zlib';
import { unzip } from '../archive.ts';
import { detectAndroidSdkDir, findAndroidBuildToolsDir } from '../eject/sdk.ts';
import { BUILD_DIR } from '../workspace.ts';

type Log = (s: string) => void;
/** 别放进默认的 /tmp/kuaw-build：系统重启或几天没用就会清掉，130 MB 又得重下。自己指定了 KUAW_BUILD_DIR 的就听你的 */
export const ANDROID_CACHE = process.env.KUAW_BUILD_DIR ? join(BUILD_DIR, 'android') : join(homedir(), process.platform === 'darwin' ? 'Library/Caches/kuaw/android' : '.cache/kuaw/android');
const sha256 = (b: Buffer) => createHash('sha256').update(b).digest('hex');
const subdirs = (d: string) => (existsSync(d) ? readdirSync(d).filter(n => !n.startsWith('.')).sort((a, b) => b.localeCompare(a, undefined, { numeric: true })) : []);

// 用 curl 而不是 fetch：Node 的 fetch 不认系统代理变量，网络要走代理的机器上会一直连不上
function download(url: string, to: string, extra: string[] = []): Promise<void> {
  return new Promise((done, fail) => {
    const p = spawn('curl', ['-fsSL', '--retry', '4', '--retry-all-errors', '--connect-timeout', '15', ...extra, '-o', to, url], { stdio: ['ignore', 'ignore', 'pipe'] });
    let err = '';
    p.stderr.on('data', d => { err += d; });
    p.on('error', fail);
    p.on('close', c => (c === 0 ? done() : fail(Error(`下载失败 ${url}：${err.trim()}`))));
  });
}

// ---------- NDK ----------
// 整包解压要 3 GB 以上，而我们只编 arm64。官方 zip 支持分段下载，所以只取编译器、arm64 的 Bionic 库和头文件，约 130 MB。
// 里面是 Google 原版 clang 和真正的 Bionic。用别的 libc 凑数（比如拿 Zig 的 musl）能链接成功，但缺头文件、缺运行时这类问题要到手机上才暴露。
const NDK = {
  name: 'android-ndk-r27d',
  url: 'https://dl.google.com/android/repository/android-ndk-r27d-darwin.zip',
  index: [837531165, 1475046] as const, // 中央目录的位置和长度。里面有每个文件的校验值，锁住它就等于锁住全部内容
  indexSha: 'e94fbfca348074e92962d6e760383557775c1c0b70fd39ea78c5d0b79cb8d82f',
};
const LLVM = 'toolchains/llvm/prebuilt/darwin-x86_64/';
const NDK_WANTED = [
  /^bin\/(clang|clang\+\+|clang-18|lld|ld|ld\.lld|llvm-(readelf|readobj|strip|objcopy)|aarch64-linux-android24-clang(\+\+)?)$/,
  /^lib\/(libc\+\+|libc\+\+abi|libxml2[.\d]*|liblzma[.\d]*|libclang[^/]*|libLLVM[^/]*)\.dylib$/,
  /^lib\/clang\/18\/include\//,
  /^lib\/clang\/18\/lib\/linux\/(libclang_rt\.builtins-aarch64-android\.a|aarch64\/lib(unwind|atomic)\.a)$/,
  /^sysroot\/usr\/include\/(?!(arm-linux|i686-linux|x86_64-linux|riscv64-linux|vulkan\/))/,
  /^sysroot\/usr\/lib\/aarch64-linux-android\/(24\/|libc\+\+|libc\.a|libm\.a|libdl\.a)/,
];
const PIECE = 8 << 20; // 编译器本体压缩后有 64 MB，一口气下的话断一次就全部重来

async function range(from: number, size: number, tmp: string): Promise<Buffer> {
  const out: Buffer[] = [];
  for (let at = from; at < from + size; at += PIECE) {
    const n = Math.min(PIECE, from + size - at), part = join(tmp, `${at}.part`);
    // 不写 identity，中间的 CDN 可能给压缩过的内容，偏移量就全错了
    await download(NDK.url, part, ['-r', `${at}-${at + n - 1}`, '-H', 'Accept-Encoding: identity']);
    const b = readFileSync(part);
    rmSync(part);
    if (b.length !== n) throw Error(`NDK 分段要 ${n} 字节，收到 ${b.length}。也可以自己装好 NDK r27 以上，把路径写进 ANDROID_NDK_HOME`);
    out.push(b);
  }
  return Buffer.concat(out);
}

interface NdkFile { name: string; method: number; crc: number; csize: number; size: number; mode: number; at: number; end: number }
function parseIndex(cd: Buffer): Omit<NdkFile, 'end'>[] {
  const out: Omit<NdkFile, 'end'>[] = [];
  for (let p = 0; p + 46 <= cd.length && cd.readUInt32LE(p) === 0x02014b50;) {
    const nl = cd.readUInt16LE(p + 28), el = cd.readUInt16LE(p + 30), cl = cd.readUInt16LE(p + 32);
    out.push({
      name: cd.toString('utf8', p + 46, p + 46 + nl), method: cd.readUInt16LE(p + 10), crc: cd.readUInt32LE(p + 16),
      csize: cd.readUInt32LE(p + 20), size: cd.readUInt32LE(p + 24), mode: cd.readUInt32LE(p + 38) >>> 16, at: cd.readUInt32LE(p + 42),
    });
    p += 46 + nl + el + cl;
  }
  return out;
}

async function fetchNdk(log: Log): Promise<string> {
  if (process.platform !== 'darwin') throw Error('自动下载 NDK 只支持 macOS，其他系统请装好 NDK r27 以上并设置 ANDROID_NDK_HOME');
  const home = join(ANDROID_CACHE, NDK.name), tmp = `${home}.partial`;
  log(`下载官方 ${NDK.name} 里编 arm64 要用的部分（约 130 MB，只下一次）到 ${ANDROID_CACHE}`);
  rmSync(tmp, { recursive: true, force: true });
  mkdirSync(tmp, { recursive: true });
  const cd = await range(...NDK.index, tmp), got = sha256(cd);
  if (got !== NDK.indexSha) throw Error(`NDK 文件索引校验不符：${got}`);
  const all = parseIndex(cd).sort((a, b) => a.at - b.at), prefix = `${NDK.name}/`;
  const picked: NdkFile[] = all.map((e, i) => ({ ...e, end: all[i + 1]?.at ?? NDK.index[0] })).filter(e => {
    const rel = e.name.slice(prefix.length);
    return !e.name.endsWith('/') && (rel === 'source.properties' || (rel.startsWith(LLVM) && NDK_WANTED.some(re => re.test(rel.slice(LLVM.length)))));
  });
  // 挨着的文件合成一段下，省掉几千次请求；每段不超过 24 MB，断了只重下这一段
  const spans: { at: number; end: number; files: NdkFile[] }[] = [];
  for (const e of picked) {
    const s = spans.at(-1);
    if (s && e.at - s.end < 512 << 10 && e.end - s.at < 24 << 20) { s.end = e.end; s.files.push(e); } else spans.push({ at: e.at, end: e.end, files: [e] });
  }
  const links: [string, string][] = [];
  let done = 0;
  const work = async () => {
    for (let s; (s = spans.shift());) {
      const b = await range(s.at, s.end - s.at, tmp);
      for (const f of s.files) {
        const h = f.at - s.at, start = h + 30 + b.readUInt16LE(h + 26) + b.readUInt16LE(h + 28), raw = b.subarray(start, start + f.csize);
        const data = f.method === 0 ? raw : inflateRawSync(raw);
        if (data.length !== f.size || crc32(data) !== f.crc) throw Error(`NDK 文件损坏：${f.name}`);
        const dst = resolve(tmp, f.name.slice(prefix.length));
        if (!dst.startsWith(`${tmp}/`)) throw Error(`NDK 压缩包里有越界路径：${f.name}`);
        mkdirSync(dirname(dst), { recursive: true });
        if ((f.mode & 0o170000) === 0o120000) links.push([data.toString('utf8'), dst]);
        else writeFileSync(dst, data, { mode: f.mode & 0o777 || 0o644 });
      }
      done += s.end - s.at;
      log(`  已下载 ${(done / 1e6).toFixed(0)} MB`);
    }
  };
  await Promise.all(Array.from({ length: 6 }, work));
  for (const [to, at] of links) symlinkSync(to, at);
  writeFileSync(join(tmp, '.ok'), '');
  rmSync(home, { recursive: true, force: true });
  renameSync(tmp, home);
  return home;
}

/** 本机现成的 NDK：环境变量 → SDK 里用 Android Studio 装的 → 以前 kuaw apk 下载的。都没有返回空串 */
export function detectAndroidNdkDir(sdk = detectAndroidSdkDir()): string {
  const env = process.env.ANDROID_NDK_HOME?.trim() || process.env.ANDROID_NDK_ROOT?.trim();
  if (env) return existsSync(env) ? env : '';
  const inSdk = sdk ? subdirs(join(sdk, 'ndk')).map(v => join(sdk, 'ndk', v)).find(d => existsSync(join(d, 'toolchains/llvm/prebuilt'))) : undefined;
  return inSdk ?? (existsSync(join(ANDROID_CACHE, NDK.name, '.ok')) ? join(ANDROID_CACHE, NDK.name) : '');
}

// ---------- 第三方库 ----------
export interface AndroidLib { coord: string; jar: string; rules: string }
/** 按 Maven 坐标取库，必须写校验值：下载来的字节码会编进安装包，不锁住就等于谁能改仓库谁就能改你的应用 */
export async function fetchLibs(deps: Readonly<Record<string, string>>): Promise<AndroidLib[]> {
  return Promise.all(Object.entries(deps).map(async ([coord, want]) => {
    const [group, name, version] = coord.split(':') as [string, string, string];
    const dir = join(ANDROID_CACHE, 'libs', coord.replaceAll(':', '/')), path = `${group.replaceAll('.', '/')}/${name}/${version}/${name}-${version}`;
    mkdirSync(dir, { recursive: true });
    let file = ['aar', 'jar'].map(x => join(dir, `${name}.${x}`)).find(existsSync);
    const errors: string[] = [];
    if (!file) {
      for (const [repo, ext] of ['https://dl.google.com/android/maven2', 'https://repo1.maven.org/maven2'].flatMap(r => [[r, 'aar'], [r, 'jar']] as const)) {
        const to = join(dir, `${name}.${ext}`);
        try { await download(`${repo}/${path}.${ext}`, to); file = to; break; } catch (e) { rmSync(to, { force: true }); errors.push((e as Error).message); }
      }
    }
    if (!file) throw Error(`找不到依赖 ${coord}：\n${errors.join('\n')}`);
    const b = readFileSync(file), got = sha256(b);
    if (got !== want.toLowerCase()) {
      rmSync(file);
      throw Error(want ? `依赖 ${coord} 校验不符，已删除。要 ${want}，收到 ${got}` : `依赖 ${coord} 还没有锁定内容。确认来源可信后，把 kuaw.android.dependencies 里它的值写成：${got}`);
    }
    if (file.endsWith('.jar')) return { coord, jar: file, rules: '' };
    const entries = unzip(b), jar = join(dir, 'classes.jar');
    if (entries.some(e => e.name.startsWith('res/') && !e.name.endsWith('/'))) throw Error(`依赖 ${coord} 自带界面资源，kuaw apk 合并不了。用 kuaw eject 导出工程，交给 Gradle 编`);
    writeFileSync(jar, entries.find(e => e.name === 'classes.jar')!.data);
    return { coord, jar, rules: entries.find(e => e.name === 'proguard.txt')?.data.toString('utf8') ?? '' };
  }));
}

// ---------- 本机工具 ----------
const studioDirs = (): string[] => [
  process.env.STUDIO_HOME, ...(process.platform === 'darwin' ? ['/Applications/Android Studio.app/Contents', join(process.env.HOME ?? '', 'Applications/Android Studio.app/Contents')] : ['/opt/android-studio', '/snap/android-studio/current', 'C:\\Program Files\\Android\\Android Studio']),
].filter((d): d is string => !!d && existsSync(d));

/** 太新的 JDK 跑 Kotlin 2.1 会报错，所以优先用 Android Studio 自带的那份（21），其次才是 JAVA_HOME 和 PATH 里的 */
export function findJdk(): string {
  const exe = process.platform === 'win32' ? '.exe' : '';
  const homes = [...studioDirs().flatMap(d => [join(d, 'jbr/Contents/Home'), join(d, 'jbr')]), process.env.JAVA_HOME].filter((h): h is string => !!h);
  const home = homes.find(h => existsSync(join(h, `bin/java${exe}`)));
  if (home) return join(home, 'bin');
  if (spawnSync('java', ['-version']).status === 0) return '';
  throw Error('找不到 Java。装上 Android Studio（自带一份），或设置 JAVA_HOME');
}

/** 直接用 java 跑编译器的 jar，不经过 kotlinc 脚本：Android Studio 自带的那份脚本没有执行权限 */
export function findKotlin(): { compiler: string; stdlib: string; home: string } {
  const which = spawnSync(process.platform === 'win32' ? 'where' : 'which', ['kotlinc'], { encoding: 'utf8' }).stdout?.split('\n')[0]?.trim();
  const homes = [process.env.KOTLIN_HOME, which && join(dirname(realpathSync(which)), '..'), ...studioDirs().map(d => join(d, 'plugins/Kotlin/kotlinc'))];
  const home = homes.find((h): h is string => !!h && existsSync(join(h, 'lib/kotlin-compiler.jar')) && existsSync(join(h, 'lib/kotlin-stdlib.jar')));
  if (!home) throw Error('找不到 Kotlin 编译器。装上 Android Studio（自带一份），或用 KOTLIN_HOME 指定编译器目录');
  return { compiler: join(home, 'lib/kotlin-compiler.jar'), stdlib: join(home, 'lib/kotlin-stdlib.jar'), home };
}

export interface AndroidToolchain {
  sdk: string; ndk: string; androidJar: string;
  aapt2: string; zipalign: string; d8Jar: string; apksignerJar: string; readelf: string; adb: string;
  java: string; keytool: string; kotlin: ReturnType<typeof findKotlin>;
}

export async function androidToolchain(log: Log): Promise<AndroidToolchain> {
  const sdk = detectAndroidSdkDir(), bt = findAndroidBuildToolsDir(sdk);
  if (!sdk || !bt) throw Error('找不到 Android SDK 或 build-tools，装好后设置 ANDROID_HOME');
  const platform = subdirs(join(sdk, 'platforms')).find(d => /^android-\d+$/.test(d) && existsSync(join(sdk, 'platforms', d, 'android.jar')));
  if (!platform || +platform.slice(8) < 34) throw Error(`要有 android-34 或更新的 SDK 平台，现在最新的是 ${platform ?? '没有'}`);
  const kotlin = findKotlin(), jdk = findJdk(), ndk = detectAndroidNdkDir(sdk) || await fetchNdk(log);
  const exe = process.platform === 'win32' ? '.exe' : '', bin = (n: string) => (jdk ? join(jdk, `${n}${exe}`) : n);
  const llvm = join(ndk, 'toolchains/llvm/prebuilt'), host = subdirs(llvm)[0];
  return {
    sdk, ndk, kotlin, java: bin('java'), keytool: bin('keytool'), androidJar: join(sdk, 'platforms', platform, 'android.jar'),
    aapt2: join(bt, `aapt2${exe}`), zipalign: join(bt, `zipalign${exe}`), d8Jar: join(bt, 'lib/d8.jar'), apksignerJar: join(bt, 'lib/apksigner.jar'),
    readelf: join(llvm, host ?? '', `bin/llvm-readelf${exe}`), adb: join(sdk, `platform-tools/adb${exe}`),
  };
}
