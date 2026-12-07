#pragma once

// Editor helpers shared by the tool files (EditorTools.cpp, StyleTools.cpp). Main thread only unless noted.

#include "Mcp.hpp"
#include "Style.hpp"
#include "Types.hpp"

#include <Geode/Geode.hpp>

#include <optional>
#include <set>
#include <string>
#include <vector>

namespace dm::ed {
    ToolResult ok(matjson::Value const& value);
    ToolResult fail(std::string message);

    std::string kindOf(GameObject* obj);
    Kind kindEnum(std::string const& kind);

    struct CatalogEntry {
        int id;
        std::string frame;
        std::string kind;
        float w, h;
        bool slope = false;
        int defColor = 0, defDetail = 0; // the channels the object uses when none is set
    };
    std::vector<CatalogEntry> const& catalog();
    std::string spriteOf(int id);

    LevelEditorLayer* editorFor(bool editing, std::string& error);
    std::vector<GameObject*> allObjects(LevelEditorLayer* editor);
    std::vector<GameObject*> selectedObjects(LevelEditorLayer* editor);
    std::vector<GameObject*> objectsIn(LevelEditorLayer* editor, Rect const& area);
    std::vector<Rect> solidRects(std::vector<GameObject*> const& objs);
    // Solids split for styled decorating: whole blocks as grid rects, slopes and other shapes as anchors.
    void splitSolids(std::vector<GameObject*> const& objs, std::vector<Rect>& gridRects, std::vector<ShapeAnchor>& anchors,
        std::vector<GameObject*>* structure = nullptr, std::vector<Rect>* strokes = nullptr, std::vector<PlaceSpec>* spikes = nullptr,
        std::vector<PlaceSpec>* strokeSpecs = nullptr);
    Rect viewRect(LevelEditorLayer* editor, bool aboveToolbar);
    std::optional<Rect> boundsOf(std::vector<GameObject*> const& objs);
    std::optional<Rect> areaArg(matjson::Value const& args);
    matjson::Value rectJson(Rect const& r);

    int intArg(matjson::Value const& args, char const* key, int def);
    double numArg(matjson::Value const& args, char const* key, double def);
    bool boolArg(matjson::Value const& args, char const* key, bool def);
    std::string strArg(matjson::Value const& args, char const* key, std::string const& def);

    std::optional<std::string> checkPlaceable(int id);
    // One undo step, selects what it made. `extra` fields are merged into the answer.
    ToolResult placeBatch(LevelEditorLayer* editor, std::vector<PlaceSpec> specs, char const* what,
        matjson::Value const& extra = matjson::Value::object());

    bool validChannel(int channel);
    // Sets a colour channel's start colour (saved settings and what the editor shows now).
    bool setChannelColor(LevelEditorLayer* editor, int channel, cocos2d::ccColor3B color, bool blending, float opacity);
    // Channels this level already uses (objects that reference them, or set to something other than plain white).
    std::set<int> usedChannels(LevelEditorLayer* editor);

    // Runs fn on the game's main thread and waits (up to 30 s). Safe from the server's threads.
    ToolResult onMainThread(std::function<ToolResult()> fn);
}

namespace dm {
    // Style library tools (StyleTools.cpp). learnStyleTool runs on the server thread; the rest on the main thread.
    ToolResult listStylesTool(matjson::Value const& args);
    ToolResult learnStyleTool(matjson::Value const& args);
    ToolResult getStyleTool(matjson::Value const& args);
    ToolResult tagStyleTool(matjson::Value const& args);
    ToolResult decorateWithStyleTool(matjson::Value const& args);
    ToolResult planDecoTool(matjson::Value const& args);
    ToolResult learnReferenceTool(matjson::Value const& args);
    ToolResult openStylesFolderTool(matjson::Value const& args);
    ToolResult makeBackgroundTool(matjson::Value const& args);
}
