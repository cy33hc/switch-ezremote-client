import { defineConfig } from "vite";
import react from "@vitejs/plugin-react";
import tailwindcss from "@tailwindcss/vite";

// The Switch client serves the romfs web/ folder over HTTP with
// libmicrohttpd, using it as the "/" root context (see
// source/server/http_server.cpp). Assets are therefore referenced from the
// server root with a plain "/" base - no PS4-style "/app0/assets/" prefix.
export default defineConfig({
  base: "/",
  plugins: [react(), tailwindcss()],
  build: {
    // npm run build emits the hashed index.html / js / css into web/dist,
    // which CMake copies into the NRO's romfs as romfs:/web; the HTTP
    // server's "/" root context maps onto that folder.
    outDir: "dist",
    // dist is build-owned: favicon.ico and images/ now live in public/ and
    // are copied here by vite, so the output can be emptied safely.
    emptyOutDir: true,
    // Emit the hashed files directly into dist (no nested assets/ folder),
    // so the "/" base resolves straight to them.
    assetsDir: "",
    sourcemap: false,
  },
});