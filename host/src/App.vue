<script setup lang="ts">
import { computed, nextTick, onMounted, ref } from "vue";
import { Channel, invoke } from "@tauri-apps/api/core";

type FlashEvent =
  | { type: "stage"; stage: string }
  | { type: "progress"; block: number; total: number; elapsed_ms: number }
  | { type: "log"; message: string }
  | { type: "done"; message: string; elapsed_ms: number }
  | { type: "error"; message: string };

const STAGE_TEXT: Record<string, string> = {
  ping: "检测设备（PING）",
  begin: "发送 BEGIN",
  data: "写入数据块",
  end: "提交（END）",
};

// 连接设置 = 应用侧参数（升级时程序自动切到升级波特率）
type PortInfo = { name: string; description: string };
const ports = ref<PortInfo[]>([]);
const port = ref("");
const appBaud = ref(9600);
const addr = ref(1);
const blBaud = ref(115200);
const keyHex = ref("");

const appOnline = ref(false);
const appVersion = ref("");
const blOnline = ref(false);

const fileName = ref("");
const fileSize = ref(0);
let fileBytes: Uint8Array | null = null;

const flashing = ref(false);
const working = ref(false);
const stage = ref("");
const block = ref(0);
const total = ref(0);
const elapsedMs = ref(0);
const logs = ref<string[]>([]);
const logBox = ref<HTMLElement | null>(null);

const progressPct = computed(() =>
  total.value > 0 ? Math.round((block.value / total.value) * 100) : 0
);
const canFlash = computed(() => !!port.value && !!fileBytes && !flashing.value);
const showProgress = computed(() => flashing.value || total.value > 0);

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
    addLog(
      `串口列表：${ports.value.map((p) => `${p.name}（${p.description}）`).join("、") || "（无）"}`
    );
  } catch (e) {
    addLog(`枚举串口失败：${e}`);
  }
}

async function onFileChange(e: Event) {
  const input = e.target as HTMLInputElement;
  const f = input.files?.[0];
  if (!f) return;
  if (!/\.(hex|bin)$/i.test(f.name)) {
    addLog("仅支持 .hex / .bin 文件");
    input.value = "";
    return;
  }
  fileBytes = new Uint8Array(await f.arrayBuffer());
  fileName.value = f.name;
  fileSize.value = f.size;
  addLog(`已选择固件 ${f.name}（${f.size} 字节）`);
}

/** 检测设备：先查应用（Modbus 读版本），再查 Bootloader（115200 PING） */
async function checkDevice(logIt = true) {
  if (!port.value || working.value) return;
  working.value = true;
  appOnline.value = false;
  appVersion.value = "";
  blOnline.value = false;
  try {
    const v = await invoke<number>("check_connection", {
      port: port.value,
      appBaud: appBaud.value,
      addr: addr.value,
    });
    appOnline.value = true;
    appVersion.value = `v${v >> 8}.${v & 0xff}`;
  } catch {
    /* 应用离线 */
  }
  try {
    await invoke("ping_bootloader", { port: port.value, baud: blBaud.value });
    blOnline.value = true;
  } catch {
    /* 不在升级模式 */
  }
  if (logIt) {
    const parts = [
      appOnline.value ? `应用在线（${appVersion.value}）` : "应用无应答",
      blOnline.value ? "Bootloader 可达" : "Bootloader 无应答",
    ];
    addLog(`设备检测：${parts.join("，")}`);
  }
  working.value = false;
}

async function doEnter() {
  if (!port.value || working.value) return;
  working.value = true;
  try {
    await invoke("enter_bootloader", {
      port: port.value,
      appBaud: appBaud.value,
      addr: addr.value,
    });
    addLog("已发送进入 Bootloader 指令，设备复位进入升级模式");
  } catch (e) {
    addLog(`进入指令未确认：${e}（设备可能已在 Bootloader）`);
  } finally {
    working.value = false;
  }
}

async function doReboot() {
  if (!port.value || working.value) return;
  working.value = true;
  try {
    await invoke("reboot_device", { port: port.value, baud: blBaud.value });
    addLog("已请求复位，设备即将重启");
  } catch (e) {
    addLog(`复位失败：${e}`);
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
  addLog(`开始升级 ${fileName.value}（将自动切换波特率）…`);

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
        // 设备已复位回应用：稍后自动刷新在线状态
        setTimeout(() => checkDevice(false), 2000);
        break;
      case "error":
        addLog(`✘ ${ev.message}`);
        flashing.value = false;
        stage.value = "";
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

onMounted(refreshPorts);

function fmtElapsed(ms: number): string {
  return `${(ms / 1000).toFixed(1)} s`;
}
</script>

<template>
  <div class="app">
    <header class="topbar">
      <div class="title">
        <h1>2088 上位机</h1>
        <span class="sub">固件升级 · 协议 v3</span>
      </div>
      <div class="chips">
        <span class="chip" :class="appOnline ? 'ok' : 'off'">
          ● 应用 {{ appOnline ? `在线 ${appVersion}` : "离线" }}
        </span>
        <span class="chip" :class="blOnline ? 'warn' : 'off'">
          ● Bootloader {{ blOnline ? "可达" : "—" }}
        </span>
        <span v-if="flashing" class="chip warn">升级中…</span>
      </div>
    </header>

    <div class="body">
      <aside class="side">
        <section class="card">
          <h2>连接</h2>
          <div class="field">
            <label>串口</label>
            <div class="inline">
              <select v-model="port">
                <option v-for="p in ports" :key="p.name" :value="p.name">
                  {{ p.name }} — {{ p.description }}
                </option>
              </select>
              <button class="btn" @click="refreshPorts">刷新</button>
            </div>
          </div>
          <div class="field">
            <label>应用波特率</label>
            <select v-model="appBaud">
              <option :value="9600">9600</option>
              <option :value="19200">19200</option>
              <option :value="38400">38400</option>
              <option :value="115200">115200</option>
            </select>
          </div>
          <div class="field">
            <label>从站地址</label>
            <input class="num" type="number" min="1" max="247" v-model.number="addr" />
          </div>
          <button class="btn wide" :disabled="!port || working || flashing" @click="checkDevice()">
            {{ working ? "检测中…" : "检测设备" }}
          </button>
          <p class="hint">
            升级自动切换波特率：发进入指令（应用波特率）→ 切升级波特率刷写 → 设备复位回应用。
          </p>
        </section>

        <section class="card">
          <details>
            <summary>高级选项</summary>
            <div class="field">
              <label>升级波特率</label>
              <select v-model="blBaud">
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
          </details>
        </section>
      </aside>

      <main class="main">
        <section class="card">
          <h2>固件升级</h2>
          <div class="field">
            <label>固件文件（.hex / .bin）</label>
            <div class="inline">
              <input type="file" accept=".hex,.bin" @change="onFileChange" />
              <span v-if="fileName" class="chip">{{ fileName }}（{{ fileSize }} B）</span>
            </div>
          </div>
          <div class="btnrow">
            <button class="btn primary" :disabled="!canFlash" @click="doFlash">
              {{ flashing ? "升级中…" : "开始升级" }}
            </button>
            <button class="btn danger" :disabled="!flashing" @click="cancelFlash">取消</button>
            <span class="gap"></span>
            <button class="btn" :disabled="!port || working || flashing" @click="doEnter">
              进入升级模式
            </button>
            <button class="btn" :disabled="!port || working || flashing" @click="doReboot">
              复位设备
            </button>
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
        </section>

        <section class="card grow">
          <h2>日志</h2>
          <div ref="logBox" class="log">
            <div v-for="(line, i) in logs" :key="i" class="line">{{ line }}</div>
          </div>
        </section>
      </main>
    </div>
  </div>
</template>
