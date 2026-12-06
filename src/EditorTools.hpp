#pragma once

#include "Mcp.hpp"

namespace dm {
    // Runs a tool against the open level editor on the game's main thread and waits for the answer.
    // Safe to call from the HTTP server's threads.
    ToolResult runToolOnMainThread(std::string const& name, matjson::Value const& args);
}
