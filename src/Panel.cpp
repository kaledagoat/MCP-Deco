// The Deco panel: a button in the editor opens a panel where the player types what they want for the selection.
// The request goes to Claude Code (its command-line app, run in the background with the gd-deco tools), and its
// replies stream back into the panel. One conversation per game session: later requests continue it.
#include <Geode/Geode.hpp>
#include <Geode/modify/EditorUI.hpp>
#include <Geode/ui/MDTextArea.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>
#include <asp/fs/std.hpp>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef GEODE_IS_WINDOWS
#include <Windows.h>
#endif

using namespace geode::prelude;

namespace {
    // ---- the background Claude Code run, shared by every panel opened
    struct Agent {
        std::mutex mutex;
        std::string log = "Select something, type what you want, and press **Send**.\n\nIt goes to Claude Code with the deco tools. "
                          "Replies show up here.";
        int version = 0; // bumped on every change, so the panel knows to redraw
        std::string sessionId;
        std::atomic<bool> running = false;
#ifdef GEODE_IS_WINDOWS
        HANDLE process = nullptr;
#endif
    };
    Agent& agent() {
        static Agent a;
        return a;
    }
    void addLog(std::string const& text) {
        auto& a = agent();
        std::lock_guard lock(a.mutex);
        a.log += text;
        if (a.log.size() > 20000) a.log = a.log.substr(a.log.size() - 16000);
        a.version++;
    }

    std::string claudePath() {
        auto path = Mod::get()->getSettingValue<std::string>("claude-path");
        if (!path.empty()) return path;
        if (char const* home = std::getenv("USERPROFILE")) return std::string(home) + "\\.local\\bin\\claude.exe";
        return "claude.exe";
    }
    std::string agentFolder() {
        auto folder = Mod::get()->getSettingValue<std::string>("agent-folder");
        if (!folder.empty()) return folder;
        if (char const* home = std::getenv("USERPROFILE")) return home;
        return ".";
    }

    // One line of Claude Code's stream-json output -> what the player sees.
    void handleLine(std::string const& line) {
        auto parsed = matjson::parse(line);
        if (!parsed) return;
        auto msg = parsed.unwrap();
        auto type = msg["type"].asString().unwrapOr("");
        if (type == "system" && msg["subtype"].asString().unwrapOr("") == "init") {
            std::lock_guard lock(agent().mutex);
            agent().sessionId = msg["session_id"].asString().unwrapOr(agent().sessionId);
        }
        else if (type == "assistant") {
            for (auto const& part : msg["message"]["content"]) {
                auto kind = part["type"].asString().unwrapOr("");
                if (kind == "text") {
                    auto text = part["text"].asString().unwrapOr("");
                    if (!text.empty()) addLog("\n\n" + text);
                }
                else if (kind == "tool_use") {
                    auto name = part["name"].asString().unwrapOr("a tool");
                    if (name.starts_with("mcp__gd-deco__")) name = name.substr(14);
                    addLog(fmt::format("\n\n<c-888888>· {}</c>", name));
                }
            }
        }
        else if (type == "result") {
            {
                std::lock_guard lock(agent().mutex);
                agent().sessionId = msg["session_id"].asString().unwrapOr(agent().sessionId);
            }
            bool const failed = msg["is_error"].asBool().unwrapOr(false);
            addLog(failed ? "\n\n**Stopped with an error.**" : "\n\n**Done.**");
        }
    }

#ifdef GEODE_IS_WINDOWS
    std::wstring widen(std::string const& s) {
        if (s.empty()) return {};
        int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
        std::wstring w(n, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
        return w;
    }
#endif

    // Starts Claude Code with the prompt on its input; a thread reads its output into the log.
    void startAgent(std::string const& prompt) {
#ifdef GEODE_IS_WINDOWS
        auto& a = agent();
        if (a.running) return;
        auto exe = claudePath();
        if (!std::filesystem::exists(exe)) {
            addLog(fmt::format("\n\n**Couldn't find Claude Code** at `{}`. Set its path in the mod's settings.", exe));
            return;
        }
        std::string resume;
        {
            std::lock_guard lock(a.mutex);
            resume = a.sessionId;
        }
        // The deco server's address goes with every run (a small config file), so the tools connect whatever folder
        // Claude Code starts in.
        auto saveDir = Mod::get()->getSaveDir().toStdPath();
        std::filesystem::path mcpFile = saveDir ? (*saveDir / "panel-mcp.json") : std::filesystem::path("panel-mcp.json");
        {
            int const port = static_cast<int>(Mod::get()->getSettingValue<int64_t>("port"));
            auto cfg = matjson::Value::object();
            auto server = matjson::Value::object();
            server["type"] = "http";
            server["url"] = fmt::format("http://127.0.0.1:{}/mcp", port);
            cfg["mcpServers"] = matjson::Value::object();
            cfg["mcpServers"]["gd-deco"] = server;
            std::ofstream(mcpFile, std::ios::binary) << cfg.dump();
        }
        std::string cmd = fmt::format("\"{}\" -p --output-format stream-json --verbose --mcp-config \"{}\" --allowedTools \"mcp__gd-deco,Skill,Read\"",
            exe, mcpFile.string());
        if (!resume.empty()) cmd += " --resume " + resume;

        SECURITY_ATTRIBUTES sa { sizeof(sa), nullptr, TRUE };
        HANDLE outRead = nullptr, outWrite = nullptr, inRead = nullptr, inWrite = nullptr;
        if (!CreatePipe(&outRead, &outWrite, &sa, 0) || !CreatePipe(&inRead, &inWrite, &sa, 0)) {
            addLog("\n\n**Couldn't start Claude Code** (no pipe).");
            return;
        }
        SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(inWrite, HANDLE_FLAG_INHERIT, 0);
        STARTUPINFOW si {};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = inRead;
        si.hStdOutput = outWrite;
        si.hStdError = outWrite;
        PROCESS_INFORMATION pi {};
        auto wcmd = widen(cmd);
        auto wdir = widen(agentFolder());
        BOOL ok = CreateProcessW(nullptr, wcmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
            wdir.empty() ? nullptr : wdir.c_str(), &si, &pi);
        CloseHandle(outWrite);
        CloseHandle(inRead);
        if (!ok) {
            CloseHandle(outRead);
            CloseHandle(inWrite);
            addLog(fmt::format("\n\n**Couldn't start Claude Code** (error {}).", GetLastError()));
            return;
        }
        CloseHandle(pi.hThread);
        a.process = pi.hProcess;
        a.running = true;
        DWORD written = 0;
        WriteFile(inWrite, prompt.data(), static_cast<DWORD>(prompt.size()), &written, nullptr);
        CloseHandle(inWrite);

        std::thread([outRead, proc = pi.hProcess] {
            std::string pending;
            char buf[4096];
            DWORD got = 0;
            while (ReadFile(outRead, buf, sizeof(buf), &got, nullptr) && got > 0) {
                pending.append(buf, got);
                size_t nl;
                while ((nl = pending.find('\n')) != std::string::npos) {
                    auto line = pending.substr(0, nl);
                    pending.erase(0, nl + 1);
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    if (!line.empty()) handleLine(line);
                }
            }
            CloseHandle(outRead);
            WaitForSingleObject(proc, 5000);
            DWORD code = 0;
            GetExitCodeProcess(proc, &code);
            CloseHandle(proc);
            auto& a = agent();
            {
                std::lock_guard lock(a.mutex);
                a.process = nullptr;
            }
            a.running = false;
            if (code != 0) addLog(fmt::format("\n\n<c-ff8888>Claude Code ended (code {}).</c>", code));
            addLog("");
        }).detach();
#else
        addLog("\n\nThe panel only works on Windows for now.");
#endif
    }

    void stopAgent() {
#ifdef GEODE_IS_WINDOWS
        auto& a = agent();
        std::lock_guard lock(a.mutex);
        if (a.process) TerminateProcess(a.process, 1);
#endif
    }

    // What the run is told besides the player's words: where it is, what is selected, how to behave.
    std::string buildPrompt(std::string const& request) {
        auto editor = LevelEditorLayer::get();
        std::string level = editor && editor->m_level ? std::string(editor->m_level->m_levelName) : "?";
        std::vector<int> uids;
        float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
        if (editor && editor->m_editorUI) {
            std::vector<GameObject*> sel;
            if (editor->m_editorUI->m_selectedObject) sel.push_back(editor->m_editorUI->m_selectedObject);
            if (editor->m_editorUI->m_selectedObjects) {
                for (auto obj : CCArrayExt<GameObject*>(editor->m_editorUI->m_selectedObjects)) sel.push_back(obj);
            }
            for (auto obj : sel) {
                uids.push_back(obj->m_uniqueID);
                auto p = obj->getPosition();
                x0 = std::min(x0, p.x);
                x1 = std::max(x1, p.x);
                y0 = std::min(y0, p.y);
                y1 = std::max(y1, p.y);
            }
        }
        std::string selection = uids.empty()
            ? "Nothing is selected."
            : fmt::format("Selected: {} objects (uids {}{}), positions x {:.0f}-{:.0f}, y {:.0f}-{:.0f}.", uids.size(),
                  fmt::join(std::vector<int>(uids.begin(), uids.begin() + std::min<size_t>(uids.size(), 200)), ","),
                  uids.size() > 200 ? ",..." : "", x0, x1, y0, y1);
        return fmt::format(
            "[From the Deco panel inside the Geometry Dash editor. The player reads your replies in a small panel: keep them "
            "short. They can't answer questions mid-run, so make sensible choices yourself and say what you chose. Use the "
            "gd-deco-brief skill and the gd-deco tools. Work on the selection unless told otherwise. Never save the level; "
            "never use the undo tool. GRIEF / hell requests: decorate_with_style with tags [\"hell\"] and reference \"grief castle\" "
            "(inside glow, inside details, spike glow). \"make a grief background\" (or \"injury background\"): make_background with tags [\"grief\"] / [\"injury\"] over the selection or the view. \"injury\": the same GRIEF look in deep blue: tags [\"injury\"]. A learned reference's name works as a tag too: \"tsunami\", "
            "\"tsunami day\" (the creator's own pieces as templates). When the player says it is a monster or a structure, add "
            "the tag \"monster\" or \"structure\" (a monster gets no castle features and few textures).]\nLevel: {}\n{}\n\nRequest: {}",
            level, selection, request);
    }

    class DecoPanel : public Popup {
    protected:
        TextInput* m_input = nullptr;
        MDTextArea* m_log = nullptr;
        CCLabelBMFont* m_state = nullptr;
        int m_shown = -1;

        bool init() {
            if (!Popup::init(440.f, 290.f)) return false;
            this->setTitle("Deco AI");
            auto size = m_mainLayer->getContentSize();

            m_log = MDTextArea::create("", CCSize(400.f, 160.f));
            m_log->setPosition(size.width / 2, size.height / 2 + 22.f);
            m_mainLayer->addChild(m_log);

            m_input = TextInput::create(310.f, "What should I do with the selection?", "chatFont.fnt");
            m_input->setMaxCharCount(600);
            m_input->setCommonFilter(CommonFilter::Text);
            m_input->setPosition(size.width / 2 - 45.f, 42.f);
            m_mainLayer->addChild(m_input);

            auto menu = CCMenu::create();
            menu->setPosition(0, 0);
            m_mainLayer->addChild(menu);
            auto send = CCMenuItemSpriteExtra::create(ButtonSprite::create("Send", "goldFont.fnt", "GJ_button_01.png", .7f), this,
                menu_selector(DecoPanel::onSend));
            send->setPosition(size.width / 2 + 160.f, 42.f);
            menu->addChild(send);
            auto stop = CCMenuItemSpriteExtra::create(ButtonSprite::create("Stop", "goldFont.fnt", "GJ_button_06.png", .55f), this,
                menu_selector(DecoPanel::onStop));
            stop->setPosition(size.width - 40.f, size.height - 22.f);
            menu->addChild(stop);
            auto clear = CCMenuItemSpriteExtra::create(ButtonSprite::create("New chat", "goldFont.fnt", "GJ_button_04.png", .5f), this,
                menu_selector(DecoPanel::onNewChat));
            clear->setPosition(58.f, size.height - 22.f);
            menu->addChild(clear);

            m_state = CCLabelBMFont::create("", "chatFont.fnt");
            m_state->setScale(.6f);
            m_state->setPosition(size.width / 2, 18.f);
            m_mainLayer->addChild(m_state);

            this->schedule(schedule_selector(DecoPanel::refresh), .2f);
            this->refresh(0);
            return true;
        }

        void refresh(float) {
            auto& a = agent();
            std::string text;
            int version;
            {
                std::lock_guard lock(a.mutex);
                version = a.version;
                if (version != m_shown) text = a.log;
            }
            if (version != m_shown) {
                m_shown = version;
                m_log->setString(text.c_str());
                // Jump to the end so the newest reply shows (content y 0 = scrolled to the bottom).
                if (auto scroll = m_log->getScrollLayer()) {
                    auto content = scroll->m_contentLayer;
                    if (content && content->getContentSize().height > scroll->getContentSize().height) content->setPositionY(0);
                }
            }
            bool hasChat;
            {
                std::lock_guard lock(a.mutex);
                hasChat = !a.sessionId.empty();
            }
            m_state->setString(a.running ? "Working..." : (hasChat ? "Ready (continues the same chat)" : ""));
        }

        void onSend(CCObject*) {
            auto text = m_input->getString();
            if (text.empty()) return;
            if (agent().running) {
                Notification::create("Still working on the last request", NotificationIcon::Warning, 2.f)->show();
                return;
            }
            addLog(fmt::format("\n\n---\n\n**You:** {}", text));
            startAgent(buildPrompt(text));
            m_input->setString("");
        }

        void onStop(CCObject*) {
            if (!agent().running) return;
            stopAgent();
            addLog("\n\n**Stopped.**");
        }

        void onNewChat(CCObject*) {
            if (agent().running) return;
            auto& a = agent();
            {
                std::lock_guard lock(a.mutex);
                a.sessionId.clear();
                a.log = "New chat. Select something, type what you want, and press **Send**.";
                a.version++;
            }
        }

    public:
        static DecoPanel* create() {
            auto ret = new DecoPanel();
            if (ret->init()) {
                ret->autorelease();
                return ret;
            }
            delete ret;
            return nullptr;
        }
    };
}

class $modify(DMEditorUI, EditorUI) {
    bool init(LevelEditorLayer* editor) {
        if (!EditorUI::init(editor)) return false;
        auto spr = ButtonSprite::create("AI", "goldFont.fnt", "GJ_button_01.png", .8f);
        spr->setScale(.6f);
        auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(DMEditorUI::onDecoPanel));
        btn->setID("deco-ai-button"_spr);
        if (auto menu = this->getChildByID("settings-menu")) {
            menu->addChild(btn);
            menu->updateLayout();
        }
        else {
            auto menu2 = CCMenu::create();
            auto win = CCDirector::get()->getWinSize();
            menu2->setPosition(win.width - 110.f, win.height - 20.f);
            menu2->addChild(btn);
            this->addChild(menu2, 100);
        }
        return true;
    }

    void onDecoPanel(CCObject*) {
        if (auto panel = DecoPanel::create()) panel->show();
    }
};
