#include "HttpServer.hpp"

// cpp-httplib needs the Windows 10 socket API. Nothing else is included before it in this file.
#ifdef _WIN32
    #undef _WIN32_WINNT
    #define _WIN32_WINNT 0x0A00
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
#endif
#include <httplib.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <thread>

namespace dm {
    namespace {
        std::mutex g_lock;
        // Never destroyed: the game can exit at any moment, and tearing a listening server down from a static
        // destructor while its thread still runs would crash on the way out.
        httplib::Server* g_server = nullptr;
        std::atomic<bool> g_running { false };

        void serve(httplib::Server* server, HttpHandler handler, std::string const& path) {
            auto run = [handler](httplib::Request const& req, httplib::Response& res, char const* method) {
                HttpRequest in;
                in.method = method;
                in.body = req.body;
                in.origin = req.get_header_value("Origin");
                in.accept = req.get_header_value("Accept");
                HttpReply out;
                try {
                    out = handler(in);
                }
                catch (...) {
                    out.status = 500;
                    out.body = R"({"jsonrpc":"2.0","id":null,"error":{"code":-32603,"message":"internal error"}})";
                }
                res.status = out.status;
                if (!out.body.empty()) res.set_content(out.body, out.contentType);
            };
            server->Post(path, [run](auto const& req, auto& res) { run(req, res, "POST"); });
            server->Get(path, [run](auto const& req, auto& res) { run(req, res, "GET"); });
            server->Delete(path, [run](auto const& req, auto& res) { run(req, res, "DELETE"); });
            server->set_payload_max_length(16 * 1024 * 1024);
            server->set_keep_alive_max_count(1000);
        }
    }

    bool startHttpServer(int port, std::string const& path, HttpHandler handler, std::string& error) {
        std::lock_guard lock(g_lock);
        if (g_server) {
            g_server->stop();
            g_server = nullptr; // (the old one is left to its thread; it exits once stopped)
        }
        g_running = false;

        auto server = new httplib::Server();
        serve(server, std::move(handler), path);
        if (!server->bind_to_port("127.0.0.1", port)) {
            error = "port " + std::to_string(port) + " is already in use (or not allowed)";
            delete server;
            return false;
        }
        g_server = server;
        g_running = true;
        std::thread([server] {
            server->listen_after_bind();
            std::lock_guard lock(g_lock);
            if (g_server == server) g_running = false; // (an old server stopping mustn't mark the new one down)
        }).detach();
        return true;
    }

    void stopHttpServer() {
        std::lock_guard lock(g_lock);
        if (g_server) {
            g_server->stop();
            g_server = nullptr;
        }
        g_running = false;
    }

    bool httpServerRunning() {
        return g_running.load();
    }
}
