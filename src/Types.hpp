#pragma once

#include <string>
#include <vector>

namespace dm {
    // Level coordinates: one grid block is 30 units, x grows right, y grows up.
    inline constexpr double kGrid = 30.0;

    struct Rect {
        double minX = 0, minY = 0, maxX = 0, maxY = 0;
        double width() const { return maxX - minX; }
        double height() const { return maxY - minY; }
        bool contains(double x, double y) const { return x >= minX && x <= maxX && y >= minY && y <= maxY; }
        bool intersects(Rect const& o) const { return minX < o.maxX && o.minX < maxX && minY < o.maxY && o.minY < maxY; }
        bool valid() const { return maxX > minX && maxY > minY; }
    };

    // One object to create. Zero / empty fields keep the object's own default.
    struct PlaceSpec {
        int id = 1;
        double x = 0, y = 0;
        double rotation = 0; // degrees, clockwise (as in the editor)
        double scaleX = 1, scaleY = 1;
        bool flipX = false, flipY = false;
        int color = 0;       // main color channel
        int detailColor = 0; // secondary color channel
        int zLayer = 0;      // the game's raw z layer value (see zLayerFromName)
        int zOrder = 0;
        bool hasZOrder = false;
        bool noTouch = false; // solids/hazards used as decoration: no collision
        std::vector<int> groups;
        int editorLayer = -1; // -1: the editor's current layer
        std::vector<std::pair<int, std::string>> keys; // more object keys (trigger settings)
    };

    // "B5".."B1", "T1".."T4", "default" -> the game's z layer value (0 = default); false if unknown.
    bool zLayerFromName(std::string const& name, int& out);
    std::string zLayerName(int value);
}
