// Native tests for the MCP layer: JSON-RPC handling, the tool list, origin checks.
#include "Mcp.hpp"

#include <cstdio>
#include <string>

using namespace dm;

namespace {
    int failures = 0;
    void expect(bool ok, char const* what) {
        std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
        if (!ok) ++failures;
    }

    HttpReply post(std::string const& body, ToolRunner const& runner = nullptr, std::string origin = "") {
        HttpRequest r;
        r.method = "POST";
        r.body = body;
        r.origin = std::move(origin);
        return handleMcpRequest(r, runner);
    }

    matjson::Value json(HttpReply const& r) {
        return matjson::parse(r.body).unwrapOr(matjson::Value(nullptr));
    }
}

int main() {
    // ---- the tool list
    {
        auto const& tools = toolDefinitions();
        auto dumped = tools.dump(0);
        std::printf("\n%zu tools\n", tools.size());
        expect(tools.isArray() && tools.size() == 12, "12 tools");
        bool schemas = true;
        for (auto const& t : tools) {
            schemas = schemas && t["name"].isString() && t["description"].isString() && t["inputSchema"]["type"].asString().unwrapOr("") == "object";
        }
        expect(schemas, "every tool has a name, a description and an object input schema");
        expect(dumped.find("$STYLE") == std::string::npos && dumped.find("$AREA") == std::string::npos, "no placeholders left in the schemas");
        bool styled = false;
        for (auto const& t : tools) {
            if (t["name"].asString().unwrapOr("") == "trace_edges") styled = t["inputSchema"]["properties"].contains("z_layer");
        }
        expect(styled, "placing tools get the shared style properties");
        bool area = false;
        for (auto const& t : tools) {
            if (t["name"].asString().unwrapOr("") == "fill_area") area = t["inputSchema"]["properties"]["area"]["properties"].contains("x1");
        }
        expect(area, "area properties get the rectangle schema");
        expect(isKnownTool("place_objects") && !isKnownTool("format_c_drive"), "known and unknown tool names");
    }

    // ---- initialize, notifications, ping, list
    {
        auto r = post(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"t","version":"1"}}})");
        auto j = json(r);
        expect(r.status == 200 && j["result"]["protocolVersion"].asString().unwrapOr("") == "2025-06-18", "initialize answers with the client's version");
        expect(j["result"]["capabilities"].contains("tools") && j["result"]["instructions"].isString() && j["id"].asInt().unwrapOr(0) == 1,
            "it offers tools and instructions, echoing the request id");
        auto odd = json(post(R"({"jsonrpc":"2.0","id":"a","method":"initialize","params":{"protocolVersion":"banana"}})"));
        expect(odd["result"]["protocolVersion"].asString().unwrapOr("") == "2025-06-18" && odd["id"].asString().unwrapOr("") == "a",
            "an unknown version gets ours; string ids are echoed");
        auto n = post(R"({"jsonrpc":"2.0","method":"notifications/initialized"})");
        expect(n.status == 202 && n.body.empty(), "a notification gets 202 and no body");
        expect(json(post(R"({"jsonrpc":"2.0","id":2,"method":"ping"})"))["result"].isObject(), "ping");
        auto list = json(post(R"({"jsonrpc":"2.0","id":3,"method":"tools/list"})"));
        expect(list["result"]["tools"].size() == 12, "tools/list");
        auto missing = json(post(R"({"jsonrpc":"2.0","id":4,"method":"sampling/whatever"})"));
        expect(missing["error"]["code"].asInt().unwrapOr(0) == -32601, "an unknown method is -32601");
    }

    // ---- tool calls
    {
        std::string seenName;
        std::string seenArg;
        ToolRunner runner = [&](std::string const& name, matjson::Value const& args) {
            seenName = name;
            seenArg = args["source"].asString().unwrapOr("");
            ToolResult r;
            r.text = R"({"ok":true})";
            r.imageBase64 = "AAAA";
            return r;
        };
        auto r = json(post(R"({"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"get_objects","arguments":{"source":"view"}}})", runner));
        auto const& content = r["result"]["content"];
        expect(seenName == "get_objects" && seenArg == "view", "the runner gets the tool and its arguments");
        expect(content.size() == 2 && content[0]["type"].asString().unwrapOr("") == "text" &&
               content[1]["type"].asString().unwrapOr("") == "image" && content[1]["mimeType"].asString().unwrapOr("") == "image/jpeg",
            "text and image content come back");
        expect(r["result"]["isError"].asBool().unwrapOr(true) == false, "isError is false on success");
        auto unknown = json(post(R"({"jsonrpc":"2.0","id":6,"method":"tools/call","params":{"name":"nope","arguments":{}}})", runner));
        expect(unknown["error"]["code"].asInt().unwrapOr(0) == -32602, "an unknown tool is -32602");
        auto noArgs = json(post(R"({"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"undo"}})", runner));
        expect(seenName == "undo" && noArgs["result"].isObject(), "missing arguments count as {}");
    }

    // ---- transport rules
    {
        expect(post(R"({"jsonrpc":"2.0","id":1,"method":"ping"})", nullptr, "https://evil.example").status == 403, "a web page's origin is refused");
        expect(post(R"({"jsonrpc":"2.0","id":1,"method":"ping"})", nullptr, "http://localhost:6274").status == 200, "localhost origins are fine");
        expect(post(R"({"jsonrpc":"2.0","id":1,"method":"ping"})", nullptr, "http://localhost.evil.com").status == 403, "lookalike origins are refused");
        HttpRequest get;
        get.method = "GET";
        expect(handleMcpRequest(get, nullptr).status == 405, "GET (no event stream) is 405");
        expect(post("{not json").status == 400, "bad JSON is a parse error");
        auto batch = json(post(R"([{"jsonrpc":"2.0","id":1,"method":"ping"},{"jsonrpc":"2.0","method":"notifications/initialized"},{"jsonrpc":"2.0","id":2,"method":"tools/list"}])"));
        expect(batch.isArray() && batch.size() == 2, "a batch gets one answer per request, none for notifications");
    }

    std::printf("\n%s (%d failures)\n", failures ? "TESTS FAILED" : "ALL TESTS PASSED", failures);
    return failures ? 1 : 0;
}
