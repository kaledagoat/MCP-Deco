# Deco MCP

Lets an AI app decorate in the **level editor** through **MCP**: Claude (Claude Code or the Claude app), or a local model in any app that supports MCP.

The mod runs a small server **on this computer only** (`127.0.0.1`), at `http://127.0.0.1:47823/mcp` (the port is a setting). Open a level in the editor and a notice shows where it's listening.

## Connect an app

**Claude Code**:

```
claude mcp add --transport http gd-deco http://127.0.0.1:47823/mcp
```

**Claude app** (needs Node.js): Settings → Developer → Edit Config, and add to `claude_desktop_config.json`:

```
"mcpServers": { "gd-deco": { "command": "npx", "args": ["-y", "mcp-remote", "http://127.0.0.1:47823/mcp"] } }
```

**LM Studio** and other apps that take an MCP URL: add `http://127.0.0.1:47823/mcp`.

Then ask, for example: *"Look at my selection and outline the blocks with a cyan glow"*, or *"Scatter small clouds in the background behind this part"*.

## What the AI can do

- See the editor (with a **screenshot**) and read the selected or visible objects
- Search the game's objects by sprite name (glow, line, cloud, chain, ...)
- Place objects, trace block edges, fill or scatter an area
- Set and read color channels, select, delete and undo

## Styles learned from real levels

Give it well-decorated levels and it learns how they're decorated: what the creator put on block tops, sides, bottoms and corners, what's in the background, their spacing and colours, and how they animate (pulses, moves, rotations).

1. Export levels as **.gdlvl** (GDShare) and put them in the styles folder: ask the AI to *open the styles folder*. It's `geode/config/starryprojection-dev.deco-mcp/styles`.
2. Optional: write their themes in `tags.json` in the same folder, e.g. `"GRIEF 2": { "tags": ["hell"] }`.
3. Ask: *"Learn all the styles"*, then *"Hell themed deco for this part"*.

Styles mix: *"use the space styles on these blocks"* blends every style tagged space.

Every change is **one undo step** (Ctrl+Z) and selects what it added, so you can check it. It never places triggers or gameplay objects (portals, pads, orbs, coins).
