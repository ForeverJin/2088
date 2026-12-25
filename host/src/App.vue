<script setup lang="ts">
import { computed, nextTick, onMounted, onUnmounted, ref } from "vue";
import { Channel, invoke } from "@tauri-apps/api/core";
import { getVersion } from "@tauri-apps/api/app";
import { check, type Update } from "@tauri-apps/plugin-updater";
import Icon from "./Icon.vue";

type FlashEvent =
  | { type: "stage"; stage: string }
  | { type: "progress"; block: number; total: number; elapsed_ms: number }
  | { type: "log"; message: string }
  | { type: "done"; message: string; elapsed_ms: number }
  | { type: "cancelled"; message: string }
  | { type: "error"; message: string };

type PortInfo = { name: string; description: string };

type DeviceView = {
  connected: boolean;
  busy: boolean;
  port: string | null;
  appBaud: number | null;
  addr: number | null;
  mode: "app" | "upgrade" | null;
  version: number | null;
  protoVer: number | null;
  slotPages: number | null;
};

type LogLevel = "info" | "ok" | "warn" | "error" | "stage";
type LogEntry = { id: number; time: string; text: string; level: LogLevel };
type FlashResult = { kind: "success" | "cancelled" | "error"; message: string };

// 功能标签页：未完成的只在开发模式显示，正式交付界面只保留已实现功能
type TabDef = { key: string; label: string; ready: boolean; desc?: string; regs?: string };
const TABS: TabDef[] = [
  { key: "upgrade", label: "固件升级", ready: true },
  { key: "live", label: "实时数据", ready: false, desc: "轮询压力 / 重量 / 温度 / 原始码 / 状态位，实时曲线展示", regs: "寄存器 0x0000~0x0007" },
  { key: "params", label: "参数设置", ready: false, desc: "读写 P9、油缸直径、量程、从站地址、波特率等参数（写后立即落盘）", regs: "寄存器 0x0010~0x001B" },
  { key: "calib", label: "485 标定", ready: false, desc: "远程标定向导：加载 M/N、采点、进度与结果提交", regs: "寄存器 0x0200~0x0209" },
];
const visibleTabs = computed(() => TABS.filter((t) => t.ready || import.meta.env.DEV));
const activeTab = ref<string>("upgrade");
const currentTab = computed(() => TABS.find((t) => t.key === activeTab.value) ?? TABS[0]);
const logOpen = ref(true);

function tabIcon(key: string): string {
  if (key === "live") return "activity";
  if (key === "params") return "sliders";
  if (key === "calib") return "target";
  return "upload";
}

const STAGE_TEXT: Record<string, string> = {
  ping: "握手",
  begin: "准备写入",
  data: "写入数据",
  end: "校验提交",
};

const STAGE_STEPS = [
  { key: "begin", label: "准备写入" },
  { key: "data", label: "写入数据" },
  { key: "end", label: "校验提交" },
  { key: "done", label: "完成" },
];

// 与固件大小上限一致（仅做选文件本地预检，最终校验由程序后端完成）
const APP_SIZE = 0xdc00;

// ── 连接设置（应用侧参数；升级时的波特率切换由程序自动完成） ──
const ports = ref<PortInfo[]>([]);
const port = ref("");
const appBaud = ref(9600);
const addr = ref(1);
const blBaud = ref(115200);

const conn = ref<"disconnected" | "connecting" | "connected">("disconnected");
const dev = ref<DeviceView | null>(null);

const fileName = ref("");
const fileSize = ref(0);
const fileError = ref("");
const dragOver = ref(false);
const fileInput = ref<HTMLInputElement | null>(null);
// 必须是响应式 ref：canFlash computed 依赖它，否则“先连接再选文件”时按钮不刷新
const fileBytes = ref<Uint8Array | null>(null);

const flashing = ref(false);
const working = ref(false); // 复位/高级调试动作进行中（含后端自动重连）
const refreshingPorts = ref(false);
const stage = ref("");
const block = ref(0);
const total = ref(0);
const elapsedMs = ref(0);
const flashResult = ref<FlashResult | null>(null);
const logs = ref<LogEntry[]>([]);
const logBox = ref<HTMLElement | null>(null);
const copied = ref(false);

const progressPct = computed(() => {
  if (flashResult.value?.kind === "success") return 100;
  return total.value > 0 ? Math.min(100, Math.round((block.value / total.value) * 100)) : 0;
});
const connected = computed(() => conn.value === "connected");
const validAddr = computed(
  () => Number.isInteger(addr.value) && addr.value >= 1 && addr.value <= 247
);
const inputsLocked = computed(
  () => connected.value || conn.value === "connecting" || flashing.value || working.value
);
const canFlash = computed(
  () =>
    connected.value &&
    !!fileBytes.value &&
    !flashing.value &&
    !working.value &&
    conn.value === "connected"
);
const showProgress = computed(
  () => flashing.value || total.value > 0 || flashResult.value !== null
);
const isIndeterminate = computed(() => flashing.value && total.value === 0);
const selectedPortText = computed(() => {
  const p = ports.value.find((item) => item.name === port.value);
  return p ? `${p.name} — ${p.description}` : "未选择串口";
});

const statusPill = computed<{ cls: string; text: string }>(() => {
  if (flashing.value) return { cls: "busy", text: "升级中…" };
  if (working.value && conn.value !== "connecting") return { cls: "busy", text: "正在处理…" };
  if (conn.value === "connecting" || working.value) return { cls: "busy", text: "正在连接/复位…" };
  if (connected.value && dev.value?.mode === "app") {
    return { cls: "ok", text: `已连接 · 固件 v${fmtVer(dev.value.version)}` };
  }
  if (connected.value) return { cls: "warn", text: "已连接 · 等待升级" };
  return { cls: "off", text: "未连接" };
});

const activeStageIndex = computed(() => {
  if (flashResult.value?.kind === "success") return 3;
  switch (stage.value) {
    case "data":
      return 1;
    case "end":
      return 2;
    default:
      return 0;
  }
});

type StageState = "done" | "active" | "todo" | "error" | "warn";
function stageState(i: number): StageState {
  const res = flashResult.value;
  if (res?.kind === "success") return "done";
  const cur = activeStageIndex.value;
  if (i < cur) return "done";
  if (i === cur) {
    if (!res) return "active";
    return res.kind === "cancelled" ? "warn" : "error";
  }
  return "todo";
}

const progressTitle = computed(() => {
  const res = flashResult.value;
  if (res) {
    if (res.kind === "success") return "升级完成";
    if (res.kind === "cancelled") return "升级已取消";
    return "升级未完成";
  }
  if (!stage.value) return "正在准备…";
  return STAGE_TEXT[stage.value] ?? stage.value;
});

function fmtVer(v: number | null | undefined): string {
  const n = v ?? 0;
  return `${n >> 8}.${n & 255}`;
}

function fmtSize(bytes: number): string {
  return bytes >= 1024 ? `${(bytes / 1024).toFixed(1)} KB` : `${bytes} B`;
}

function inferLogLevel(text: string): LogLevel {
  if (text.startsWith("—— ")) return "stage";
  if (/失败|错误|异常|未成功|未通过|不支持|无效|不是有效|仅支持/.test(text)) return "error";
  if (/取消|未应答|暂未|丢失|中断|已保留/.test(text)) return "warn";
  return "info";
}

let logSeq = 0;
function addLog(message: string, level?: LogLevel) {
  const clean = message.replace(/^[✔✘]\s*/, "");
  logs.value.push({
    id: ++logSeq,
    time: new Date().toLocaleTimeString("zh-CN", { hour12: false }),
    text: clean,
    level: level ?? inferLogLevel(clean),
  });
  if (logs.value.length > 500) logs.value.splice(0, logs.value.length - 500);
  nextTick(() => logBox.value?.scrollTo({ top: logBox.value.scrollHeight }));
}

function clearLogs() {
  logs.value = [];
}

let copyTimer: number | undefined;
async function copyLogs() {
  if (!logs.value.length || copied.value) return;
  const text = logs.value.map((l) => `[${l.time}] ${l.text}`).join("\n");
  try {
    await navigator.clipboard.writeText(text);
    copied.value = true;
    clearTimeout(copyTimer);
    copyTimer = window.setTimeout(() => (copied.value = false), 1600);
  } catch {
    addLog("复制日志失败：系统剪贴板不可用", "warn");
  }
}

// 递增令牌：让过期的异步连接/轮询结果无法覆盖较新的用户操作
let connSeq = 0;
let statusInFlight = false;

async function refreshPorts() {
  if (inputsLocked.value || refreshingPorts.value) return;
  refreshingPorts.value = true;
  try {
    ports.value = await invoke<PortInfo[]>("list_ports");
    // 优先选中 CH340 类 USB 转串口；当前选择失效时同样回退
    const preferred =
      ports.value.find((p) => /ch340|ch341|wch/i.test(p.description)) ??
      ports.value.find((p) => p.description !== "系统串口") ??
      ports.value[0];
    const names = ports.value.map((p) => p.name);
    if (!names.includes(port.value)) port.value = preferred?.name ?? "";
  } catch (e) {
    addLog(`枚举串口失败：${e}`, "error");
  } finally {
    refreshingPorts.value = false;
  }
}

/** 本地预检 .enc 文件头（不涉设备通信，提前拦截改名/损坏/不完整文件） */
function validateEncHeader(bytes: Uint8Array): string | null {
  if (bytes.length < 16) return "固件升级包文件不完整，请选择完整的 .enc 升级包";
  if (
    bytes[0] !== 0x45 ||
    bytes[1] !== 0x4e ||
    bytes[2] !== 0x43 ||
    bytes[3] !== 0x31
  ) {
    return "所选文件不是有效的 .enc 固件升级包";
  }
  const dv = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const fmt = dv.getUint16(4, true);
  const hdrSize = dv.getUint16(6, true);
  const totalLen = dv.getUint32(8, true);
  if (fmt !== 1 || hdrSize < 16 || hdrSize > bytes.length) {
    return "固件升级包格式不受支持，请确认升级包来源";
  }
  if (totalLen === 0 || totalLen > APP_SIZE || bytes.length - hdrSize !== totalLen) {
    return "固件升级包大小无效或文件不完整，请重新获取升级包";
  }
  return null;
}

async function loadFile(f: File) {
  if (flashing.value) return;
  fileError.value = "";
  if (!/\.enc$/i.test(f.name)) {
    const msg = "仅支持厂商提供的 .enc 固件升级包";
    fileError.value = fileBytes.value ? `${msg}（已保留原选择的 ${fileName.value}）` : msg;
    addLog(msg, "warn");
    return;
  }
  try {
    const bytes = new Uint8Array(await f.arrayBuffer());
    const err = validateEncHeader(bytes);
    if (err) {
      const full = fileBytes.value ? `${err}（已保留原选择的 ${fileName.value}）` : err;
      fileError.value = full;
      addLog(full, "error");
      return;
    }
    fileBytes.value = bytes;
    fileName.value = f.name;
    fileSize.value = f.size;
    // 换了新升级包后清掉上一轮结果，避免旧失败横幅误导本次升级
    flashResult.value = null;
    stage.value = "";
    block.value = 0;
    total.value = 0;
    elapsedMs.value = 0;
    addLog(`已选择固件升级包 ${f.name}（${f.size} 字节）`, "info");
  } catch (e) {
    fileError.value = `读取文件失败：${e}`;
    addLog(`读取文件失败：${e}`, "error");
  }
}

async function onFileChange(e: Event) {
  const input = e.target as HTMLInputElement;
  const f = input.files?.[0];
  try {
    if (f) await loadFile(f);
  } finally {
    // 清空 input value：下次重选同一文件也会触发 change
    input.value = "";
  }
}

function openFileDialog() {
  if (flashing.value) return;
  fileInput.value?.click();
}

function onDragOver(e: DragEvent) {
  // 仅在拖入文件时高亮（避免拖文字等也触发升级包高亮）
  if (flashing.value) return;
  if (e.dataTransfer && !Array.from(e.dataTransfer.types ?? []).includes("Files")) return;
  dragOver.value = true;
}

function onDrop(e: DragEvent) {
  dragOver.value = false;
  if (flashing.value) return;
  const f = e.dataTransfer?.files?.[0];
  if (f) void loadFile(f);
}

function onDragLeave(e: DragEvent) {
  // 鼠标移到子元素上也会触发 dragleave：只有真正离开容器才取消高亮
  const root = e.currentTarget as HTMLElement;
  if (e.relatedTarget && root.contains(e.relatedTarget as Node)) return;
  dragOver.value = false;
}

/** 纯调用后端 connect_device（内部自带有限重试窗口），不改本地状态，由调用方在 await 后处理 */
async function invokeConnect(): Promise<DeviceView | null> {
  try {
    return await invoke<DeviceView>("connect_device", {
      port: port.value,
      appBaud: appBaud.value,
      blBaud: blBaud.value,
      addr: addr.value,
    });
  } catch {
    return null;
  }
}

/** 远程软复位设备：后端发指令并等设备重启重连后直接返回结果，无前端裸定时器 */
async function doResetDevice() {
  if (!connected.value || dev.value?.mode !== "app" || flashing.value || working.value) return;
  working.value = true;
  const seq = ++connSeq;
  conn.value = "connecting";
  try {
    const v = await invoke<DeviceView>("reset_device", {
      port: port.value,
      appBaud: appBaud.value,
      addr: addr.value,
    });
    if (seq !== connSeq) return;
    if (v.connected) {
      dev.value = v;
      conn.value = "connected";
      addLog(
        v.mode === "app"
          ? `设备已重启并重新连接（固件 v${fmtVer(v.version)}）`
          : "设备已重启并重新连接（当前等待升级）",
        "ok"
      );
    } else {
      dev.value = null;
      conn.value = "disconnected";
      addLog("设备重启后暂未连上，请稍后点击「连接设备」", "warn");
    }
  } catch (e) {
    if (seq !== connSeq) return;
    addLog(`复位未成功：${e}`, "error");
    // 后端在指令未发出成功时保留原 device，这里恢复同步真实连接状态
    conn.value = "disconnected";
    await refreshStatus();
  } finally {
    working.value = false;
  }
}

/** 连接 / 断开设备 */
async function doConnect() {
  if (!port.value || flashing.value || working.value || conn.value === "connecting") return;
  if (connected.value) {
    ++connSeq; // 使任何在途轮询/连接结果失效
    try {
      await invoke("disconnect_device");
    } catch {
      /* 忽略 */
    }
    conn.value = "disconnected";
    dev.value = null;
    addLog("已断开连接");
    return;
  }
  if (!validAddr.value) {
    addLog("设备地址无效：请输入 1~247 的整数", "error");
    return;
  }
  conn.value = "connecting";
  const seq = ++connSeq;
  const v = await invokeConnect();
  if (seq !== connSeq) return;
  if (!v) {
    conn.value = "disconnected";
    dev.value = null;
    addLog("连接失败：设备无应答（请检查串口占用、波特率、地址与 RS485 接线）", "error");
    return;
  }
  dev.value = v;
  conn.value = "connected";
  addLog(
    v.mode === "app"
      ? `已连接 ${v.port}（固件 v${fmtVer(v.version)}）`
      : `已连接 ${v.port}（设备等待升级）`,
    "ok"
  );
}

/** 保活轮询：失联自动置为未连接；忙/连接中/在途时不重入 */
async function refreshStatus() {
  if (flashing.value || conn.value === "connecting" || statusInFlight) return;
  statusInFlight = true;
  const seq = connSeq;
  try {
    const v = await invoke<DeviceView>("device_status");
    const curConn: string = conn.value; // await 后重新读取当前状态（不被 TS 窄化为旧值）
    if (seq !== connSeq || flashing.value || curConn === "connecting" || v.busy) return;
    if (v.connected) {
      const wasConnected = connected.value;
      dev.value = v;
      if (!wasConnected) conn.value = "connected";
    } else if (connected.value) {
      conn.value = "disconnected";
      dev.value = null;
      addLog("设备连接丢失，请重新连接", "warn");
    }
  } catch {
    /* 忽略单次轮询失败 */
  } finally {
    statusInFlight = false;
  }
}

/** 升级终结后立刻同步一次后端已重连好的状态，消除旧版本号/假在线窗口 */
function syncAfterFlash() {
  const seq = connSeq;
  void (async () => {
    try {
      const v = await invoke<DeviceView>("device_status");
      if (seq !== connSeq || flashing.value || v.busy) return;
      if (v.connected) {
        dev.value = v;
        conn.value = "connected";
      } else {
        dev.value = null;
        conn.value = "disconnected";
      }
    } catch {
      /* 保活轮询兜底 */
    }
  })();
}

// ── 高级调试 ──
async function doEnter() {
  if (!port.value || !validAddr.value || working.value || flashing.value || conn.value === "connecting") return;
  working.value = true;
  try {
    await invoke("enter_bootloader", {
      port: port.value,
      appBaud: appBaud.value,
      addr: addr.value,
    });
    addLog("已发送升级指令，正在等待设备进入等待升级状态…");
    // 先断开后端旧连接缓存，再由 connect_device 重新探测
    await invoke("disconnect_device").catch(() => {});
    dev.value = null;
    conn.value = "connecting";
    const seq = ++connSeq;
    const v = await invokeConnect();
    if (seq !== connSeq) return;
    if (v) {
      dev.value = v;
      conn.value = "connected";
      addLog(`已连接 ${v.port}（设备等待升级）`, "ok");
    } else {
      dev.value = null;
      conn.value = "disconnected";
      addLog("设备暂未应答，请稍后手动点击「连接设备」", "warn");
    }
  } catch (e) {
    addLog(`升级指令未确认：${e}`, "error");
  } finally {
    working.value = false;
  }
}

async function doReboot() {
  if (!port.value || working.value || flashing.value || conn.value === "connecting") return;
  working.value = true;
  try {
    await invoke("reboot_bootloader", { port: port.value, baud: blBaud.value });
    addLog("已请求复位（旧固件完整则回到正常固件，否则停在等待升级）");
    await invoke("disconnect_device").catch(() => {});
    conn.value = "connecting";
    dev.value = null;
    const seq = ++connSeq;
    const v = await invokeConnect();
    if (seq !== connSeq) return;
    if (v) {
      dev.value = v;
      conn.value = "connected";
      addLog(
        v.mode === "app"
          ? `设备已重新连接（固件 v${fmtVer(v.version)}）`
          : "设备已重新连接（当前等待升级）",
        "ok"
      );
    } else {
      dev.value = null;
      conn.value = "disconnected";
      addLog("设备暂未应答，请稍后手动点击「连接设备」", "warn");
    }
  } catch (e) {
    addLog(`复位失败：${e}（仅设备处于等待升级状态时可用）`, "error");
  } finally {
    working.value = false;
  }
}

function cancelFlash() {
  invoke("cancel_flash").catch(() => {});
  addLog("已请求取消，正在结束当前操作…", "warn");
}

async function doFlash() {
  if (!canFlash.value || !fileBytes.value) return;
  flashing.value = true;
  flashResult.value = null;
  stage.value = "";
  block.value = 0;
  total.value = 0;
  elapsedMs.value = 0;
  addLog(`开始升级 ${fileName.value} …`);

  const channel = new Channel<FlashEvent>();
  const finish = () => {
    flashing.value = false;
    syncAfterFlash();
  };
  channel.onmessage = (ev) => {
    switch (ev.type) {
      case "log":
        addLog(ev.message);
        break;
      case "stage":
        stage.value = ev.stage;
        addLog(`阶段：${STAGE_TEXT[ev.stage] ?? ev.stage}`, "stage");
        break;
      case "progress":
        block.value = ev.block;
        total.value = ev.total;
        elapsedMs.value = ev.elapsed_ms;
        break;
      case "done":
        elapsedMs.value = ev.elapsed_ms || elapsedMs.value;
        flashResult.value = { kind: "success", message: ev.message };
        addLog(ev.message, "ok");
        finish();
        break;
      case "cancelled":
        flashResult.value = { kind: "cancelled", message: ev.message };
        addLog(ev.message, "warn");
        finish();
        break;
      case "error":
        flashResult.value = { kind: "error", message: ev.message };
        addLog(ev.message, "error");
        finish();
        break;
    }
  };

  try {
    await invoke("flash_firmware", {
      args: {
        port: port.value,
        blBaud: blBaud.value,
        fileName: fileName.value,
        image: Array.from(fileBytes.value),
        appBaud: appBaud.value,
        addr: addr.value,
      },
      channel,
    });
  } catch (e) {
    flashResult.value = { kind: "error", message: `升级任务启动失败：${e}` };
    addLog(`升级任务启动失败：${e}`, "error");
    finish();
  }
}

// ── 自升级（tauri-plugin-updater）：顶栏“检查更新”，弹窗确认后下载安装，安装器自动重启本程序 ──
const appVersion = ref("");
const updateDialog = ref(false);
type UpdatePhase = "checking" | "latest" | "error" | "found";
const updatePhase = ref<UpdatePhase>("checking");
const updateMsg = ref(""); // 错误详情（updatePhase === "error" 时展示）
// Update 是带私有字段的类实例，不能放进 ref（Vue 的 Proxy 会让私有字段访问直接抛
// TypeError），所以对象本体放普通变量，只有展示用的字段进响应式状态。
let pendingUpdate: Update | null = null;
const pendingUpdateView = ref<{ version: string; body: string } | null>(null);
const installing = ref(false); // 下载/校验/安装进行中（此后禁止关闭弹窗）
const installText = ref(""); // 非空表示正在下载/安装，按钮上直接显示进度
const installPercent = ref(0);
// 固件升级/复位进行中不允许安装新版本，避免把设备升级中断
const updateBlockedByFlash = computed(() => flashing.value || working.value);

// 插件的英文报错转成用户能懂的中文提示
function updateErrorText(e: unknown): string {
  const raw = String(e);
  if (/signature|tampered|signed for version/i.test(raw)) return "安装包签名校验失败，已取消安装。";
  if (/Could not fetch a valid release JSON/i.test(raw)) return "更新服务暂时不可用，请稍后再试。";
  if (/error sending request|Download request failed|connect/i.test(raw)) return "网络连接失败，请检查网络后重试。";
  if (/timeout|timed out/i.test(raw)) return "连接更新服务超时，请稍后再试。";
  return `检查更新失败：${raw}`;
}

async function runCheck() {
  if (installing.value) return;
  updatePhase.value = "checking";
  updateMsg.value = "";
  try {
    const target = await check({ timeout: 15000 });
    if (!target) {
      updatePhase.value = "latest";
      return;
    }
    pendingUpdate = target;
    pendingUpdateView.value = { version: target.version, body: target.body ?? "" };
    updatePhase.value = "found";
  } catch (e) {
    updatePhase.value = "error";
    updateMsg.value = updateErrorText(e);
  }
}

function openUpdateDialog() {
  updateDialog.value = true;
  void runCheck();
}

function dismissUpdate() {
  void pendingUpdate?.close();
  pendingUpdate = null;
  pendingUpdateView.value = null;
}

function closeUpdateDialog() {
  if (installing.value) return; // 下载安装中不允许关闭，避免中断半途的升级
  if (pendingUpdate) dismissUpdate();
  updateDialog.value = false;
}

async function installUpdate() {
  const target = pendingUpdate;
  if (!target || installing.value || updateBlockedByFlash.value) return;
  installing.value = true;
  installText.value = "正在下载…";
  installPercent.value = 0;
  let received = 0;
  let totalLen: number | null = null;
  try {
    // Windows 上安装命令拉起安装器后本进程直接退出，这个 Promise 正常情况下不会返回
    await target.downloadAndInstall(
      (ev) => {
        if (ev.event === "Started") {
          totalLen = ev.data.contentLength ?? null;
          installText.value = "正在下载…";
        } else if (ev.event === "Progress") {
          received += ev.data.chunkLength;
          if (totalLen) {
            installPercent.value = Math.min(99, Math.floor((received / totalLen) * 100));
            installText.value = `正在下载 ${installPercent.value}%`;
          }
        } else {
          // 下载结束后先校验签名再安装；校验通过会拉起安装器并退出本程序
          installText.value = "正在校验并安装…";
        }
      },
      { timeout: 30 * 60 * 1000 },
    );
    // 只有非安装路径（理论上 Windows 不会走到）才会执行到这里
    installText.value = "";
    installing.value = false;
  } catch (e) {
    installText.value = "";
    installPercent.value = 0;
    installing.value = false;
    updatePhase.value = "error";
    updateMsg.value = updateErrorText(e);
  }
}

let pollTimer: number | undefined;
onMounted(() => {
  void refreshPorts();
  pollTimer = window.setInterval(() => void refreshStatus(), 3000);
  void getVersion().then((v) => (appVersion.value = v));
});
onUnmounted(() => {
  clearInterval(pollTimer);
  clearTimeout(copyTimer);
});

function fmtElapsed(ms: number): string {
  return `${(ms / 1000).toFixed(1)} s`;
}
</script>

<template>
  <div
    class="app"
    @dragover.prevent="onDragOver"
    @dragleave.prevent="onDragLeave"
    @drop.prevent="onDrop"
  >
    <header class="topbar">
      <div class="brand">
        <svg class="logo-mark" viewBox="0 0 1024 1024" aria-hidden="true">
          <defs>
            <linearGradient id="logoBg" x1="0.1" y1="0" x2="0.85" y2="1">
              <stop offset="0" stop-color="#3487f5" />
              <stop offset="0.5" stop-color="#1f63d6" />
              <stop offset="1" stop-color="#184078" />
            </linearGradient>
            <linearGradient id="logoGloss" x1="0" y1="0" x2="0" y2="1">
              <stop offset="0" stop-color="#ffffff" stop-opacity="0.15" />
              <stop offset="0.5" stop-color="#ffffff" stop-opacity="0" />
            </linearGradient>
          </defs>
          <rect x="72" y="72" width="880" height="880" rx="206" fill="url(#logoBg)" />
          <rect x="72" y="72" width="880" height="880" rx="206" fill="url(#logoGloss)" />
          <g fill="#ffffff">
            <rect x="356" y="196" width="52" height="88" rx="26" /><rect x="486" y="196" width="52" height="88" rx="26" /><rect x="616" y="196" width="52" height="88" rx="26" />
            <rect x="356" y="740" width="52" height="88" rx="26" /><rect x="486" y="740" width="52" height="88" rx="26" /><rect x="616" y="740" width="52" height="88" rx="26" />
            <rect x="196" y="356" width="88" height="52" rx="26" /><rect x="196" y="486" width="88" height="52" rx="26" /><rect x="196" y="616" width="88" height="52" rx="26" />
            <rect x="740" y="356" width="88" height="52" rx="26" /><rect x="740" y="486" width="88" height="52" rx="26" /><rect x="740" y="616" width="88" height="52" rx="26" />
            <rect x="284" y="284" width="456" height="456" rx="104" />
          </g>
          <g fill="#184078">
            <path d="M512 366 L654 506 H370 Z" stroke="#184078" stroke-width="28" stroke-linejoin="round" />
            <rect x="464" y="480" width="96" height="176" rx="20" />
          </g>
        </svg>
        <div class="brand-text">
          <h1>2088 上位机</h1>
          <p>RS485 固件升级工具</p>
        </div>
      </div>
      <div class="top-right">
        <span class="app-version" title="上位机软件版本">v{{ appVersion || "…" }}</span>
        <button
          type="button"
          class="btn btn-ghost btn-sm"
          :disabled="updateDialog"
          title="检查上位机新版本"
          @click="openUpdateDialog"
        >
          <Icon name="refresh" :size="14" />
          <span>检查更新</span>
        </button>
        <div class="status-pill" :class="statusPill.cls" role="status" aria-live="polite">
          <Icon v-if="statusPill.cls === 'busy'" name="loader" :size="15" class="spin" />
          <Icon v-else-if="statusPill.cls === 'ok'" name="check-circle" :size="15" />
          <Icon v-else-if="statusPill.cls === 'warn'" name="clock" :size="15" />
          <span v-else class="dot"></span>
          <span>{{ statusPill.text }}</span>
        </div>
      </div>
    </header>

    <div class="body">
      <aside class="side">
        <section class="card side-card">
          <div class="card-head">
            <span class="card-icon"><Icon name="cpu" :size="16" /></span>
            <h2>设备连接</h2>
          </div>

          <div class="field">
            <label for="port-select">串口</label>
            <div class="inline">
              <div class="select-wrap">
                <select id="port-select" v-model="port" :disabled="inputsLocked" :title="selectedPortText">
                  <option v-if="!ports.length" value="" disabled>未检测到可用串口</option>
                  <option v-for="p in ports" :key="p.name" :value="p.name">
                    {{ p.name }} — {{ p.description }}
                  </option>
                </select>
              </div>
              <button
                type="button"
                class="btn btn-icon"
                :disabled="inputsLocked || refreshingPorts"
                title="刷新串口列表"
                aria-label="刷新串口列表"
                @click="refreshPorts"
              >
                <Icon name="refresh" :size="15" :class="{ spin: refreshingPorts }" />
              </button>
            </div>
            <p v-if="!ports.length" class="field-hint">未找到串口时，请检查 USB 连接后点击右侧刷新</p>
          </div>

          <div class="grid-2">
            <div class="field">
              <label for="app-baud-select">波特率</label>
              <div class="select-wrap">
                <select id="app-baud-select" v-model="appBaud" :disabled="inputsLocked">
                  <option :value="9600">9600</option>
                  <option :value="19200">19200</option>
                  <option :value="38400">38400</option>
                  <option :value="115200">115200</option>
                </select>
              </div>
            </div>
            <div class="field">
              <label for="addr-input">设备地址</label>
              <input
                id="addr-input"
                class="num"
                :class="{ invalid: !validAddr }"
                type="number"
                min="1"
                max="247"
                v-model.number="addr"
                :disabled="inputsLocked"
              />
            </div>
          </div>
          <p v-if="!validAddr" class="field-error">设备地址需为 1~247 的整数</p>

          <div class="side-actions">
            <button
              type="button"
              class="btn wide connect-btn"
              :class="{ primary: !connected }"
              :disabled="!port || flashing || working || conn === 'connecting' || !validAddr"
              @click="doConnect"
            >
              <Icon v-if="conn === 'connecting'" name="loader" :size="16" class="spin" />
              <Icon v-else :name="connected ? 'power' : 'plug'" :size="16" />
              <span>{{ conn === "connecting" ? "连接中…" : connected ? "断开连接" : "连接设备" }}</span>
            </button>
            <button
              type="button"
              class="btn wide"
              :disabled="!connected || dev?.mode !== 'app' || flashing || working || conn !== 'connected'"
              title="远程重启设备并自动恢复连接"
              @click="doResetDevice"
            >
              <Icon name="rotate-ccw" :size="15" :class="{ spin: working && connected }" />
              <span>{{ working ? "正在处理…" : "复位设备" }}</span>
            </button>
          </div>

          <div v-if="connected && dev" class="dev-summary">
            <div class="dev-summary-head">
              <span>当前设备</span>
              <span class="mode-tag" :class="dev.mode === 'app' ? 'ok' : 'warn'">
                {{ dev.mode === "app" ? "正常运行" : "等待升级" }}
              </span>
            </div>
            <div class="kv-grid">
              <div class="kv">
                <span class="k">串口</span>
                <span class="v mono">{{ dev.port }}</span>
              </div>
              <div class="kv">
                <span class="k">地址</span>
                <span class="v mono">{{ dev.addr }}</span>
              </div>
              <div class="kv">
                <span class="k">波特率</span>
                <span class="v mono">{{ dev.appBaud }}</span>
              </div>
              <div v-if="dev.mode === 'app'" class="kv">
                <span class="k">固件</span>
                <span class="v mono">v{{ fmtVer(dev.version) }}</span>
              </div>
            </div>
          </div>

          <div class="note">
            <Icon name="info" :size="14" />
            <p>请单台直连设备，波特率自动切换。</p>
          </div>
        </section>

        <section class="card adv-card">
          <details>
            <summary>
              <span class="summary-left">
                <Icon name="sliders" :size="15" />
                <span>高级选项</span>
                <span class="tag-soft">调试</span>
              </span>
              <Icon name="chevron-down" :size="15" class="chev" />
            </summary>
            <div class="adv-body">
              <div class="field">
                <label for="bl-baud-select">升级波特率</label>
                <div class="select-wrap">
                  <select id="bl-baud-select" v-model="blBaud" :disabled="inputsLocked">
                    <option :value="115200">115200</option>
                    <option :value="9600">9600</option>
                  </select>
                </div>
              </div>
              <div class="adv-btns">
                <button
                  type="button"
                  class="btn"
                  :disabled="!port || !validAddr || working || flashing || conn === 'connecting'"
                  title="让正常运行的设备进入等待升级状态"
                  @click="doEnter"
                >
                  <Icon name="arrow-up-right" :size="14" />
                  <span>发送升级指令</span>
                </button>
                <button
                  type="button"
                  class="btn"
                  :disabled="!port || working || flashing || conn === 'connecting'"
                  title="重启等待升级状态的设备（旧固件完整则回到正常固件）"
                  @click="doReboot"
                >
                  <Icon name="rotate-ccw" :size="14" />
                  <span>复位 Bootloader</span>
                </button>
              </div>
              <p class="hint">仅供调试排障使用，正常升级无需操作。</p>
            </div>
          </details>
        </section>
      </aside>

      <main class="main">
        <nav v-if="visibleTabs.length > 1" class="tabs" aria-label="功能切换">
          <button
            v-for="t in visibleTabs"
            :key="t.key"
            type="button"
            class="tab"
            :class="{ active: activeTab === t.key }"
            @click="activeTab = t.key"
          >
            <Icon :name="tabIcon(t.key)" :size="15" />
            <span>{{ t.label }}</span>
            <span v-if="!t.ready" class="preview-tag" title="开发预览，尚未实现">预览</span>
          </button>
        </nav>

        <section class="tabcontent">
          <!-- 固件升级 -->
          <template v-if="activeTab === 'upgrade'">
            <div class="upgrade-wrap">
              <section class="card upgrade-card">
                <ol class="flow-steps" aria-label="升级步骤">
                  <li
                    class="flow-step"
                    :class="{ done: connected, active: !connected }"
                  >
                    <span class="step-circle">
                      <Icon v-if="connected" name="check" :size="13" />
                      <template v-else>1</template>
                    </span>
                    <span class="step-label">连接设备</span>
                  </li>
                  <li class="flow-line" :class="{ filled: connected }"></li>
                  <li
                    class="flow-step"
                    :class="{ done: !!fileBytes, active: connected && !fileBytes }"
                  >
                    <span class="step-circle">
                      <Icon v-if="fileBytes" name="check" :size="13" />
                      <template v-else>2</template>
                    </span>
                    <span class="step-label">选择升级包</span>
                  </li>
                  <li class="flow-line" :class="{ filled: !!fileBytes }"></li>
                  <li
                    class="flow-step"
                    :class="{
                      done: flashResult?.kind === 'success',
                      active: !flashResult && (canFlash || flashing),
                    }"
                  >
                    <span class="step-circle">
                      <Icon v-if="flashResult?.kind === 'success'" name="check" :size="13" />
                      <template v-else>3</template>
                    </span>
                    <span class="step-label">开始升级</span>
                  </li>
                </ol>

                <div class="section-head">
                  <div class="section-title">
                    <h3>固件升级包</h3>
                    <span class="ext-badge">.enc</span>
                  </div>
                  <button
                    v-if="fileBytes"
                    type="button"
                    class="link-btn"
                    :disabled="flashing"
                    @click="openFileDialog"
                  >
                    重新选择
                  </button>
                </div>

                <input
                  ref="fileInput"
                  type="file"
                  accept=".enc"
                  style="display: none"
                  @change="onFileChange"
                />

                <div
                  class="dropzone"
                  :class="{
                    dragging: dragOver,
                    'has-file': !!fileBytes,
                    locked: flashing,
                  }"
                  role="button"
                  :tabindex="flashing ? -1 : 0"
                  :aria-disabled="flashing"
                  :aria-label="fileName ? `已选择 ${fileName}，点击重新选择` : '选择或拖入固件升级包'"
                  @click="openFileDialog"
                  @keydown.enter.prevent="openFileDialog"
                  @keydown.space.prevent="openFileDialog"
                >
                  <template v-if="!fileBytes">
                    <div class="dz-icon">
                      <Icon name="file-up" :size="24" />
                    </div>
                    <div class="dz-title">
                      {{ dragOver ? "松开鼠标以选择升级包" : "点击选择或拖入固件升级包" }}
                    </div>
                    <div class="dz-sub">支持厂商随固件版本发放的 .enc 升级包</div>
                  </template>

                  <template v-else>
                    <div class="file-tile">
                      <div class="file-icon">
                        <Icon name="file-text" :size="22" />
                      </div>
                      <div class="file-meta">
                        <div class="file-name" :title="`${fileName}（${fileSize} 字节）`">
                          {{ fileName }}
                        </div>
                        <div class="file-sub">
                          <span>{{ fmtSize(fileSize) }}</span>
                          <span class="dot-sep">·</span>
                          <span class="check-inline">
                            <Icon name="check-circle" :size="13" />
                            文件检查通过
                          </span>
                        </div>
                      </div>
                    </div>
                    <div v-if="dragOver" class="dz-replace-hint">松开鼠标以替换升级包</div>
                  </template>
                </div>

                <div v-if="fileError" class="alert alert-error" role="alert">
                  <Icon name="alert-circle" :size="16" />
                  <span class="alert-text">{{ fileError }}</span>
                  <button
                    type="button"
                    class="icon-close"
                    aria-label="关闭提示"
                    @click="fileError = ''"
                  >
                    <Icon name="x" :size="14" />
                  </button>
                </div>

                <div
                  v-if="!flashing && !flashResult"
                  class="ready-strip"
                  :class="canFlash ? 'ok' : 'neutral'"
                >
                  <Icon :name="canFlash ? 'check-circle' : 'info'" :size="15" />
                  <span v-if="canFlash">设备与升级包已就绪，点击「开始升级」</span>
                  <span v-else-if="!connected">请先点击左侧「连接设备」</span>
                  <span v-else>设备已连接，请选择固件升级包</span>
                </div>

                <div class="action-row">
                  <button
                    type="button"
                    class="btn primary btn-lg start-btn"
                    :class="{ running: flashing }"
                    :disabled="!canFlash"
                    @click="doFlash"
                  >
                    <Icon v-if="flashing" name="loader" :size="17" class="spin" />
                    <Icon v-else name="upload" :size="17" />
                    <span>{{ flashing ? "升级中…" : "开始升级" }}</span>
                  </button>
                  <button
                    type="button"
                    class="btn danger btn-lg cancel-btn"
                    :disabled="!flashing || stage === 'end'"
                    :title="stage === 'end' ? '正在校验提交，请稍候' : '取消本次升级'"
                    @click="cancelFlash"
                  >
                    <Icon name="x" :size="15" />
                    <span>取消</span>
                  </button>
                </div>

                <div v-if="showProgress" class="flash-panel">
                  <ol class="stages" aria-label="升级进度阶段">
                    <template v-for="(s, i) in STAGE_STEPS" :key="s.key">
                      <li v-if="i > 0" class="stage-line" :class="{ filled: i <= activeStageIndex }"></li>
                      <li class="stage-item" :class="stageState(i)">
                        <span class="stage-dot">
                          <Icon
                            v-if="stageState(i) === 'done'"
                            name="check"
                            :size="12"
                          />
                          <Icon
                            v-else-if="stageState(i) === 'error' || stageState(i) === 'warn'"
                            name="x"
                            :size="12"
                          />
                          <span v-else-if="stageState(i) === 'active'" class="inner-dot"></span>
                          <template v-else>{{ i + 1 }}</template>
                        </span>
                        <span class="stage-label">{{ s.label }}</span>
                      </li>
                    </template>
                  </ol>

                  <div class="progress-head">
                    <span class="progress-title">{{ progressTitle }}</span>
                    <span class="pct mono" :class="flashResult?.kind">{{ progressPct }}<small>%</small></span>
                  </div>
                  <div
                    class="progress"
                    :class="{
                      indeterminate: isIndeterminate,
                      success: flashResult?.kind === 'success',
                      error: flashResult?.kind === 'error',
                      warn: flashResult?.kind === 'cancelled',
                    }"
                  >
                    <div class="bar" :style="{ width: isIndeterminate ? undefined : progressPct + '%' }"></div>
                  </div>
                  <div class="inforow">
                    <span v-if="total > 0" class="mono stat">
                      已写入 {{ block }} / {{ total }}
                    </span>
                    <span v-else class="stat">{{ isIndeterminate ? "正在建立写入会话…" : "" }}</span>
                    <span class="mono stat">已用时 {{ fmtElapsed(elapsedMs) }}</span>
                  </div>

                  <div
                    v-if="flashResult"
                    class="result-banner"
                    :class="flashResult.kind"
                    role="status"
                    aria-live="polite"
                  >
                    <Icon
                      :name="
                        flashResult.kind === 'success'
                          ? 'check-circle'
                          : flashResult.kind === 'error'
                            ? 'alert-circle'
                            : 'alert-triangle'
                      "
                      :size="18"
                    />
                    <p>{{ flashResult.message }}</p>
                  </div>
                </div>
              </section>
            </div>
          </template>

          <!-- 占位标签页（仅开发构建可见） -->
          <template v-else>
            <div class="card empty">
              <div class="empty-icon">
                <Icon :name="tabIcon(activeTab)" :size="28" />
              </div>
              <h3>{{ currentTab.label }}</h3>
              <p>{{ currentTab.desc }}</p>
              <span class="chip">{{ currentTab.regs }} · 开发预览</span>
            </div>
          </template>
        </section>
      </main>
    </div>

    <footer class="logstrip" :class="{ collapsed: !logOpen }">
      <div class="logbar">
        <div class="logbar-left">
          <Icon name="terminal" :size="15" />
          <span class="logtitle">日志</span>
          <span v-if="logs.length" class="log-count">{{ logs.length }}</span>
        </div>
        <div class="logbar-actions">
          <template v-if="logOpen">
            <button
              type="button"
              class="btn btn-ghost btn-sm"
              :disabled="!logs.length"
              title="复制全部日志到剪贴板"
              @click="copyLogs"
            >
              <Icon :name="copied ? 'check' : 'copy'" :size="13" />
              <span>{{ copied ? "已复制" : "复制" }}</span>
            </button>
            <button
              type="button"
              class="btn btn-ghost btn-sm"
              :disabled="!logs.length"
              title="清空日志显示"
              @click="clearLogs"
            >
              <Icon name="trash" :size="13" />
              <span>清空</span>
            </button>
          </template>
          <button
            type="button"
            class="btn btn-ghost btn-sm"
            :aria-expanded="logOpen"
            @click="logOpen = !logOpen"
          >
            <span>{{ logOpen ? "收起" : "展开" }}</span>
            <Icon name="chevron-down" :size="13" class="chev" :class="{ up: !logOpen }" />
          </button>
        </div>
      </div>
      <div v-show="logOpen" ref="logBox" class="log" role="log">
        <div v-if="!logs.length" class="log-empty">暂无日志</div>
        <div v-for="item in logs" :key="item.id" class="line" :class="item.level">
          <span class="ts">{{ item.time }}</span>
          <span class="msg">{{ item.text }}</span>
        </div>
      </div>
    </footer>

    <!-- 自升级弹窗：检查结果/新版本说明/下载进度都在这一处呈现 -->
    <div v-if="updateDialog" class="overlay" @click.self="closeUpdateDialog">
      <div class="modal-card" role="dialog" aria-modal="true" aria-label="软件更新">
        <div class="modal-head">
          <span class="card-icon"><Icon name="arrow-up-right" :size="15" /></span>
          <h2>软件更新</h2>
          <button
            type="button"
            class="icon-close"
            aria-label="关闭更新窗口"
            :disabled="installing"
            @click="closeUpdateDialog"
          >
            <Icon name="x" :size="14" />
          </button>
        </div>

        <div v-if="updatePhase === 'checking'" class="modal-body modal-center">
          <Icon name="loader" :size="18" class="spin" />
          <p>正在检查更新…</p>
        </div>

        <div v-else-if="updatePhase === 'latest'" class="modal-body modal-center">
          <Icon name="check-circle" :size="18" class="ok-icon" />
          <p>已是最新版本（v{{ appVersion }}）</p>
        </div>

        <div v-else-if="updatePhase === 'error'" class="modal-body modal-center">
          <Icon name="alert-circle" :size="18" class="err-icon" />
          <p>{{ updateMsg }}</p>
          <button type="button" class="btn" :disabled="installing" @click="runCheck">重试</button>
        </div>

        <div v-else-if="pendingUpdateView" class="modal-body">
          <p class="update-title">发现新版本 v{{ pendingUpdateView.version }}</p>
          <p class="update-sub">当前版本 v{{ appVersion }}</p>
          <pre v-if="pendingUpdateView.body" class="update-notes">{{ pendingUpdateView.body }}</pre>
          <p v-if="updateBlockedByFlash" class="update-warn">
            <Icon name="alert-triangle" :size="14" />
            <span>固件升级或设备复位正在进行，请等它结束后再安装。</span>
          </p>
          <p v-else class="update-hint">下载并校验签名后会自动安装：上位机会关闭，安装完成后自动重新打开。</p>
          <div class="modal-actions">
            <button type="button" class="btn" :disabled="installing" @click="closeUpdateDialog">
              <span>稍后</span>
            </button>
            <button
              type="button"
              class="btn primary"
              :disabled="installing || updateBlockedByFlash"
              @click="installUpdate"
            >
              <Icon v-if="installing" name="loader" :size="15" class="spin" />
              <Icon v-else name="arrow-up-right" :size="15" />
              <span>{{ installText || "下载并安装" }}</span>
            </button>
          </div>
          <div
            v-if="installing"
            class="update-bar"
            :class="{ indeterminate: !installPercent }"
            role="progressbar"
            :aria-valuenow="installPercent"
            aria-valuemin="0"
            aria-valuemax="100"
          >
            <div class="update-bar-fill" :style="{ width: (installPercent || 8) + '%' }"></div>
          </div>
        </div>
      </div>
    </div>
  </div>
</template>
