// 发版：构建 → 签名 → 生成 latest.json。
// 产物都在 target/release/bundle/nsis/，把 latest.json 和 *-setup.exe 两个文件上传到
// tauri.conf.json 里 endpoints 地址对应的服务器目录就发布完成。签名文件 *.sig 的内容已经
// 写进 latest.json，不用上传。
// 用法：npm run release ["更新说明"]
import { spawnSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";

const root = path.resolve(import.meta.dirname, "..");
const bundleDir = path.join(root, "src-tauri", "target", "release", "bundle", "nsis");

/**
 * 生成 updater 用的版本信息（latest.json 的内容）。
 * 安装包和 latest.json 放在同一个目录，地址由 endpoint 把文件名换掉得到。
 * @param {{ version: string, notes?: string, endpoint: string, fileName: string, signature: string }} o
 *   fileName 是安装包文件名，signature 是签名文件（.sig）的内容
 */
export function updaterManifest({ version, notes, endpoint, fileName, signature }) {
  // 文件名里的架构写法 → latest.json 里的平台键
  const arch = { x64: "x86_64", x86: "i686", arm64: "aarch64" }[
    /_([a-z0-9]+)-setup\.(?:nsis\.zip|exe)$/.exec(fileName)?.[1]
  ];
  if (!arch) throw new Error(`从文件名 ${fileName} 里认不出架构`);

  return {
    version,
    ...(notes ? { notes } : {}),
    pub_date: new Date().toISOString(),
    platforms: {
      [`windows-${arch}`]: {
        // 插件会核对签名时的版本号和上面的 version 是否一致
        signature: signature.trim(),
        url: endpoint.replace(/[^/]+$/, encodeURIComponent(fileName)),
      },
    },
  };
}

function fail(msg) {
  console.error(`\n发版失败：${msg}`);
  process.exit(1);
}

function main() {
  const startedAt = Date.now();
  const notes = process.argv.slice(2).join(" ").trim();
  const read = (p) => fs.readFileSync(path.join(root, p), "utf8");

  const pkgVersion = JSON.parse(read("package.json")).version;
  const cargoVersion = /^version\s*=\s*"([^"]+)"/m.exec(read("src-tauri/Cargo.toml"))?.[1];
  const conf = JSON.parse(read("src-tauri/tauri.conf.json"));
  const version = conf.version;

  // 上位机显示的版本、更新时比较的版本分别来自这三处，不一致会出现“显示 0.2.0 却更新不到”的问题
  if (version !== pkgVersion || version !== cargoVersion) {
    fail(
      `版本号不一致：package.json=${pkgVersion}，src-tauri/Cargo.toml=${cargoVersion}，src-tauri/tauri.conf.json=${version}。发版前把三处改成同一个版本号。`,
    );
  }

  const endpoint = conf.plugins?.updater?.endpoints?.[0];
  if (!endpoint) fail("tauri.conf.json 里没有 plugins.updater.endpoints（更新信息地址）");
  if (new URL(endpoint).hostname.endsWith(".invalid")) {
    console.warn(
      `注意：tauri.conf.json 里的更新地址还是占位地址（${endpoint}），上传前先改成真实的公开地址再重新发版。`,
    );
  }

  // 签名私钥：上位机里编进了对应的公钥，安装包必须用这把私钥签名才会被接受。
  // 私钥放在仓库的 keys/ 里随代码一起管理；也可以用环境变量 TAURI_SIGNING_PRIVATE_KEY 覆盖
  const keyPath = path.join(root, "keys", "2088host.key");
  const privateKey = process.env.TAURI_SIGNING_PRIVATE_KEY || (fs.existsSync(keyPath) ? fs.readFileSync(keyPath, "utf8") : null);
  if (!privateKey) {
    fail(`找不到签名私钥 ${keyPath}（也可以用环境变量 TAURI_SIGNING_PRIVATE_KEY 提供）。`);
  }

  console.log(`构建 ${version}…`);
  // 直接用 node 调 Tauri CLI（等价于 npm run tauri build），不走 shell
  const build = spawnSync(
    process.execPath,
    [path.join(root, "node_modules", "@tauri-apps", "cli", "tauri.js"), "build"],
    {
      stdio: "inherit",
      cwd: root,
      env: {
        ...process.env,
        TAURI_SIGNING_PRIVATE_KEY: privateKey,
        // 私钥没设密码时也要给个空值，否则 CLI 会停下来等输入
        TAURI_SIGNING_PRIVATE_KEY_PASSWORD: process.env.TAURI_SIGNING_PRIVATE_KEY_PASSWORD ?? "",
      },
    },
  );
  if (build.status !== 0) fail("构建失败，见上面的输出");

  // createUpdaterArtifacts: true 时 NSIS 安装器本身就是更新包（不打 zip），旁边多一个 .sig 签名文件
  const setupName = fs
    .readdirSync(bundleDir)
    .find((f) => /_[a-z0-9]+-setup\.exe$/.test(f) && f.includes(`_${version}_`));
  if (!setupName) fail(`没有找到 ${version} 的安装包（*-setup.exe）`);
  const setupPath = path.join(bundleDir, setupName);
  if (fs.statSync(setupPath).mtimeMs < startedAt) {
    fail(`${setupName} 不是这次构建生成的，删掉它后重新发版`);
  }

  const manifest = updaterManifest({
    version,
    notes,
    endpoint,
    fileName: setupName,
    signature: fs.readFileSync(`${setupPath}.sig`, "utf8"),
  });
  fs.writeFileSync(path.join(bundleDir, "latest.json"), JSON.stringify(manifest, null, 2) + "\n");

  console.log(`\n${version} 已打好，把下面两个文件上传到更新服务器（路径对应 ${endpoint}）：`);
  console.log(`  ${path.join(bundleDir, "latest.json")}`);
  console.log(`  ${setupPath}`);
}

if (process.argv[1] && pathToFileURL(path.resolve(process.argv[1])).href === import.meta.url) {
  try {
    main();
  } catch (e) {
    fail(e instanceof Error ? e.message : String(e));
  }
}
