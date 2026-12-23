<script setup lang="ts">
import { computed, nextTick, onMounted, onUnmounted, ref } from "vue";
import { Channel, invoke } from "@tauri-apps/api/core";

type FlashEvent =
  | { type: "stage"; stage: string }
  | { type: "progress"; block: number; total: number; elapsed_ms: number }
  | { type: "log"; message: string }
  | { type: "done"; message: string; elapsed_ms: number }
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

// 功能标签页：ready=false 的先占位（寄存器段见占位页说明）
type TabDef = { key: string; label: string; ready: boolean; desc?: string; regs?: string };
const TABS: TabDef[] = [
  { key: "upgrade", label: "固件升级", ready: true },
  { key: "live", label: "实时数据", ready: false, desc: "轮询压力 / 重量 / 温度 / 原始码 / 状态位，实时曲线展示", regs: "寄存器 0x0000~0x0007" },
  { key: "params", label: "参数设置", ready: false, desc: "读写 P9、油缸直径、量程、从站地址、波特率等参数（写后立即落盘）", regs: "寄存器 0x0010~0x001B" },
  { key: "calib", label: "485 标定", ready: false, desc: "远程标定向导：加载 M/N、采点、进度与结果提交", regs: "寄存器 0x0200~0x0209" },
];

const activeTab = ref<string>("upgrade");
const logOpen = ref(true);

const STAGE_TEXT: Record<string, string> = {
  ping: "握手",
  begin: "准备写入",
  data: "写入数据",
  end: "校验提交",
};

// ── 连接设置（应用侧参数；升级时的波特率切换由程序自动完成） ──
const ports = ref<PortInfo[]>([]);
const port = ref("");
const appBaud = ref(9600);
const addr = ref(1);
const blBaud = ref(115200);
const keyHex = ref("");

const conn = ref<"disconnected" | "connecting" | "connected">("disconnected");
const dev = ref<DeviceView | null>(null);

const fileName = ref("");
const fileSize = ref(0);
const dragOver = ref(false);
const fileInput = ref<HTMLInputElement | null>(null);
let fileBytes: Uint8Array | null = null;

const flashing = ref(false);
const working = ref(false); // 高级调试按钮进行中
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
const canFlash = computed(
  () => connected.value && !!fileBytes && !flashing.value
);
const showProgress = computed(() => flashing.value || total.value > 0);

const statusPill = computed(() => {
  if (flashing.value) return { cls: "warn", text: "升级中…" };
  if (connected.value && dev.value?.mode === "app") {
    const v = dev.value.version ?? 0;
    return { cls: "ok", text: `已连接 · 固件 v${v >> 8}.${v & 255}` };
  }
  if (connected.value) return { cls: "warn", text: "已连接 · 等待升级" };
  return { cls: "off", text: "未连接" };
});

function addLog(message: string) {
  const ts = new Date().toLocaleTimeString("zh-CN", { hour12: false });
  logs.value.push(`[${ts}] ${message}`);
  if (logs.value.length > 500) logs.value.splice(0, logs.value.length - 500);
  nextTick(() => logBox.value?.scrollTo({ top: logBox.value.scrollHeight }));
}

async function refreshPorts() {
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

async function loadFile(f: File) {
  if (!/\.(hex|bin|enc)$/i.test(f.name)) {
    addLog("仅支持 .enc（推荐，预加密）/ .hex / .bin 文件");
    return;
  }
  fileBytes = new Uint8Array(await f.arrayBuffer());
  fileName.value = f.name;
  fileSize.value = f.size;
  addLog(`已选择固件 ${f.name}（${f.size} 字节）`);
}

async function onFileChange(e: Event) {
  const input = e.target as HTMLInputElement;
  const f = input.files?.[0];
  if (!f) return;
  await loadFile(f);
  input.value = "";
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

/** 远程软复位设备（0x0023，仅正常固件可用）：设备重启后自动重连 */
async function doResetDevice() {
  if (!connected.value || dev.value?.mode !== "app" || flashing.value) return;
  try {
    await invoke("reset_device", {
      port: port.value,
      appBaud: appBaud.value,
      addr: addr.value,
    });
    addLog("已发送复位指令，设备重启中…");
  } catch (e) {
    addLog(`复位指令未确认：${e}（固件需支持 0x0023）`);
    return;
  }
  conn.value = "connecting"; // 避免保活轮询在这段窗口误报"连接丢失"
  setTimeout(async () => {
    try {
      const v = await invoke<DeviceView>("connect_device", {
        port: port.value,
        appBaud: appBaud.value,
        blBaud: blBaud.value,
        addr: addr.value,
      });
      dev.value = v;
      conn.value = "connected";
      addLog(
        `设备已重启并重新连接（固件 v${(v.version ?? 0) >> 8}.${(v.version ?? 0) & 255}）`
      );
    } catch {
      conn.value = "disconnected";
      dev.value = null;
      addLog("设备重启后未连上，请手动重新连接");
    }
  }, 2500);
}

/** 连接 / 断开设备 */
async function doConnect() {
  if (!port.value || flashing.value) return;
  if (connected.value) {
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
  conn.value = "connecting";
  try {
    const v = await invoke<DeviceView>("connect_device", {
      port: port.value,
      appBaud: appBaud.value,
      blBaud: blBaud.value,
      addr: addr.value,
    });
    dev.value = v;
    conn.value = "connected";
    addLog(
      v.mode === "app"
        ? `已连接 ${v.port}（固件 v${(v.version ?? 0) >> 8}.${(v.version ?? 0) & 255}）`
        : `已连接 ${v.port}（设备等待升级）`
    );
  } catch (e) {
    conn.value = "disconnected";
    addLog(`连接失败：${e}`);
  }
}

/** 保活轮询：失联自动置为未连接 */
async function refreshStatus() {
  if (flashing.value || conn.value === "connecting") return;
  try {
    const v = await invoke<DeviceView>("device_status");
    if (v.connected) {
      dev.value = v;
      if (!connected.value) conn.value = "connected";
    } else if (connected.value) {
      conn.value = "disconnected";
      dev.value = null;
      addLog("设备连接丢失，请重新连接");
    }
  } catch {
    /* 忽略单次轮询失败 */
  }
}

// ── 高级调试 ──
async function doEnter() {
  if (!port.value || working.value) return;
  working.value = true;
  try {
    await invoke("enter_bootloader", {
      port: port.value,
      appBaud: appBaud.value,
      addr: addr.value,
    });
    addLog("已发送升级指令，设备复位中（稍后重新连接即显示“等待升级”）");
    if (connected.value) await invoke("disconnect_device").catch(() => {});
    conn.value = "disconnected";
    dev.value = null;
  } catch (e) {
    addLog(`升级指令未确认：${e}`);
  } finally {
    working.value = false;
  }
}

async function doReboot() {
  if (!port.value || working.value) return;
  working.value = true;
  try {
    await invoke("reboot_bootloader", { port: port.value, baud: blBaud.value });
    addLog("已请求 Bootloader 复位（旧镜像完整则回到正常固件）");
  } catch (e) {
    addLog(`复位失败：${e}（仅升级模式下有效）`);
  } finally {
    working.value = false;
  }
}

function cancelFlash() {
  invoke("cancel_flash").catch(() => {});
  addLog("已请求取消，等待当前块结束…");
}

async function doFlash() {
  if (!canFlash.value || flashing.value) return;
  flashing.value = true;
  stage.value = "";
  block.value = 0;
  total.value = 0;
  elapsedMs.value = 0;
  addLog(`开始升级 ${fileName.value} …`);

  const channel = new Channel<FlashEvent>();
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
        flashing.value = false;
        stage.value = "";
        // Rust 侧已自动恢复连接，2 秒后刷新一次状态
        setTimeout(refreshStatus, 2000);
        break;
      case "error":
        addLog(`✘ ${ev.message}`);
        flashing.value = false;
        stage.value = "";
        setTimeout(refreshStatus, 2000);
        break;
    }
  };

  try {
    await invoke("flash_firmware", {
      args: {
        port: port.value,
        blBaud: blBaud.value,
        fileName: fileName.value,
        image: Array.from(fileBytes!),
        appBaud: appBaud.value,
        addr: addr.value,
        keyHex: keyHex.value.trim() || null,
      },
      channel,
    });
  } catch (e) {
    addLog(`升级任务启动失败：${e}`);
    flashing.value = false;
  }
}

let pollTimer: number | undefined;
onMounted(() => {
  refreshPorts();
  pollTimer = window.setInterval(refreshStatus, 3000);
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
              <select v-model="port" :disabled="connected">
                <option v-for="p in ports" :key="p.name" :value="p.name">
                  {{ p.name }} — {{ p.description }}
                </option>
              </select>
              <button class="btn" :disabled="connected" @click="refreshPorts">刷新</button>
            </div>
          </div>
          <div class="field">
            <label>波特率</label>
            <select v-model="appBaud" :disabled="connected">
              <option :value="9600">9600</option>
              <option :value="19200">19200</option>
              <option :value="38400">38400</option>
              <option :value="115200">115200</option>
            </select>
          </div>
          <div class="field">
            <label>设备地址</label>
            <input
              class="num"
              type="number"
              min="1"
              max="247"
              v-model.number="addr"
              :disabled="connected"
            />
          </div>
          <button
            class="btn wide connect"
            :class="{ primary: !connected }"
            :disabled="!port || flashing"
            @click="doConnect"
          >
            {{ conn === "connecting" ? "连接中…" : connected ? "断开连接" : "连接设备" }}
          </button>
          <button
            class="btn wide"
            :disabled="!connected || dev?.mode !== 'app' || flashing"
            title="远程软复位（写 0x0023），设备自动回到正常固件并重连"
            @click="doResetDevice"
          >
            复位设备
          </button>
          <p class="hint">
            升级时程序自动完成模式切换与波特率切换，结束后自动恢复连接。
          </p>
        </section>

        <section class="card">
          <details>
            <summary>高级选项</summary>
            <div class="field">
              <label>升级波特率</label>
              <select v-model="blBaud" :disabled="connected">
                <option :value="115200">115200</option>
                <option :value="9600">9600</option>
              </select>
            </div>
            <div class="field">
              <label>自定义密钥</label>
              <input
                type="text"
                v-model="keyHex"
                placeholder="64 位十六进制，留空用内置"
                spellcheck="false"
              />
            </div>
            <div class="btnrow debug">
              <button class="btn" :disabled="!port || working || flashing" @click="doEnter">
                发送升级指令
              </button>
              <button class="btn" :disabled="!port || working || flashing" @click="doReboot">
                复位 Bootloader
              </button>
            </div>
          </details>
        </section>
      </aside>

      <main class="main">
        <nav class="tabs">
          <button
            v-for="t in TABS"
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
          <!-- 固件升级（已实现） -->
          <template v-if="activeTab === 'upgrade'">
            <div
              class="card dropzone"
              :class="{ dragging: dragOver }"
              @dragover.prevent="dragOver = true"
              @dragleave.prevent="onDragLeave"
              @drop.prevent="onDrop"
            >
              <div class="field">
                <label>固件文件（.enc 推荐，预加密 / .hex / .bin，可拖入窗口）</label>
                <div class="inline">
                  <input
                    ref="fileInput"
                    type="file"
                    accept=".enc,.hex,.bin"
                    style="display: none"
                    @change="onFileChange"
                  />
                  <button class="btn" @click="fileInput?.click()">选择文件</button>
                  <span v-if="fileName" class="chip file loaded">{{ fileName }}（{{ fileSize }} B）</span>
                  <span v-else class="placeholder">未选择固件</span>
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
                {{ fileName ? "固件已就绪，连接设备后即可开始升级。" : "连接设备后即可开始升级。" }}
              </p>
            </div>
          </template>

          <!-- 占位标签页 -->
          <template v-else>
            <div class="card empty">
              <div class="empty-icon">◇</div>
              <h3>{{ TABS.find((t) => t.key === activeTab)?.label }}</h3>
              <p>{{ TABS.find((t) => t.key === activeTab)?.desc }}</p>
              <span class="chip">{{ TABS.find((t) => t.key === activeTab)?.regs }} · 待实现</span>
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
