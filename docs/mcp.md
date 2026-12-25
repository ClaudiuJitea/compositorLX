# CompositorLX MCP

AI apps that speak the Model Context Protocol (MCP), such as ChatGPT's Codex, Claude and Claude Code, can work in CompositorLX. They can open and make projects, add layers, text and shapes, paint, adjust, mask, preview, export and save. They work in the editor you see, in its normal undo history. This is the Linux port of macOS Compositor 2.2.1's MCP control, with the same 30 tools, arguments, errors and replies.

## Connect

1. Open **Edit › Settings…** (Ctrl+,) and, under **General**, turn on **Allow MCP control**.
2. Under **Add Compositor to your AI app**:
   - **ChatGPT**: click **Connect**, then restart Codex. Compositor adds its own section to `~/.codex/config.toml`, keeping a copy of the file as it was (`config.toml.before-compositor`). **Disconnect** takes the section back out.
   - **Claude**: click **Connect**, then restart Claude. Compositor adds itself to the `mcpServers` of Claude's `~/.config/Claude/claude_desktop_config.json`, and **Disconnect** takes it out again. The button is there when Claude has made that folder.
   - **Claude Code**: click **Copy Setup** and paste the line into a terminal. It runs `claude mcp add --scope user compositor -- '<CompositorLX>' --mcp`.
3. Ask your AI app to do something in Compositor.

Each connection starts CompositorLX itself with `--mcp`: the `/usr/bin/compositor-lx` of the .deb, or the AppImage file (its path, not the folder it mounts while running). If the AppImage moves, connect again.

If Allow MCP control is off, CompositorLX asks the first time an AI app tries to use it, and remembers your answer. Turning it off blocks new requests, including from AI apps that are still running.

## How it works

The AI app starts `compositor-lx --mcp` and talks to it over stdin and stdout. That process opens no window. It checks each tool call against the tool's schema and resolves the paths it names. A file to import or open must exist. An export or copy must go to a new path inside an existing folder, and never replaces a file. Then it hands the call to the running editor over a local socket, `$XDG_RUNTIME_DIR/compositor-lx-mcp.sock` (or `/tmp/compositor-lx-mcp-<uid>/` without a runtime folder). Only your account can open that socket, and the editor refuses a connection from any other user. If no editor answers, it starts one in the background. The editor answers on the same connection.

The editor listens on that socket while it runs. Nothing is sent over a network, and projects hold no MCP data. The setting applies to every AI app under your account, so connect only AI apps you trust with your projects.

## Typical workflow

1. Call `list_projects`. Pick the tab to work in and call `select_project` if it isn't active. Use `new_project` for a blank canvas (the window's one empty tab takes it) or `open_project` for a saved project.
2. Call `get_project` for the canvas size, layer IDs, layer order and current settings. Adjustment layers show every setting, as the project file has them. Most tools take the active project's ID. If someone switches tabs midway, later calls are refused until `select_project`.
3. Import media, add text or shapes, paint (`brush_stroke` with the airbrush, pen or pencil), transform layers, change their appearance, or work with masks and selections. `list_commands` and `run_command` reach the editor's Image, Layer, Select, Filter and View menus and its tools, named as in the menus (`Layer › New Group`, `Tools › Brush`). A command that opens a panel or dialog brings Compositor forward for you to finish it.
4. Call `preview` to see the canvas. Use `undo` and `redo`, `export_png` for a flattened image, or `save_project_copy` for a layered copy. `save_project` saves a project that already has a file.

GIFs and videos import as animated layers. GIF frames and timing have their own tools. Movies stay linked to their original files.

Compositor refuses edits while a panel or dialog is open, and says why. Some imports, such as Photoshop files with conversions, need you in the app. If a call times out (90 seconds; `--timeout` sets 5–300), the answer says whether the editor had picked the request up. If it had, check the project before trying again.

## Unattended RAW import

Without `raw`, `import_media` opens a RAW file in the usual Develop sheet for you to finish. With `"raw": {}` it skips the sheet and uses the camera's as-shot settings, and any field in it overrides one of them. This raises exposure by 0.3 EV and sets Boost to 0.95:

```json
{
  "project_id": "b9fa0039-c316-414d-a2ce-dafcb968037a",
  "path": "/home/me/Photos/DSC_1234.NEF",
  "raw": { "exposure": 0.3, "boost": 0.95 }
}
```

The result is a full-resolution 16-bit layer. For several files, call it once for each.

| Field | Accepted values |
| --- | --- |
| `exposure` | −3 to 3 EV |
| `temperature` | 2000 to 12000 K |
| `tint` | −150 to 150 |
| `boost`, `noise_reduction` | 0 to 1 |
| `lens_correction`, `highlight_recovery` | `true` or `false` |

A field that is out of range or that the file doesn't support is refused with an error naming it. So is `raw` on a file that isn't RAW. Lens correction needs an installed Lensfun profile for the camera and lens.

## Linux differences

- macOS hands each request to its sandboxed app as a file-open of a private folder. LX isn't sandboxed, so requests go over a local socket. The tools and their answers are the same.
- The companion is the app's own executable run with `--mcp`, not a second program, so the AppImage and the .deb each need only the one file.
- Claude on Linux takes MCP servers from its settings file. macOS installs a Claude extension instead, which LX has no Linux counterpart for. So Disconnect removes Compositor from that file, where macOS keeps the extension and turns its requests away.
