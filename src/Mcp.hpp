#pragma once

#include "HttpServer.hpp"

#include <matjson.hpp>

#include <functional>
#include <string>

// The MCP side: JSON-RPC over the Streamable HTTP transport (plain JSON responses, no SSE stream), the server's
// instructions, and the tool list. Tool calls are handed to a runner, so this part has no game code in it.
namespace dm {
    struct ToolResult {
        std::string text;
        bool isError = false;
        std::string imageBase64; // optional picture (the editor view)
        std::string imageMime = "image/jpeg";
    };

    using ToolRunner = std::function<ToolResult(std::string const& name, matjson::Value const& args)>;

    // The tools with their JSON input schemas.
    matjson::Value const& toolDefinitions();
    bool isKnownTool(std::string const& name);

    // Handles one HTTP request to the MCP endpoint.
    HttpReply handleMcpRequest(HttpRequest const& request, ToolRunner const& runner);

    inline constexpr char const* kServerVersion = "1.1.0";
}
