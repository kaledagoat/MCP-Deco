#pragma once

#include <functional>
#include <string>

// A tiny HTTP server on 127.0.0.1 for the MCP endpoint. This file (and HttpServer.cpp) must not include game
// or Geode headers: on Windows the socket headers have to come before windows.h.
namespace dm {
    struct HttpRequest {
        std::string method; // "POST", "GET", "DELETE"
        std::string body;
        std::string origin; // the Origin header, if any
        std::string accept;
    };

    struct HttpReply {
        int status = 200;
        std::string contentType = "application/json";
        std::string body;
    };

    using HttpHandler = std::function<HttpReply(HttpRequest const&)>;

    // Starts listening on 127.0.0.1:port at `path` in a background thread. Returns false (and why) if the port
    // can't be taken. Calling it again while running restarts on the new port.
    bool startHttpServer(int port, std::string const& path, HttpHandler handler, std::string& error);
    void stopHttpServer();
    bool httpServerRunning();
}
