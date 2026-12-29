# ezRemote Client — web UI

The console UI is a static single-page app served by the app's built-in HTTP
server (libmicrohttpd, port 9090). Vite builds into `web/dist`, which CMake
copies into the NRO's romfs as `romfs:/web`; the HTTP server's `/` root context
maps onto that folder (see `source/server/http_server.cpp`).

## Requirements

- Node 20+ and npm

## Develop

```bash
npm install
npm run dev
```

The dev server only serves the UI; `/__local__/*` and `/__remote__/*` calls need
a running console. Point the browser at the console (`http://<switch-ip>:9090/`)
to exercise the real API, or proxy `/__local__` and `/__remote__` to the console
while iterating.

## Build

```bash
npm run build
```

This runs `tsc -b` and then Vite, writing the minified, content-hashed bundle
into `dist/`:

- `dist/index.html`
- `dist/index-<hash>.js`
- `dist/index-<hash>.css`
- `dist/favicon.ico`, `dist/images/` (copied from `public/`)

The base URL is pinned to `/` because the HTTP server serves the romfs web
folder as the root context. After rebuilding, re-run the CMake configure step
(`cmake -B build` or `docker/build.sh --clean`) so the new `dist/` is packed
into romfs — `file(COPY ...)` in `CMakeLists.txt` runs at configure time.

## Translations

```bash
npm run langs
```

Regenerates `src/langs.json` from the console translation files in `../lang`
(the same `.ini` files the native UI loads from `romfs:/lang`), merging the
web-only strings from `src/langs.overrides.json`. Run it after changing either
side; `npm run build` does not run it automatically.

## Theme

Colors mirror the native ImGui style (see `InitImgui` in `source/gui.cpp`):

| Token | Value | ImGui role |
| --- | --- | --- |
| window | `#252526` | `WindowBg` / `PopupBg` |
| panel | `#333337` | `ChildBg` / `FrameBg` / `Button` |
| border | `#4E4E4E` | `Border` / `Separator` |
| accent-500 | `#0077C8` | `HeaderActive` / `CheckMark` / selection |
| accent-400 | `#1D97EC` | `ButtonHovered` / `FrameBgHovered` |
| title | `#0A648E` | `TitleBgActive` (active pane label) |
| text | `#FFFFFF` / `#979797` | `Text` / `TextDisabled` |

## Features

Commander-style two-pane layout: local files on the left, the active remote site on the right.
Actions live in right-click context menus (per item or empty area), not a toolbar.

- Cross-pane transfers: copy/move local -> remote and remote -> local (`/__remote__/copy_from_local`,
  `/__local__/copy_from_remote`)
- Double-click a folder to enter it, a file to download it, an image to preview it
- Local file manager: breadcrumb navigation, filter, sortable columns, multi-select
- New folder, rename, delete, copy/cut/paste, properties
- Download single files, or several as one zip
- Upload with 4 MB chunked multipart requests (resumable)
- Download from URL
- Extract `.zip`/`.rar`/`.7z`, compress selection to a zip
- Built-in text editor (`getContent`/`edit`)
- Image preview for local and remote images (click to toggle actual size)
- Server profiles (`/__local__/servers`): edit URL/credentials/options and choose the active site
- Remote browsing (`/__remote__/list`): switch Local/Remote to navigate FTP/SFTP/SMB/NFS/WebDAV/HTTP
  servers through a per-site connection held by the console
- Global settings (`/__local__/settings`): language, temp folder, hidden files,
  web server port/paths, web password
- Favourites (`/__local__/favorites`): save URLs and download them with the URL dialogs
- Remote new folder / rename / delete (`/__remote__/mkdir|rename|remove`)

### Not supported on Switch

The Switch client has no package installer, so these UI features answer with a
"not supported" error from the console: installing `.pkg` files (local or from
URL/favourites) and package info (`/__local__/pkg_info`, `/__remote__/pkg_info`).
The rest of the UI is unaffected.

### Keyboard shortcuts

| Keys | Action |
| --- | --- |
| `Enter` / double-click | Open folder, or download a file |
| `Backspace` | Parent folder |
| `F5` | Refresh |
| `F2` | Rename selection |
| `Ctrl/Cmd+C` / `X` / `V` | Copy / cut / paste |
| `Delete` | Delete selection |
| `Ctrl/Cmd+S` | Save (inside the editor) |

## Layout

- `src/api/client.ts` — typed wrapper over the `/__local__` and `/__remote__` endpoints
- `src/components/` — icon set, modal, toasts, file table
- `src/lib/format.ts` — path and size/date helpers
- `src/App.tsx` — app shell, file manager state and actions
- `public/` — static assets served as-is (favicon, images)
- `scripts/langs.mjs` — regenerates `src/langs.json` from `../lang/*.ini`