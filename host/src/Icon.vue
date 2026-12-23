<script setup lang="ts">
import { computed } from "vue";

/**
 * 内置线性图标集（Feather / Lucide 风格，24x24 viewBox，统一 1.8 描边）。
 * 纯矢量、零外部依赖，离线环境可用。
 */
type IconDef = {
  p?: string[];
  c?: [number, number, number][];
  r?: [number, number, number, number, number?][];
};

const ICONS: Record<string, IconDef> = {
  plug: {
    p: ["M12 22v-5", "M9 8V2", "M15 8V2"],
    r: [[6, 8, 12, 9, 3]],
  },
  power: {
    p: ["M18.36 6.64a9 9 0 1 1-12.73 0", "M12 2v10"],
  },
  cpu: {
    r: [
      [4, 4, 16, 16, 2],
      [9, 9, 6, 6, 1],
    ],
    p: ["M9 1v3", "M15 1v3", "M9 20v3", "M15 20v3", "M20 9h3", "M20 14h3", "M1 9h3", "M1 14h3"],
  },
  refresh: {
    p: ["M23 4v6h-6", "M20.49 15a9 9 0 1 1-2.12-9.36L23 10"],
  },
  "rotate-ccw": {
    p: ["M1 4v6h6", "M3.51 15a9 9 0 1 0 2.13-9.36L1 10"],
  },
  "arrow-up-right": {
    p: ["M7 17L17 7", "M7 7h10v10"],
  },
  "chevron-down": {
    p: ["M6 9l6 6 6-6"],
  },
  check: {
    p: ["M20 6L9 17l-5-5"],
  },
  "check-circle": {
    c: [[12, 12, 10]],
    p: ["M8.5 12.2l2.4 2.4 4.8-5"],
  },
  "alert-circle": {
    c: [[12, 12, 10]],
    p: ["M12 8v4.5", "M12 16h.01"],
  },
  "alert-triangle": {
    p: [
      "M10.29 3.86L1.82 18a2 2 0 0 0 1.71 3h16.94a2 2 0 0 0 1.71-3L13.71 3.86a2 2 0 0 0-3.42 0z",
      "M12 9v4",
      "M12 17h.01",
    ],
  },
  info: {
    c: [[12, 12, 10]],
    p: ["M12 16v-4.5", "M12 8h.01"],
  },
  clock: {
    c: [[12, 12, 10]],
    p: ["M12 6v6l4 2"],
  },
  "file-up": {
    p: [
      "M14 2H6a2 2 0 0 0-2 2v16a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2V8z",
      "M14 2v6h6",
      "M12 18v-6",
      "M9 15l3-3 3 3",
    ],
  },
  "file-text": {
    p: [
      "M14 2H6a2 2 0 0 0-2 2v16a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2V8z",
      "M14 2v6h6",
      "M16 13H8",
      "M16 17H8",
    ],
  },
  upload: {
    p: ["M21 15v4a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-4", "M17 8l-5-5-5 5", "M12 3v12"],
  },
  x: {
    p: ["M18 6L6 18", "M6 6l12 12"],
  },
  terminal: {
    r: [[2, 4, 20, 16, 2]],
    p: ["M7 10l3 2.5L7 15", "M13 15h4"],
  },
  sliders: {
    p: [
      "M4 21v-7",
      "M4 10V3",
      "M12 21v-9",
      "M12 8V3",
      "M20 21v-5",
      "M20 12V3",
      "M1 14h6",
      "M9 8h6",
      "M17 16h6",
    ],
  },
  activity: {
    p: ["M22 12h-4l-3 9L9 3l-3 9H2"],
  },
  layers: {
    p: ["M12 2L2 7l10 5 10-5-10-5z", "M2 17l10 5 10-5", "M2 12l10 5 10-5"],
  },
  target: {
    c: [
      [12, 12, 9],
      [12, 12, 5],
      [12, 12, 1.2],
    ],
  },
  copy: {
    r: [[9, 9, 12, 12, 2]],
    p: ["M5 15H4a2 2 0 0 1-2-2V4a2 2 0 0 1 2-2h9a2 2 0 0 1 2 2v1"],
  },
  trash: {
    p: [
      "M3 6h18",
      "M8 6V4a2 2 0 0 1 2-2h4a2 2 0 0 1 2 2v2",
      "M19 6l-1 14a2 2 0 0 1-2 2H8a2 2 0 0 1-2-2L5 6",
      "M10 11v6",
      "M14 11v6",
    ],
  },
  loader: {
    p: [
      "M12 2v4",
      "M12 18v4",
      "M4.93 4.93l2.83 2.83",
      "M16.24 16.24l2.83 2.83",
      "M2 12h4",
      "M18 12h4",
      "M4.93 19.07l2.83-2.83",
      "M16.24 7.76l2.83-2.83",
    ],
  },
};

const props = withDefaults(defineProps<{ name: string; size?: number }>(), { size: 16 });
const def = computed<IconDef>(() => ICONS[props.name] ?? ICONS.info);
</script>

<template>
  <svg
    class="icon"
    :width="size"
    :height="size"
    viewBox="0 0 24 24"
    fill="none"
    stroke="currentColor"
    stroke-width="1.8"
    stroke-linecap="round"
    stroke-linejoin="round"
    aria-hidden="true"
    focusable="false"
  >
    <path v-for="(d, i) in def.p ?? []" :key="'p' + i" :d="d" />
    <circle
      v-for="(c, i) in def.c ?? []"
      :key="'c' + i"
      :cx="c[0]"
      :cy="c[1]"
      :r="c[2]"
      :stroke-width="c[2] <= 1.5 ? 2.6 : 1.8"
    />
    <rect
      v-for="(r, i) in def.r ?? []"
      :key="'r' + i"
      :x="r[0]"
      :y="r[1]"
      :width="r[2]"
      :height="r[3]"
      :rx="r[4] ?? 0"
    />
  </svg>
</template>
