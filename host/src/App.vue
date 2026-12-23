<script setup lang="ts">
import { computed, nextTick, onMounted, onUnmounted, ref } from "vue";
import { Channel, invoke } from "@tauri-apps/api/core";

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
const logOpen = ref(true);

const STAGE_TEXT: Record<string, string> = {
  ping: "握手",
  begin: "准备写入",
  data: "写入数据",
  end: "校验提交",
};

// 与固件应用区上限一致（仅做选文件本地预检，最终校验由 Rust 侧完成）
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
const dragOver = ref(false);
const fileInput = ref<HTMLInputElement | null>(null);
// 必须是响应式 ref：canFlash computed 依赖它，否则“先连接再选文件”时按钮不刷新
const fileBytes = ref<Uint8Array | null>(null);

const flashing = ref(false);
const working = ref(false); // 复位/高级调试动作进行中（含后端自动重连）
const stage = ref("");
const block = ref(0);
const total = ref(0);
const elapsedMs = ref(0);
const logs = ref<string[]>([]);
const logBox = ref<HTMLElement | null>(null);

const progressPct = computed(() =>
  total.value > 0 ? Math.round((block.value / total.value) * 100) : 0
);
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
const showProgress = computed(() => flashing.value || total.value > 0);

const statusPill = computed(() => {
  if (flashing.value) return { cls: "warn", text: "升级中…" };
  if (conn.value === "connecting" || working.value) return { cls: "warn", text: "正在连接/复位…" };
  if (connected.value && dev.value?.mode === "app") {
    return { cls: "ok", text: `已连接 · 固件 v${fmtVer(dev.value.version)}` };
  }
  if (connected.value) return { cls: "warn", text: "已连接 · 等待升级" };
  return { cls: "off", text: "未连接" };
});

function fmtVer(v: number | null | undefined): string {
  const n = v ?? 0;
  return `${n >> 8}.${n & 255}`;
}

function addLog(message: string) {
  const ts = new Date().toLocaleTimeString("zh-CN", { hour12: false });
  logs.value.push(`[${ts}] ${message}`);
  if (logs.value.length > 500) logs.value.splice(0, logs.value.length - 500);
  nextTick(() => logBox.value?.scrollTo({ top: logBox.value.scrollHeight }));
}

// 递增令牌：让过期的异步连接/轮询结果无法覆盖较新的用户操作
let connSeq = 0;
let statusInFlight = false;

async function refreshPorts() {
  if (inputsLocked.value) return;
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
    addLog(`枚举串口失败：${e}`);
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
  if (!/\.enc$/i.test(f.name)) {
    addLog("仅支持厂商提供的 .enc 固件升级包");
    return;
  }
  try {
    const bytes = new Uint8Array(await f.arrayBuffer());
    const err = validateEncHeader(bytes);
    if (err) {
      addLog(fileBytes.value ? `${err}（已保留原选择的 ${fileName.value}）` : err);
      return;
    }
    fileBytes.value = bytes;
    fileName.value = f.name;
    fileSize.value = f.size;
    addLog(`已选择固件升级包 ${f.name}（${f.size} 字节）`);
  } catch (e) {
    addLog(`读取文件失败：${e}`);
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

function onDragOver() {
  if (!flashing.value) dragOver.value = true;
}

function onDrop(e: DragEvent) {
  dragOver.value = false;
  if (flashing.value) return;
  const f = e.dataTransfer?.files?.[0];
  if (f) void loadFile(f);
}

function onDragLeave(e: DragEvent) {
  // 鼠标移到子元素上也会触发 dragleave：只有真正离开卡片才取消高亮
  const card = e.currentTarget as HTMLElement;
  if (e.relatedTarget && card.contains(e.relatedTarget as Node)) return;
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

/** 远程软复位设备（0x0023）：后端发指令并等设备重启重连后直接返回结果，无前端裸定时器 */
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
          : "设备已重启并重新连接（当前等待升级）"
      );
    } else {
      dev.value = null;
      conn.value = "disconnected";
      addLog("设备重启后暂未连上，请稍后点击「连接设备」");
    }
  } catch (e) {
    if (seq !== connSeq) return;
    addLog(`复位未成功：${e}`);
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
    addLog("设备地址无效：请输入 1~247 的整数");
    return;
  }
  conn.value = "connecting";
  const seq = ++connSeq;
  const v = await invokeConnect();
  if (seq !== connSeq) return;
  if (!v) {
    conn.value = "disconnected";
    dev.value = null;
    addLog("连接失败：设备无应答（请检查串口占用、波特率、地址与 RS485 接线）");
    return;
  }
  dev.value = v;
  conn.value = "connected";
  addLog(
    v.mode === "app"
      ? `已连接 ${v.port}（固件 v${fmtVer(v.version)}）`
      : `已连接 ${v.port}（设备等待升级）`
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
      addLog("设备连接丢失，请重新连接");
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
      addLog(`已连接 ${v.port}（设备等待升级）`);
    } else {
      dev.value = null;
      conn.value = "disconnected";
      addLog("设备暂未应答，请稍后手动点击「连接设备」");
    }
  } catch (e) {
    addLog(`升级指令未确认：${e}`);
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
          : "设备已重新连接（当前等待升级）"
      );
    } else {
      dev.value = null;
      conn.value = "disconnected";
      addLog("设备暂未应答，请稍后手动点击「连接设备」");
    }
  } catch (e) {
    addLog(`复位失败：${e}（仅设备处于等待升级状态时可用）`);
  } finally {
    working.value = false;
  }
}

function cancelFlash() {
  invoke("cancel_flash").catch(() => {});
  addLog("已请求取消，正在结束当前操作…");
}

async function doFlash() {
  if (!canFlash.value || !fileBytes.value) return;
  flashing.value = true;
  stage.value = "";
  block.value = 0;
  total.value = 0;
  elapsedMs.value = 0;
  addLog(`开始升级 ${fileName.value} …`);

  const channel = new Channel<FlashEvent>();
  const finish = () => {
    flashing.value = false;
    stage.value = "";
    syncAfterFlash();
  };
  channel.onmessage = (ev) => {
    switch (ev.type) {
      case "log":
        addLog(ev.message);
        break;
      case "stage":
        stage.value = ev.stage;
        addLog(`—— ${STAGE_TEXT[ev.stage] ?? ev.stage} ——`);
        break;
      case "progress":
        block.value = ev.block;
        total.value = ev.total;
        elapsedMs.value = ev.elapsed_ms;
        break;
      case "done":
        addLog(`✔ ${ev.message}`);
        finish();
        break;
      case "cancelled":
        addLog(ev.message);
        finish();
        break;
      case "error":
        addLog(`✘ ${ev.message}`);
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
    addLog(`升级任务启动失败：${e}`);
    finish();
  }
}

let pollTimer: number | undefined;
onMounted(() => {
  void refreshPorts();
  pollTimer = window.setInterval(() => void refreshStatus(), 3000);
});
onUnmounted(() => clearInterval(pollTimer));

function fmtElapsed(ms: number): string {
  return `${(ms / 1000).toFixed(1)} s`;
}
</script>

<template>
  <div class="app">
    <header class="topbar">
      <div class="title">
        <h1>2088 上位机</h1>
      </div>
      <span class="chip status" :class="statusPill.cls">{{ statusPill.text }}</span>
    </header>

    <div class="body">
      <aside class="side">
        <section class="card">
          <h2>设备</h2>
          <div class="field">
            <label>串口</label>
            <div class="inline">
              <select v-model="port" :disabled="inputsLocked">
                <option v-for="p in ports" :key="p.name" :value="p.name">
                  {{ p.name }} — {{ p.description }}
                </option>
              </select>
              <button class="btn" :disabled="inputsLocked" @click="refreshPorts">刷新</button>
            </div>
          </div>
          <div class="field">
            <label>波特率</label>
            <select v-model="appBaud" :disabled="inputsLocked">
              <option :value="9600">9600</option>
              <option :value="19200">19200</option>
              <option :value="38400">38400</option>
              <option :value="115200">115200</option>
            </select>
          </div>
          <div class="field">
            <label>设备地址（1~247）</label>
            <input
              class="num"
              type="number"
              min="1"
              max="247"
              v-model.number="addr"
              :disabled="inputsLocked"
            />
          </div>
          <button
            class="btn wide connect"
            :class="{ primary: !connected }"
            :disabled="!port || flashing || working || conn === 'connecting' || !validAddr"
            @click="doConnect"
          >
            {{ conn === "connecting" ? "连接中…" : connected ? "断开连接" : "连接设备" }}
          </button>
          <button
            class="btn wide"
            :disabled="!connected || dev?.mode !== 'app' || flashing || working || conn !== 'connected'"
            title="远程软复位设备并自动恢复连接（需固件支持 0x0023）"
            @click="doResetDevice"
          >
            {{ working ? "复位重连中…" : "复位设备" }}
          </button>
          <p class="hint">
            升级时请单台直连设备。程序自动完成模式与波特率切换，结束后自动恢复连接。
          </p>
        </section>

        <section class="card">
          <details>
            <summary>高级选项</summary>
            <div class="field">
              <label>升级波特率</label>
              <select v-model="blBaud" :disabled="inputsLocked">
                <option :value="115200">115200</option>
                <option :value="9600">9600</option>
              </select>
            </div>
            <div class="btnrow debug">
              <button
                class="btn"
                :disabled="!port || !validAddr || working || flashing || conn === 'connecting'"
                @click="doEnter"
              >
                发送升级指令
              </button>
              <button
                class="btn"
                :disabled="!port || working || flashing || conn === 'connecting'"
                @click="doReboot"
              >
                复位 Bootloader
              </button>
            </div>
          </details>
        </section>
      </aside>

      <main class="main">
        <nav v-if="visibleTabs.length > 1" class="tabs">
          <button
            v-for="t in visibleTabs"
            :key="t.key"
            class="tab"
            :class="{ active: activeTab === t.key }"
            @click="activeTab = t.key"
          >
            {{ t.label }}
            <span v-if="!t.ready" class="dot" title="待实现"></span>
          </button>
        </nav>

        <section class="tabcontent">
          <!-- 固件升级 -->
          <template v-if="activeTab === 'upgrade'">
            <div
              class="card dropzone"
              :class="{ dragging: dragOver }"
              @dragover.prevent="onDragOver"
              @dragleave.prevent="onDragLeave"
              @drop.prevent="onDrop"
            >
              <div class="field">
                <label>固件升级包（.enc，可拖入窗口）</label>
                <div class="inline">
                  <input
                    ref="fileInput"
                    type="file"
                    accept=".enc"
                    style="display: none"
                    @change="onFileChange"
                  />
                  <button class="btn" :disabled="flashing" @click="fileInput?.click()">选择文件</button>
                  <span v-if="fileName" class="chip file loaded" :title="fileName">
                    {{ fileName }}（{{ fileSize }} B）
                  </span>
                  <span v-else class="placeholder">未选择固件升级包</span>
                </div>
              </div>
              <div class="btnrow">
                <button class="btn primary" :disabled="!canFlash" @click="doFlash">
                  {{ flashing ? "升级中…" : "开始升级" }}
                </button>
                <button class="btn danger" :disabled="!flashing" @click="cancelFlash">取消</button>
              </div>
              <div v-if="showProgress" class="progressrow">
                <div class="progress">
                  <div class="bar" :style="{ width: progressPct + '%' }"></div>
                </div>
                <span class="mono pct">{{ progressPct }}%</span>
              </div>
              <div v-if="showProgress" class="inforow">
                <span v-if="stage" class="stage">{{ STAGE_TEXT[stage] ?? stage }}</span>
                <span v-if="total > 0" class="mono">
                  块 {{ block }}/{{ total }} · 已用 {{ fmtElapsed(elapsedMs) }}
                </span>
              </div>
              <p v-if="!connected && !flashing" class="hint">
                {{ fileName ? "升级包已就绪，连接设备后即可开始升级。" : "连接设备后即可开始升级。" }}
              </p>
            </div>
          </template>

          <!-- 占位标签页（仅开发构建可见） -->
          <template v-else>
            <div class="card empty">
              <div class="empty-icon">◇</div>
              <h3>{{ TABS.find((t) => t.key === activeTab)?.label }}</h3>
              <p>{{ TABS.find((t) => t.key === activeTab)?.desc }}</p>
              <span class="chip">{{ TABS.find((t) => t.key === activeTab)?.regs }} · 开发预览</span>
            </div>
          </template>
        </section>
      </main>
    </div>

    <footer class="logstrip" :class="{ collapsed: !logOpen }">
      <div class="logbar">
        <span class="logtitle">日志</span>
        <button class="btn mini" @click="logOpen = !logOpen">
          {{ logOpen ? "收起 ▾" : "展开 ▴" }}
        </button>
      </div>
      <div v-show="logOpen" ref="logBox" class="log">
        <div v-for="(line, i) in logs" :key="i" class="line">{{ line }}</div>
      </div>
    </footer>
  </div>
</template>
