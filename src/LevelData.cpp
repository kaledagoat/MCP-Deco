#include "LevelData.hpp"

#include <charconv>
#include <cstdlib>

namespace dm {
    namespace {
        double toDouble(std::string_view s, double def = 0) {
            if (s.empty()) return def;
            std::string tmp(s);
            char* end = nullptr;
            double v = std::strtod(tmp.c_str(), &end);
            return end == tmp.c_str() ? def : v;
        }
        int toInt(std::string_view s, int def = 0) {
            int v = def;
            auto r = std::from_chars(s.data(), s.data() + s.size(), v);
            if (r.ec != std::errc()) return static_cast<int>(toDouble(s, def));
            return v;
        }

        // Calls fn(key, value) for each "key,value" pair of an object string.
        template <class Fn>
        void forEachPair(std::string_view obj, Fn&& fn) {
            size_t pos = 0;
            while (pos < obj.size()) {
                size_t c1 = obj.find(',', pos);
                if (c1 == std::string_view::npos) break;
                size_t c2 = obj.find(',', c1 + 1);
                auto key = obj.substr(pos, c1 - pos);
                auto value = obj.substr(c1 + 1, c2 == std::string_view::npos ? std::string_view::npos : c2 - c1 - 1);
                fn(key, value);
                if (c2 == std::string_view::npos) break;
                pos = c2 + 1;
            }
        }

        void parseColors(std::string_view kS38, std::vector<ColorChannel>& out) {
            size_t pos = 0;
            while (pos <= kS38.size()) {
                size_t bar = kS38.find('|', pos);
                auto entry = kS38.substr(pos, bar == std::string_view::npos ? std::string_view::npos : bar - pos);
                if (!entry.empty()) {
                    ColorChannel c;
                    // "_"-separated key/value pairs
                    size_t p = 0;
                    std::string_view key;
                    bool isKey = true;
                    while (p <= entry.size()) {
                        size_t u = entry.find('_', p);
                        auto part = entry.substr(p, u == std::string_view::npos ? std::string_view::npos : u - p);
                        if (isKey) key = part;
                        else {
                            if (key == "1") c.r = toInt(part, 255);
                            else if (key == "2") c.g = toInt(part, 255);
                            else if (key == "3") c.b = toInt(part, 255);
                            else if (key == "4") c.playerColor = toInt(part) > 0 ? toInt(part) : 0;
                            else if (key == "5") c.blending = part == "1";
                            else if (key == "6") c.channel = toInt(part);
                            else if (key == "7") c.opacity = toDouble(part, 1);
                            else if (key == "9") c.copyOf = toInt(part);
                        }
                        isKey = !isKey;
                        if (u == std::string_view::npos) break;
                        p = u + 1;
                    }
                    if (c.channel > 0) out.push_back(c);
                }
                if (bar == std::string_view::npos) break;
                pos = bar + 1;
            }
        }
    }

    bool isTriggerId(int id) {
        switch (id) {
            case 899: case 901: case 1006: case 1007: case 1049: case 1268: case 1346: case 1347: case 1585:
            case 1595: case 1611: case 1616: case 1811: case 1812: case 1814: case 1815: case 1817: case 1912:
            case 1913: case 1914: case 1916: case 1917: case 1934: case 1935: case 2015: case 2062: case 2066:
            case 2067: case 2068: case 2899: case 2903: case 2999: case 3016: case 3033: case 3600: case 3602:
            case 3603: case 3604: case 3605: case 3608: case 3614: case 3615: case 3617: case 3618: case 3619:
            case 3620: case 3641: case 3660: case 3662:
                return true;
            default:
                return (id >= 2904 && id <= 2919) || (id >= 3006 && id <= 3024) || (id >= 3029 && id <= 3031);
        }
    }

    LevelData parseLevelString(std::string_view text) {
        LevelData level;
        size_t pos = 0;
        bool header = true;
        while (pos < text.size()) {
            size_t semi = text.find(';', pos);
            auto obj = text.substr(pos, semi == std::string_view::npos ? std::string_view::npos : semi - pos);
            if (header) {
                header = false;
                forEachPair(obj, [&](std::string_view k, std::string_view v) {
                    if (k == "kS38") parseColors(v, level.colors);
                });
            }
            else if (!obj.empty()) {
                LevelObject o;
                double legacyScale = 1;
                bool hasScaleX = false, hasScaleY = false;
                forEachPair(obj, [&](std::string_view k, std::string_view v) {
                    int key = toInt(k, -1);
                    switch (key) {
                        case 1: o.id = toInt(v); break;
                        case 2: o.x = toDouble(v); break;
                        case 3: o.y = toDouble(v); break;
                        case 4: o.flipX = v == "1"; break;
                        case 5: o.flipY = v == "1"; break;
                        case 6: o.rotation = toDouble(v); break;
                        case 21: o.color = toInt(v); break;
                        case 22: o.detailColor = toInt(v); break;
                        case 24: o.zLayer = toInt(v); break;
                        case 25: o.zOrder = toInt(v); o.hasZOrder = true; break;
                        case 121: o.noTouch = v == "1"; break;
                        case 32: legacyScale = toDouble(v, 1); break;
                        case 128: o.scaleX = toDouble(v, 1); hasScaleX = true; break;
                        case 129: o.scaleY = toDouble(v, 1); hasScaleY = true; break;
                        case 57: {
                            size_t p = 0;
                            while (p <= v.size()) {
                                size_t dot = v.find('.', p);
                                auto g = v.substr(p, dot == std::string_view::npos ? std::string_view::npos : dot - p);
                                if (!g.empty()) o.groups.push_back(toInt(g));
                                if (dot == std::string_view::npos) break;
                                p = dot + 1;
                            }
                            break;
                        }
                        default: break;
                    }
                });
                if (!hasScaleX) o.scaleX = legacyScale;
                if (!hasScaleY) o.scaleY = legacyScale;
                if (isTriggerId(o.id)) {
                    forEachPair(obj, [&](std::string_view k, std::string_view v) { o.trigger[toInt(k, -1)] = std::string(v); });
                }
                if (o.id > 0) level.objects.push_back(std::move(o));
            }
            if (semi == std::string_view::npos) break;
            pos = semi + 1;
        }
        return level;
    }

    bool extractPlistLevel(std::string_view plist, std::string& name, std::string& compressedLevel) {
        auto value = [&](std::string_view key) -> std::string_view {
            std::string tag = "<k>" + std::string(key) + "</k><s>";
            size_t at = plist.find(tag);
            if (at == std::string_view::npos) return {};
            size_t start = at + tag.size();
            size_t end = plist.find("</s>", start);
            if (end == std::string_view::npos) return {};
            return plist.substr(start, end - start);
        };
        name = std::string(value("k2"));
        compressedLevel = std::string(value("k4"));
        return !compressedLevel.empty();
    }
}
