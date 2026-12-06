#pragma once

#include <string>

class LevelEditorLayer;

namespace dm {
    // A JPEG of the editor view (without the editor's buttons), base64-encoded, at most maxWidth pixels wide.
    // Main thread only. Empty (and error set) on failure.
    std::string captureEditorJpeg(LevelEditorLayer* editor, int maxWidth, std::string& error);
}
