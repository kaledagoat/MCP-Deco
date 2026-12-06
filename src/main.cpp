#include "EditorTools.hpp"
#include "HttpServer.hpp"
#include "Mcp.hpp"

#include <Geode/Geode.hpp>
#include <Geode/modify/LevelEditorLayer.hpp>

using namespace geode::prelude;

namespace {
    std::string g_status; // shown once in the editor: where to connect, or why the server isn't running
    bool g_statusShown = false;

    std::string endpoint(int port) {
        return fmt::format("http://127.0.0.1:{}/mcp", port);
    }

    void restartServer() {
        dm::stopHttpServer();
        g_statusShown = false;
        if (!Mod::get()->getSettingValue<bool>("enabled")) {
            g_status = "Deco MCP is turned off in its settings";
            log::info("{}", g_status);
            return;
        }
        int const port = static_cast<int>(Mod::get()->getSettingValue<int64_t>("port"));
        std::string error;
        bool started = dm::startHttpServer(port, "/mcp", [](dm::HttpRequest const& request) {
            return dm::handleMcpRequest(request, dm::runToolOnMainThread);
        }, error);
        if (started) {
            g_status = fmt::format("Deco MCP is ready at {}", endpoint(port));
            log::info("{}", g_status);
        }
        else {
            g_status = fmt::format("Deco MCP couldn't start: {}. Pick another port in its settings.", error);
            log::warn("{}", g_status);
        }
    }
}

$on_mod(Loaded) {
    restartServer();
    listenForSettingChanges<int64_t>("port", [](int64_t) { restartServer(); });
    listenForSettingChanges<bool>("enabled", [](bool) { restartServer(); });
}

class $modify(DMLevelEditorLayer, LevelEditorLayer) {
    bool init(GJGameLevel* level, bool noUI) {
        if (!LevelEditorLayer::init(level, noUI)) return false;
        if (!g_statusShown && !g_status.empty()) {
            g_statusShown = true;
            bool const running = dm::httpServerRunning();
            Notification::create(g_status, running ? NotificationIcon::Success : NotificationIcon::Warning, 3.f)->show();
        }
        return true;
    }
};
