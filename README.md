# Deco MCP

A Geode mod for Geometry Dash 2.2 (Windows; **Geode SDK v6.1.0 / GD 2.2091**) that exposes the level editor to AI apps over MCP (Streamable HTTP, JSON responses, no SSE) on `http://127.0.0.1:47823/mcp`.

| File | What |
| --- | --- |
| `src/HttpServer.*` | cpp-httplib server on 127.0.0.1 (no game headers in this file: winsock must come before windows.h) |
| `src/Mcp.*` | JSON-RPC handling, server instructions, tool list and schemas, Origin check |
| `src/EditorTools.*` | The tools, run on the game's main thread (`queueInMainThread`, 30 s timeout) |
| `src/Screenshot.*` | Renders the editor (UI hidden) to a texture, downsizes, JPEG via stb_image_write |
| `src/StyleTools.cpp` | Style library tools: learning (on the server thread, after copying the object table on the main thread), tags.json, decorating with palette import |
| `src/Style.*` | Learning a style from a level (motifs per anchor, rates, palette, animation habits), saving, mixing styles onto blocks (no game code) |
| `src/LevelData.*` | Level string and .gmd plist parsing (no game code) |
| `src/EditorShared.hpp` | Editor helpers shared by the tool files |
| `src/DecoPlanner.*` | Block grid, edge tracing, area filling (no game code) |
| `src/ObjectString.*` | The game's object text format (placing goes through `createObjectsFromString`, one `UndoObject` per batch) |
| `tests/` | `planner_test.cpp`, `protocol_test.cpp`, `style_test.cpp`, `learn_levels.cpp` (learn from decoded level strings: timing and output), and `fake_server.cpp` + `mcp_client_check.py` (the official MCP Python client against the real server code) |

Tools: `get_editor_state`, `screenshot`, `get_objects`, `search_objects`, `place_objects`, `trace_edges`, `fill_area`, `set_color_channel`, `get_color_channels`, `delete_objects`, `select_objects`, `undo`, `list_styles`, `get_style`, `learn_style`, `tag_style`, `decorate_with_style`, `open_styles_folder`.

Styles: level files and `tags.json` in `<geode config>/starryprojection-dev.deco-mcp/styles/`; learned styles as JSON in `<geode save>/starryprojection-dev.deco-mcp/learned-styles/`.
