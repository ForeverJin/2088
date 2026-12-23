import { defineConfig } from "vite";
import vue from "@vitejs/plugin-vue";

// Tauri 前端：dev 固定 5173（与 src-tauri/tauri.conf.json 的 devUrl 对应）
export default defineConfig({
  plugins: [vue()],
  clearScreen: false,
  server: {
    port: 5173,
    strictPort: true,
  },
  build: {
    target: "es2021",
    outDir: "dist",
  },
});
