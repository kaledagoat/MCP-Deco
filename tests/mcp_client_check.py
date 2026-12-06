"""Connect the official MCP Python client to a running Deco MCP server and exercise it.

usage: python mcp_client_check.py http://127.0.0.1:47823/mcp
"""
import asyncio
import sys

from mcp import ClientSession
from mcp.client.streamable_http import streamable_http_client


async def main(url: str) -> int:
    failures = 0

    def expect(ok: bool, what: str) -> None:
        nonlocal failures
        print(("PASS " if ok else "FAIL ") + what)
        if not ok:
            failures += 1

    async with streamable_http_client(url) as streams:
        read, write = streams[0], streams[1]
        async with ClientSession(read, write) as session:
            init = await session.initialize()
            expect(init.server_info.name == "gd-deco-mcp", f"initialize: {init.server_info.name} {init.protocol_version}")
            expect(bool(init.instructions) and "30 units" in init.instructions, "server instructions arrive")

            tools = await session.list_tools()
            names = [t.name for t in tools.tools]
            print("tools:", ", ".join(names))
            expect(len(names) == 18 and "decorate_with_style" in names, "18 tools listed, schemas accepted by the client")

            state = await session.call_tool("get_editor_state", {"screenshot": True})
            kinds = [c.type for c in state.content]
            expect(kinds == ["text", "image"] and not state.is_error, f"get_editor_state returns {kinds}")

            placed = await session.call_tool("place_objects", {"objects": [{"id": 1764, "x": 15, "y": 105}, {"id": 1, "x": 45, "y": 105}]})
            expect(placed.content[0].text == '{"placed":2}', f"place_objects -> {placed.content[0].text}")

    print("ALL CLIENT CHECKS PASSED" if failures == 0 else f"CLIENT CHECKS FAILED ({failures})")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(asyncio.run(main(sys.argv[1])))
