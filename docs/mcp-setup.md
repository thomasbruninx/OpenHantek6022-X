# MCP server: setup

OpenHantek6022-X can expose the running oscilloscope to AI agents through the
[Model Context Protocol](https://modelcontextprotocol.io/specification/) (MCP).
The server is built into the application, is **disabled by default** and uses
the same instrument state as the GUI: what an agent changes is visible in the
OpenHantek window, and what you change in the window is visible to the agent.

## 1. Build

MCP is an optional CMake feature (`-DENABLE_MCP=ON`, the default). It needs Qt6
`Network` in addition to the normal OpenHantek dependencies (the Homebrew `qt`
formula and the Linux `qt6-base-dev` package already contain it).

```bash
# macOS (Apple silicon or Intel)
brew install libusb fftw qt cmake ninja
cmake -S . -B build -G Ninja -DCMAKE_PREFIX_PATH="$(brew --prefix)" -DCMAKE_BUILD_TYPE=Release
cmake --build build
open build/openhantek/OpenHantek.app
```

* `-DENABLE_MCP=OFF` builds exactly the previous application (no Qt Network, no server code).
* `-DBUILD_TESTING=ON` additionally builds the automated tests, run them with `ctest --test-dir build`.
* The stdio bridge `openhantek-mcp-bridge` is built next to the application
  (inside `OpenHantek.app/Contents/MacOS/` on macOS, `bin/` after `cmake --install` elsewhere).
* Windows: the code only uses Qt and the standard library and should build with the
  existing Windows workflow, but it has not been built or tested on Windows.

## 2. Enable the server

1. Start OpenHantek and connect the scope (or use `--demoMode` to try it without hardware).
2. Open **Settings → MCP** (or click the small *MCP* indicator in the status bar).
3. Tick **Enable MCP server** and press **OK**. The status line shows
   `Listening on http://127.0.0.1:8765/mcp`.

Alternatively start it for one session from the command line: `OpenHantek --mcp`.

The indicator in the status bar is grey (off), green (listening), blue (a client
was active in the last 30 s) or red (error). Hover it for details, click it to
open the settings.

The settings page also contains: bind address and port (loopback by default), the
bearer token, read-only mode, per-category permissions, limits, the list of
connected clients, the activity log, ready-made client configurations
(**Copy MCP client configuration**) and a **Disconnect all clients and disable
remote control** button.

## 3. Connect an AI agent

The endpoint is `http://127.0.0.1:8765/mcp` (Streamable HTTP, `POST`). Every
request needs `Authorization: Bearer <token>`; the token is shown on the MCP
settings page (**Show** / **Copy**).

### Claude Code

```bash
claude mcp add --transport http openhantek http://127.0.0.1:8765/mcp \
  --header "Authorization: Bearer <token>"
```

The flags were checked against the `claude mcp add --help` output of Claude Code
2.1.330. Use `--scope user` to make the server available in every project. A
project-shared `.mcp.json` would contain the token: do not commit it.

### Claude Desktop (and other stdio-only clients)

Use the bridge. Edit `claude_desktop_config.json`:

```json
{
  "mcpServers": {
    "openhantek": {
      "command": "/Applications/OpenHantek.app/Contents/MacOS/openhantek-mcp-bridge",
      "args": ["--url", "http://127.0.0.1:8765/mcp"],
      "env": { "OPENHANTEK_MCP_TOKEN": "<token>" }
    }
  }
}
```

(The settings page prints this with the correct path for your installation.)
This is the standard `command`/`args`/`env` stdio format; it has **not** been verified
against a specific Claude Desktop version. The bridge relays each JSON-RPC line
from stdin to the HTTP endpoint and writes the answers to stdout.

### Other HTTP-capable clients (`.mcp.json` style)

```json
{
  "mcpServers": {
    "openhantek": {
      "type": "http",
      "url": "http://127.0.0.1:8765/mcp",
      "headers": { "Authorization": "Bearer <token>" }
    }
  }
}
```

### MCP Inspector

```bash
npx @modelcontextprotocol/inspector
```

Select transport *Streamable HTTP*, URL `http://127.0.0.1:8765/mcp`, and add the header
`Authorization: Bearer <token>`. (Note: running this downloads the Inspector from npm.
The Inspector was **not** run as part of this implementation, see `mcp-testing.md`.)

### curl (debugging)

```bash
curl -s http://127.0.0.1:8765/mcp \
  -H "Authorization: Bearer <token>" -H "Content-Type: application/json" \
  -d '{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"get_device_info","arguments":{}}}'
```

## 4. Settings and persistence

MCP settings are stored with Qt's `QSettings` under the group `mcp` (on macOS in
`~/Library/Preferences/org.openhantek.OpenHantek6022.plist`, key prefix `mcp.`). The token is
stored there **in clear text**, readable by your user account only (see `mcp-security.md`).
`OpenHantek --resetSettings` clears them, which also disables the server and creates a new token on next start.

## 5. Troubleshooting

| Symptom | Cause / fix |
|---|---|
| `401` | Wrong or missing bearer token. |
| `403 Host/Origin not allowed` | The request was not addressed to a loopback name (DNS-rebinding protection), e.g. through a reverse proxy. |
| Port already in use | Change the port on the MCP page. |
| `acquisition_stopped` | Press Start in OpenHantek or call `start_acquisition`. |
| `no_trigger` | Trigger mode *normal/single* waits for an event. Check source, level and slope, or use `auto`. |
| `permission_denied` | Read-only mode or a permission checkbox is off. |
| `instrument_busy` | Another configuration/autoset call is still running; retry. |
| Scope "cannot connect" in OpenHantek | Another OpenHantek instance holds the USB device (see the main README). |
