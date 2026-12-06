#include "ObjectString.hpp"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace dm {
    namespace {
        struct ZLayerName {
            char const* name;
            int value;
        };
        constexpr ZLayerName kZLayers[] = {
            { "B5", -5 }, { "B4", -3 }, { "B3", -1 }, { "B2", 1 }, { "B1", 3 },
            { "T1", 5 },  { "T2", 7 },  { "T3", 9 },  { "T4", 11 }, { "default", 0 },
        };

        // Object string keys (the game's level format).
        constexpr int kId = 1, kX = 2, kY = 3, kFlipX = 4, kFlipY = 5, kRotation = 6, kEditorLayer = 20, kColor = 21,
                      kDetailColor = 22, kZLayer = 24, kZOrder = 25, kGroups = 57, kNoTouch = 121, kScaleX = 128, kScaleY = 129;
    }

    bool zLayerFromName(std::string const& name, int& out) {
        for (auto const& z : kZLayers) {
            std::string a = name, b = z.name;
            for (auto& c : a) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            for (auto& c : b) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            if (a == b) {
                out = z.value;
                return true;
            }
        }
        return false;
    }

    std::string zLayerName(int value) {
        for (auto const& z : kZLayers) {
            if (z.value == value) return z.name;
        }
        return "default";
    }

    std::string formatNumber(double value) {
        if (!std::isfinite(value)) return "0";
        char buf[64];
        std::snprintf(buf, sizeof buf, "%.3f", value);
        std::string s = buf;
        while (!s.empty() && s.back() == '0') s.pop_back();
        if (!s.empty() && s.back() == '.') s.pop_back();
        if (s == "-0") s = "0";
        return s;
    }

    std::string buildObjectString(PlaceSpec const& spec) {
        std::string out;
        auto add = [&](int key, std::string const& value) {
            if (!out.empty()) out += ',';
            out += std::to_string(key);
            out += ',';
            out += value;
        };
        add(kId, std::to_string(spec.id));
        add(kX, formatNumber(spec.x));
        add(kY, formatNumber(spec.y));
        if (spec.flipX) add(kFlipX, "1");
        if (spec.flipY) add(kFlipY, "1");
        double rot = std::fmod(spec.rotation, 360.0);
        if (rot < 0) rot += 360.0;
        if (std::fabs(rot) > 1e-6 && std::fabs(rot - 360.0) > 1e-6) add(kRotation, formatNumber(rot));
        if (spec.editorLayer >= 0) add(kEditorLayer, std::to_string(spec.editorLayer));
        if (spec.color > 0) add(kColor, std::to_string(spec.color));
        if (spec.detailColor > 0) add(kDetailColor, std::to_string(spec.detailColor));
        if (spec.zLayer != 0) add(kZLayer, std::to_string(spec.zLayer));
        if (spec.hasZOrder) add(kZOrder, std::to_string(spec.zOrder));
        if (spec.noTouch) add(kNoTouch, "1");
        if (!spec.groups.empty()) {
            std::string groups;
            for (size_t i = 0; i < spec.groups.size(); ++i) {
                if (i) groups += '.';
                groups += std::to_string(spec.groups[i]);
            }
            add(kGroups, groups);
        }
        if (std::fabs(spec.scaleX - 1.0) > 1e-6) add(kScaleX, formatNumber(spec.scaleX));
        if (std::fabs(spec.scaleY - 1.0) > 1e-6) add(kScaleY, formatNumber(spec.scaleY));
        for (auto const& [key, value] : spec.keys) add(key, value);
        return out;
    }

    std::map<int, std::string> parseObjectString(std::string_view text) {
        std::map<int, std::string> out;
        size_t pos = 0;
        while (pos < text.size()) {
            size_t comma = text.find(',', pos);
            if (comma == std::string_view::npos) break;
            size_t next = text.find(',', comma + 1);
            auto key = text.substr(pos, comma - pos);
            auto value = text.substr(comma + 1, next == std::string_view::npos ? std::string_view::npos : next - comma - 1);
            char* end = nullptr;
            std::string keyStr(key);
            long k = std::strtol(keyStr.c_str(), &end, 10);
            if (end && *end == '\0' && !keyStr.empty()) out[static_cast<int>(k)] = std::string(value);
            if (next == std::string_view::npos) break;
            pos = next + 1;
        }
        return out;
    }
}
