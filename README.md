# Deco MCP

A Geode mod for Geometry Dash 2.2 (Windows; **Geode SDK v6.1.0 / GD 2.2091**) that exposes the level editor to AI apps over MCP (Streamable HTTP, JSON responses, no SSE) on `http://127.0.0.1:47823/mcp`.

| File | What |
| --- | --- |
| `src/HttpServer.*` | cpp-httplib server on 127.0.0.1 (no game headers in this file: winsock must come before windows.h) |
| `src/Mcp.*` | JSON-RPC handling, server instructions, tool list and schemas, Origin check |
| `src/EditorTools.*` | The tools, run on the game's main thread (`queueInMainThread`, 30 s timeout) |
| `src/Screenshot.*` | Renders the editor (UI hidden) to a texture, downsizes, JPEG via stb_image_write |
| `src/DecoPlanner.*` | Block grid, edge tracing, area filling (no game code) |
| `src/ObjectString.*` | The game's object text format (placing goes through `createObjectsFromString`, one `UndoObject` per batch) |
| `tests/` | `planner_test.cpp`, `protocol_test.cpp`, and `fake_server.cpp` + `mcp_client_check.py` (the official MCP Python client against the real server code) |

Tools: `get_editor_state`, `screenshot`, `get_objects`, `search_objects`, `place_objects`, `trace_edges`, `fill_area`, `set_color_channel`, `get_color_channels`, `delete_objects`, `select_objects`, `undo`.
