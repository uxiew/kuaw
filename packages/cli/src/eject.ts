// kuaw eject 编排入口：基于平台导出策略表（MobileEjectStrategy）调度 iOS / Android 原生壳工程生成与增量 --sync。
import { mkdirSync, mkdtempSync, rmSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { androidEjectStrategy } from './eject/android.ts';
import { iosEjectStrategy } from './eject/ios.ts';
import {
  androidPackageOf, detectAndroidSdkDir, findAndroidBuildToolsDir, pascalProjectName,
  type EjectOptions, type EjectPlatformReport, type EjectResult, type EjectTarget, type MobileEjectStrategy,
} from './eject/sdk.ts';
import { readMeta } from './release.ts';
import { BUILD_DIR } from './workspace.ts';

export {
  androidEjectStrategy, androidPackageOf, detectAndroidSdkDir, findAndroidBuildToolsDir, iosEjectStrategy, pascalProjectName,
  type EjectOptions, type EjectPlatformReport, type EjectResult, type EjectTarget, type MobileEjectStrategy,
};

const EJECT_STRATEGIES: Readonly<Record<EjectTarget, MobileEjectStrategy>> = {
  ios: iosEjectStrategy,
  android: androidEjectStrategy,
};

export async function eject(opts: EjectOptions): Promise<EjectResult> {
  const target = opts.target ?? 'all';
  if (target !== 'ios' && target !== 'android' && target !== 'all') {
    throw Error('kuaw eject 的 --target 只能是 ios、android 或 all');
  }
  const m = readMeta({ dir: opts.dir, exts: opts.exts, js: opts.js });
  const outRoot = resolve(opts.out ?? m.app.dir);
  const log = opts.quiet ? () => {} : console.log;

  mkdirSync(join(BUILD_DIR, 'gen'), { recursive: true });
  const tmp = mkdtempSync(join(BUILD_DIR, 'gen/eject-'));
  const wanted: EjectTarget[] = target === 'all' ? ['ios', 'android'] : [target];
  const platforms: EjectPlatformReport[] = [];

  try {
    for (const t of wanted) {
      const work = join(tmp, t);
      mkdirSync(work, { recursive: true });
      const rep = await EJECT_STRATEGIES[t].run(m, outRoot, work, opts, log);
      platforms.push(rep);
      const modeTag = opts.syncOnly ? '已同步更新' : '已导出';
      log(
        `${modeTag} ${t} 原生壳工程：${rep.dir}（${rep.files.length} 个文件，包标识 ${rep.packageId}，预编译原生库：${rep.nativeReady ? '已就绪' : '按需构建'}）`,
      );
      if (rep.note) log(`  提示：${rep.note}`);
    }
  } finally {
    rmSync(tmp, { recursive: true, force: true });
  }

  return {
    outRoot,
    appId: m.appId,
    version: m.version,
    platforms,
  };
}
