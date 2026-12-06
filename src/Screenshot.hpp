#pragma once

#include "Types.hpp"

#include <optional>
#include <set>
#include <string>
#include <vector>

class LevelEditorLayer;
class GameObject;

namespace dm {
    struct ShotOptions {
        int maxWidth = 1280;
        std::optional<Rect> area;                 // frame exactly this area (level coordinates), then put the camera back
        std::optional<std::set<int>> only;        // render only these objects (uids)...
        bool context = false;                     // ... with the rest faded behind them instead of hidden
        std::vector<GameObject*> const* objects = nullptr; // every object in the level (needed with `only`)
    };

    // A JPEG of the editor view (without the editor's buttons), base64-encoded, at most maxWidth pixels wide.
    // Main thread only. Empty (and error set) on failure.
    std::string captureEditorJpeg(LevelEditorLayer* editor, ShotOptions const& options, std::string& error);
    std::string captureEditorJpeg(LevelEditorLayer* editor, int maxWidth, std::string& error);
}
