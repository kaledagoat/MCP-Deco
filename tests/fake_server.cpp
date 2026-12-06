// The real HTTP server and MCP layer with a stand-in editor, for checking against real MCP clients.
// usage: fake_server <port>
#include "Base64.hpp"
#include "HttpServer.hpp"
#include "Mcp.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

int main(int argc, char** argv) {
    int port = argc > 1 ? std::atoi(argv[1]) : 47823;
    dm::ToolRunner runner = [](std::string const& name, matjson::Value const& args) {
        dm::ToolResult r;
        if (name == "get_editor_state") {
            r.text = R"({"editor_open":true,"level":"Test","objects":3,"view":{"x1":0,"y1":90,"x2":570,"y2":410}})";
            if (args["screenshot"].asBool().unwrapOr(true)) {
                uint8_t fakeJpeg[] = { 0xFF, 0xD8, 0xFF, 0xD9 };
                r.imageBase64 = dm::base64Encode(fakeJpeg, sizeof fakeJpeg);
            }
        }
        else if (name == "place_objects") {
            r.text = "{\"placed\":" + std::to_string(args["objects"].size()) + "}";
        }
        else {
            r.text = "{\"tool\":\"" + name + "\"}";
        }
        std::printf("called %s %s\n", name.c_str(), args.dump(0).c_str());
        std::fflush(stdout);
        return r;
    };
    std::string error;
    if (!dm::startHttpServer(port, "/mcp", [runner](dm::HttpRequest const& req) { return dm::handleMcpRequest(req, runner); }, error)) {
        std::printf("could not start: %s\n", error.c_str());
        return 1;
    }
    std::printf("listening on http://127.0.0.1:%d/mcp\n", port);
    std::fflush(stdout);
    std::this_thread::sleep_for(std::chrono::minutes(10));
    return 0;
}
