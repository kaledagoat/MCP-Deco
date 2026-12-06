#pragma once

#include "Types.hpp"

#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace dm {
    // One object from a level string (only the properties decoration and animation use).
    struct LevelObject {
        int id = 0;
        double x = 0, y = 0;
        double rotation = 0;
        double scaleX = 1, scaleY = 1;
        bool flipX = false, flipY = false;
        int color = 0, detailColor = 0;
        int zLayer = 0, zOrder = 0;
        bool hasZOrder = false;
        bool noTouch = false; // key 121: a solid/hazard used as decoration
        std::vector<int> groups;
        std::map<int, std::string> trigger; // every key, kept only for trigger objects
    };

    struct ColorChannel {
        int channel = 0;
        int r = 255, g = 255, b = 255;
        bool blending = false;
        double opacity = 1;
        int copyOf = 0;
        int playerColor = 0;
    };

    struct LevelData {
        std::string name;
        std::vector<LevelObject> objects;
        std::vector<ColorChannel> colors;
    };

    // Object ids of the animation triggers we read (color, move, pulse, alpha, toggle, spawn, rotate, ...).
    bool isTriggerId(int id);

    // Parses a decompressed level string ("kS38,...,kA..;1,1,2,15,3,105;...").
    LevelData parseLevelString(std::string_view text);

    // A .gmd / .gdlvl plist: the level's name (k2) and its still-compressed object data (k4).
    bool extractPlistLevel(std::string_view plist, std::string& name, std::string& compressedLevel);
}
