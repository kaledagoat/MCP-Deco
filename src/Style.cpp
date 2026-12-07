#include "Style.hpp"

#include "ObjectString.hpp"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <map>
#include <optional>
#include <random>
#include <unordered_map>

namespace dm {
    namespace {
        constexpr double kHalf = kGrid / 2.0;
        constexpr double kEdgeBandOut = 36;   // how far outside an edge a piece still belongs to it
        constexpr double kEdgeBandIn = 8;     // ... and how far inside the block
        constexpr double kCornerReach = 24;
        constexpr double kPatch = 90;         // background patches are 3x3 cells
        constexpr size_t kKeepEdgeMotifs = 60;
        constexpr size_t kKeepCornerMotifs = 40;
        constexpr size_t kKeepInteriorMotifs = 60;
        constexpr size_t kKeepPatches = 160;
        constexpr size_t kMaxPiecesPerMotif = 40;
        // Biggest piece (its longer side, scaled) a motif may keep: bigger ones belong to a large composition, not
        // to the edge or block they happen to be near, and swamp a small target.
        constexpr double kMaxEdgePiece = 45;
        constexpr double kMaxBlockPiece = 60;
        constexpr double kMaxPatchPiece = 135;

        // Edge / corner frames. Side 0 = top (normal up), then clockwise: right, bottom, left. Each frame is the
        // top frame turned clockwise by `base` degrees (the game's rotation direction).
        struct Frame {
            double tx, ty, nx, ny, base;
        };
        constexpr Frame kFrames[4] = {
            { 1, 0, 0, 1, 0 }, { 0, -1, 1, 0, 90 }, { -1, 0, 0, -1, 180 }, { 0, 1, -1, 0, 270 },
        };
        // Outer corners: top-right, bottom-right, bottom-left, top-left (diagonal direction from the block).
        constexpr int kCornerDir[4][2] = { { 1, 1 }, { 1, -1 }, { -1, -1 }, { -1, 1 } };

        double norm360(double a) {
            a = std::fmod(a, 360.0);
            if (a < 0) a += 360.0;
            if (a >= 359.95) a = 0;
            return a;
        }
        double round1(double v) {
            return std::round(v * 10.0) / 10.0;
        }
        int cellOf(double v) {
            return static_cast<int>(std::floor(v / kGrid));
        }
        double centerOf(int c) {
            return c * kGrid + kHalf;
        }

        constexpr double kShapeReach = 24; // how far outside a shape anchor a piece still belongs to it
        constexpr double kDeg = 3.14159265358979 / 180.0;

        // A non-slope shape that touches whole blocks (an outline stroke, a trim piece) is a detail of those blocks,
        // not a structure of its own: it isn't decorated by itself and doesn't take their deco.
        bool detailOfBlocks(ShapeAnchor const& a, CellSet const& solids) {
            if (a.shape.starts_with("slope")) return false;
            double const r = std::max(a.hw, a.hh) + 2;
            for (int cx = cellOf(a.x - r); cx <= cellOf(a.x + r); ++cx) {
                for (int cy = cellOf(a.y - r); cy <= cellOf(a.y + r); ++cy) {
                    if (solids.has(cx, cy)) return true;
                }
            }
            return false;
        }

        // World offset -> the anchor's own frame (rotation undone, then its flips).
        void toLocal(ShapeAnchor const& a, double dx, double dy, double& lx, double& ly) {
            double const c = std::cos(a.rot * kDeg), s = std::sin(a.rot * kDeg);
            lx = dx * c - dy * s;
            ly = dx * s + dy * c;
            if (a.fx) lx = -lx;
            if (a.fy) ly = -ly;
        }
        // ... and back (flips, then the clockwise rotation, as the game draws a sprite).
        void toWorld(ShapeAnchor const& a, double lx, double ly, double& x, double& y) {
            if (a.fx) lx = -lx;
            if (a.fy) ly = -ly;
            double const c = std::cos(a.rot * kDeg), s = std::sin(a.rot * kDeg);
            x = a.x + lx * c + ly * s;
            y = a.y - lx * s + ly * c;
        }
        // A piece's rotation/flips through an anchor's flips (a flip mirrors the rotation's direction).
        void throughFlips(ShapeAnchor const& a, double& rot, bool& fx, bool& fy) {
            if (a.fx) { rot = -rot; fx = !fx; }
            if (a.fy) { rot = -rot; fy = !fy; }
        }

        MotifPiece makePiece(LevelObject const& o, double u, double v, double baseRot) {
            MotifPiece p;
            p.id = o.id;
            p.u = round1(u);
            p.v = round1(v);
            p.rot = round1(norm360(o.rotation - baseRot));
            p.sx = o.scaleX;
            p.sy = o.scaleY;
            p.fx = o.flipX;
            p.fy = o.flipY;
            p.color = o.color;
            p.detail = o.detailColor;
            p.zLayer = o.zLayer;
            p.zOrder = o.zOrder;
            p.hasZOrder = o.hasZOrder;
            p.noTouch = o.noTouch;
            return p;
        }

        // Drop pieces too big for the anchor, and stacked copies (same piece within 8 units: creators stack
        // strokes, but stamped on a small target the stack reads as a blob).
        void cleanPieces(std::vector<MotifPiece>& pieces, std::unordered_map<int, ObjInfo> const& info, double maxSize) {
            std::vector<MotifPiece> out;
            for (auto const& p : pieces) {
                auto it = info.find(p.id);
                double w = it == info.end() ? 30 : it->second.w, h = it == info.end() ? 30 : it->second.h;
                if (std::max(w * std::fabs(p.sx), h * std::fabs(p.sy)) > maxSize) continue;
                bool dup = false;
                for (auto const& q : out) {
                    double dr = std::fabs(norm360(p.rot - q.rot));
                    if (q.id == p.id && q.color == p.color && q.detail == p.detail && q.zLayer == p.zLayer &&
                        std::min(dr, 360 - dr) <= 5 && std::fabs(q.sx - p.sx) < 0.05 && std::fabs(q.sy - p.sy) < 0.05 &&
                        std::fabs(q.u - p.u) <= 8 && std::fabs(q.v - p.v) <= 8) {
                        dup = true;
                        break;
                    }
                }
                if (!dup) out.push_back(p);
            }
            pieces = std::move(out);
        }

        // Same pieces at about the same place = the same motif.
        std::string signature(std::vector<MotifPiece> pieces) {
            std::sort(pieces.begin(), pieces.end(), [](auto const& a, auto const& b) {
                return std::tie(a.id, a.u, a.v) < std::tie(b.id, b.u, b.v);
            });
            std::string s;
            char buf[96];
            for (auto const& p : pieces) {
                std::snprintf(buf, sizeof buf, "%d:%d:%d:%d:%d;", p.id, static_cast<int>(std::lround(p.u / 4)),
                    static_cast<int>(std::lround(p.v / 4)), static_cast<int>(std::lround(p.rot / 30)) % 12,
                    static_cast<int>(std::lround(std::log2(std::max(0.05, std::fabs(p.sx * p.sy))) * 2)));
                s += buf;
            }
            return s;
        }

        // How many 30-unit cells a motif covers along u (its anchor's direction).
        int spanOf(std::vector<MotifPiece> const& pieces, std::unordered_map<int, ObjInfo> const& info) {
            double extent = 0;
            for (auto const& p : pieces) {
                auto it = info.find(p.id);
                double w = it == info.end() ? 30 : it->second.w, h = it == info.end() ? 30 : it->second.h;
                double r = p.rot * 3.14159265358979 / 180.0;
                double half = (std::fabs(std::cos(r)) * w * std::fabs(p.sx) + std::fabs(std::sin(r)) * h * std::fabs(p.sy)) / 2.0;
                extent = std::max(extent, std::fabs(p.u) + half);
            }
            return std::clamp(static_cast<int>(std::lround(2.0 * extent / kGrid)), 1, 12);
        }

        struct MotifBank {
            std::unordered_map<std::string, Motif> bySig;
            std::unordered_map<std::string, std::vector<int>> periods;
            std::vector<std::string> order;
            double maxSize = kMaxEdgePiece;

            // `period`: how many cells further along its row the next decorated anchor was (0 = unknown).
            void add(std::vector<MotifPiece> pieces, std::unordered_map<int, ObjInfo> const& info, int period = 0) {
                cleanPieces(pieces, info, maxSize);
                if (pieces.empty()) return;
                if (pieces.size() > kMaxPiecesPerMotif) pieces.resize(kMaxPiecesPerMotif);
                auto sig = signature(pieces);
                if (period > 0) periods[sig].push_back(period);
                auto it = bySig.find(sig);
                if (it != bySig.end()) {
                    it->second.count++;
                    return;
                }
                Motif m;
                m.span = spanOf(pieces, info);
                m.pieces = std::move(pieces);
                bySig.emplace(sig, std::move(m));
                order.push_back(sig);
            }

            std::vector<Motif> top(size_t keep) const {
                // Patterns the creator repeated come first (most repeated first). Detailed styles where every
                // edge is unique fill the rest with an even sample from across the whole level, not just its start.
                std::vector<std::pair<std::string const*, Motif const*>> repeated, unique, all;
                for (auto const& sig : order) (bySig.at(sig).count > 1 ? repeated : unique).push_back({ &sig, &bySig.at(sig) });
                std::stable_sort(repeated.begin(), repeated.end(), [](auto const& a, auto const& b) { return a.second->count > b.second->count; });
                all = repeated;
                if (all.size() < keep && !unique.empty()) {
                    size_t const want = std::min(keep - all.size(), unique.size());
                    for (size_t i = 0; i < want; ++i) all.push_back(unique[i * unique.size() / want]);
                }
                std::vector<Motif> out;
                for (size_t i = 0; i < all.size() && i < keep; ++i) {
                    Motif m = *all[i].second;
                    // How far apart the creator actually repeated it beats a guess from the pieces' size.
                    auto it = periods.find(*all[i].first);
                    if (it != periods.end() && !it->second.empty()) {
                        auto p = it->second;
                        std::sort(p.begin(), p.end());
                        m.span = std::clamp(p[p.size() / 2], 1, 12);
                    }
                    out.push_back(std::move(m));
                }
                return out;
            }
        };

        struct Quartiles {
            std::vector<double> v;
            void add(double x) { v.push_back(x); }
            matjson::Value json() {
                auto o = matjson::Value::object();
                if (v.empty()) return o;
                std::sort(v.begin(), v.end());
                o["median"] = round1(v[v.size() / 2] * 100) / 100;
                o["low"] = round1(v[v.size() / 4] * 100) / 100;
                o["high"] = round1(v[3 * v.size() / 4] * 100) / 100;
                return o;
            }
        };

        template <class K>
        matjson::Value topCounts(std::map<K, int> const& counts, size_t keep, std::function<matjson::Value(K const&)> const& label) {
            std::vector<std::pair<K, int>> sorted(counts.begin(), counts.end());
            std::stable_sort(sorted.begin(), sorted.end(), [](auto const& a, auto const& b) { return a.second > b.second; });
            auto arr = matjson::Value::array();
            for (size_t i = 0; i < sorted.size() && i < keep; ++i) {
                auto e = matjson::Value::array();
                e.push(label(sorted[i].first));
                e.push(sorted[i].second);
                arr.push(e);
            }
            return arr;
        }

        std::string hexColor(int r, int g, int b) {
            char buf[16];
            std::snprintf(buf, sizeof buf, "#%02X%02X%02X", r & 255, g & 255, b & 255);
            return buf;
        }

        double num(std::map<int, std::string> const& kv, int key, double def = 0) {
            auto it = kv.find(key);
            if (it == kv.end() || it->second.empty()) return def;
            return std::atof(it->second.c_str());
        }

        char const* easingName(int e) {
            static char const* names[] = { "none", "ease in out", "ease in", "ease out", "elastic in out", "elastic in",
                "elastic out", "bounce in out", "bounce in", "bounce out", "exp in out", "exp in", "exp out",
                "sine in out", "sine in", "sine out", "back in out", "back in", "back out" };
            return e >= 0 && e <= 18 ? names[e] : "other";
        }

        // ---- palette: each channel's colour where its pieces are. Header colours, then the last colour trigger
        // before the middle of the channel's pieces (a channel left white at the start and set by a trigger later,
        // like GRIEF 2's 376, takes the colour its pieces were actually shown in).
        std::vector<ColorChannel> effectivePalette(LevelData const& level) {
            std::map<int, ColorChannel> byChannel;
            for (auto const& c : level.colors) byChannel[c.channel] = c;
            std::map<int, std::vector<double>> usedAt;
            std::map<int, std::vector<LevelObject const*>> triggers;
            for (auto const& o : level.objects) {
                if (o.id == 899) {
                    int ch = static_cast<int>(num(o.trigger, 23, 0));
                    if (ch > 0) triggers[ch].push_back(&o);
                    continue;
                }
                if (!o.trigger.empty()) continue;
                if (o.color > 0) usedAt[o.color].push_back(o.x);
                if (o.detailColor > 0 && o.detailColor != o.color) usedAt[o.detailColor].push_back(o.x);
            }
            for (auto& [ch, list] : triggers) {
                std::sort(list.begin(), list.end(), [](auto a, auto b) { return a->x < b->x; });
                double at = 600; // no pieces: the colour near the start
                if (auto u = usedAt.find(ch); u != usedAt.end() && !u->second.empty()) {
                    auto& xs = u->second;
                    std::nth_element(xs.begin(), xs.begin() + xs.size() / 2, xs.end());
                    at = std::max(600.0, xs[xs.size() / 2]);
                }
                LevelObject const* last = nullptr;
                for (auto t : list) {
                    if (t->x > at) break;
                    last = t;
                }
                if (!last) continue;
                auto const& kv = last->trigger;
                auto& c = byChannel[ch];
                c.channel = ch;
                c.r = static_cast<int>(num(kv, 7, c.r));
                c.g = static_cast<int>(num(kv, 8, c.g));
                c.b = static_cast<int>(num(kv, 9, c.b));
                c.blending = num(kv, 17, c.blending ? 1 : 0) != 0;
                c.opacity = num(kv, 35, c.opacity);
                c.copyOf = static_cast<int>(num(kv, 50, 0));
            }
            std::vector<ColorChannel> out;
            for (auto const& [ch, c] : byChannel) out.push_back(c);
            return out;
        }

        // ---- the creator's animation habits
        matjson::Value animationHabits(LevelData const& level) {
            std::map<int, int> counts;
            std::map<std::string, int> pulseFades, moveEase, rotateEase;
            std::map<int, int> pulseSpacing, colorTargets;
            std::map<std::string, int> pulseColors;
            Quartiles moveDur, moveDist, rotDeg, rotDur, alphaDur, alphaOp, colorDur, spawnDelay, pulseFadeOut;
            int pulseToGroup = 0, pulseToChannel = 0, moveX = 0, moveY = 0, moveBoth = 0, spins = 0, sways = 0;
            int spawnTriggered = 0, touchTriggered = 0, total = 0;
            std::vector<double> pulseXs;

            for (auto const& o : level.objects) {
                if (o.trigger.empty()) continue;
                ++total;
                counts[o.id]++;
                auto const& kv = o.trigger;
                if (num(kv, 62) != 0) ++spawnTriggered;
                if (num(kv, 11) != 0) ++touchTriggered;
                switch (o.id) {
                    case 1006: {
                        char buf[64];
                        std::snprintf(buf, sizeof buf, "%g/%g/%g", num(kv, 45), num(kv, 46), num(kv, 47));
                        pulseFades[buf]++;
                        pulseFadeOut.add(num(kv, 47));
                        if (num(kv, 52) != 0) ++pulseToGroup;
                        else ++pulseToChannel;
                        if (num(kv, 48) == 0) pulseColors[hexColor(static_cast<int>(num(kv, 7, 255)), static_cast<int>(num(kv, 8, 255)), static_cast<int>(num(kv, 9, 255)))]++;
                        if (num(kv, 62) == 0) pulseXs.push_back(o.x);
                        break;
                    }
                    case 901: {
                        double dx = num(kv, 28), dy = num(kv, 29);
                        moveDur.add(num(kv, 10));
                        moveDist.add(std::fabs(dx) + std::fabs(dy));
                        if (dx != 0 && dy != 0) ++moveBoth;
                        else if (dx != 0) ++moveX;
                        else if (dy != 0) ++moveY;
                        moveEase[easingName(static_cast<int>(num(kv, 30)))]++;
                        break;
                    }
                    case 1346: {
                        double deg = num(kv, 68) + 360 * num(kv, 69);
                        rotDeg.add(deg);
                        rotDur.add(num(kv, 10));
                        if (std::fabs(deg) >= 360) ++spins;
                        else if (std::fabs(deg) <= 45) ++sways;
                        rotateEase[easingName(static_cast<int>(num(kv, 30)))]++;
                        break;
                    }
                    case 1007:
                        alphaDur.add(num(kv, 10));
                        alphaOp.add(num(kv, 35, 1));
                        break;
                    case 899:
                        colorDur.add(num(kv, 10));
                        colorTargets[static_cast<int>(num(kv, 23))]++;
                        break;
                    case 1268:
                        spawnDelay.add(num(kv, 63));
                        break;
                    default: break;
                }
            }
            std::sort(pulseXs.begin(), pulseXs.end());
            for (size_t i = 1; i < pulseXs.size(); ++i) {
                double gap = pulseXs[i] - pulseXs[i - 1];
                if (gap >= 1 && gap <= 1200) pulseSpacing[static_cast<int>(std::lround(gap))]++;
            }

            auto out = matjson::Value::object();
            out["triggers"] = total;
            out["spawn_triggered"] = spawnTriggered;
            out["touch_triggered"] = touchTriggered;
            auto names = [](int id) -> matjson::Value {
                switch (id) {
                    case 899: return "color"; case 901: return "move"; case 1006: return "pulse"; case 1007: return "alpha";
                    case 1049: return "toggle"; case 1268: return "spawn"; case 1346: return "rotate"; case 1347: return "follow";
                    default: return id;
                }
            };
            out["types"] = topCounts<int>(counts, 12, names);

            auto pulse = matjson::Value::object();
            pulse["count"] = counts[1006];
            pulse["to_group"] = pulseToGroup;
            pulse["to_channel"] = pulseToChannel;
            pulse["fade_in_hold_fade_out"] = topCounts<std::string>(pulseFades, 6, [](auto const& s) { return matjson::Value(s); });
            pulse["fade_out"] = pulseFadeOut.json();
            pulse["colors"] = topCounts<std::string>(pulseColors, 5, [](auto const& s) { return matjson::Value(s); });
            pulse["spacing_units"] = topCounts<int>(pulseSpacing, 5, [](int g) { return matjson::Value(g); });
            out["pulse"] = pulse;

            auto move = matjson::Value::object();
            move["count"] = counts[901];
            move["duration"] = moveDur.json();
            move["distance"] = moveDist.json();
            move["easing"] = topCounts<std::string>(moveEase, 5, [](auto const& s) { return matjson::Value(s); });
            move["axis"] = matjson::Value::object();
            move["axis"]["x"] = moveX;
            move["axis"]["y"] = moveY;
            move["axis"]["both"] = moveBoth;
            out["move"] = move;

            auto rotate = matjson::Value::object();
            rotate["count"] = counts[1346];
            rotate["degrees"] = rotDeg.json();
            rotate["duration"] = rotDur.json();
            rotate["spins"] = spins;
            rotate["small_sways"] = sways;
            rotate["easing"] = topCounts<std::string>(rotateEase, 4, [](auto const& s) { return matjson::Value(s); });
            out["rotate"] = rotate;

            auto alpha = matjson::Value::object();
            alpha["count"] = counts[1007];
            alpha["duration"] = alphaDur.json();
            alpha["opacity"] = alphaOp.json();
            out["alpha"] = alpha;

            auto color = matjson::Value::object();
            color["count"] = counts[899];
            color["duration"] = colorDur.json();
            color["targets"] = topCounts<int>(colorTargets, 8, [](int c) { return matjson::Value(c); });
            out["color"] = color;

            out["toggle_count"] = counts[1049];
            auto spawn = matjson::Value::object();
            spawn["count"] = counts[1268];
            spawn["delay"] = spawnDelay.json();
            out["spawn"] = spawn;
            return out;
        }

        // ---- motif (de)serialisation
        matjson::Value pieceJson(MotifPiece const& p) {
            auto a = matjson::Value::array();
            a.push(p.id);
            a.push(p.u);
            a.push(p.v);
            a.push(p.rot);
            a.push(round1(p.sx * 100) / 100);
            a.push(round1(p.sy * 100) / 100);
            a.push((p.fx ? 1 : 0) | (p.fy ? 2 : 0) | (p.hasZOrder ? 4 : 0) | (p.noTouch ? 8 : 0));
            a.push(p.color);
            a.push(p.detail);
            a.push(p.zLayer);
            a.push(p.zOrder);
            return a;
        }

        bool pieceFrom(matjson::Value const& a, MotifPiece& p) {
            if (!a.isArray() || a.size() < 11) return false;
            p.id = static_cast<int>(a[0].asInt().unwrapOr(0));
            p.u = a[1].asDouble().unwrapOr(0);
            p.v = a[2].asDouble().unwrapOr(0);
            p.rot = a[3].asDouble().unwrapOr(0);
            p.sx = a[4].asDouble().unwrapOr(1);
            p.sy = a[5].asDouble().unwrapOr(1);
            int flags = static_cast<int>(a[6].asInt().unwrapOr(0));
            p.fx = flags & 1;
            p.fy = flags & 2;
            p.hasZOrder = flags & 4;
            p.noTouch = flags & 8;
            p.color = static_cast<int>(a[7].asInt().unwrapOr(0));
            p.detail = static_cast<int>(a[8].asInt().unwrapOr(0));
            p.zLayer = static_cast<int>(a[9].asInt().unwrapOr(0));
            p.zOrder = static_cast<int>(a[10].asInt().unwrapOr(0));
            return p.id > 0;
        }

        matjson::Value setJson(MotifSet const& s) {
            auto o = matjson::Value::object();
            o["seen"] = s.anchorsSeen;
            o["decorated"] = s.anchorsDecorated;
            auto motifs = matjson::Value::array();
            for (auto const& m : s.motifs) {
                auto mj = matjson::Value::object();
                mj["n"] = m.count;
                mj["span"] = m.span;
                auto pieces = matjson::Value::array();
                for (auto const& p : m.pieces) pieces.push(pieceJson(p));
                mj["p"] = pieces;
                motifs.push(mj);
            }
            o["motifs"] = motifs;
            return o;
        }

        void setFrom(matjson::Value const& o, MotifSet& s) {
            s.anchorsSeen = static_cast<int>(o["seen"].asInt().unwrapOr(0));
            s.anchorsDecorated = static_cast<int>(o["decorated"].asInt().unwrapOr(0));
            s.motifs.clear();
            if (!o["motifs"].isArray()) return;
            for (auto const& mj : o["motifs"]) {
                Motif m;
                m.count = static_cast<int>(mj["n"].asInt().unwrapOr(1));
                m.span = std::clamp(static_cast<int>(mj["span"].asInt().unwrapOr(1)), 1, 12);
                if (mj["p"].isArray()) {
                    for (auto const& pj : mj["p"]) {
                        MotifPiece p;
                        if (pieceFrom(pj, p)) m.pieces.push_back(p);
                    }
                }
                if (!m.pieces.empty()) s.motifs.push_back(std::move(m));
            }
        }
    }

    // ------------------------------------------------------------------ CellSet

    bool isStroke(bool slope, double w, double h) {
        return !slope && std::min(w, h) < 8;
    }

    bool isGridBlock(bool slope, double w, double h) {
        auto whole = [](double v) { double n = std::round(v / kGrid); return n >= 1 && std::fabs(v - n * kGrid) < 1.5; };
        return !slope && whole(w) && whole(h);
    }

    std::string shapeKey(bool slope, double w, double h) {
        char buf[48];
        std::snprintf(buf, sizeof buf, "%s %ldx%ld", slope ? "slope" : "block", std::lround(w), std::lround(h));
        return buf;
    }

    CellSet CellSet::fromRects(std::vector<Rect> const& rects) {
        CellSet out;
        constexpr double kMinCover = 0.4 * kGrid * kGrid;
        for (auto const& r : rects) {
            if (!r.valid()) continue;
            int x0 = cellOf(r.minX + 0.01), x1 = cellOf(r.maxX - 0.01);
            int y0 = cellOf(r.minY + 0.01), y1 = cellOf(r.maxY - 0.01);
            if (x1 - x0 > 400 || y1 - y0 > 400) continue;
            for (int cx = x0; cx <= x1; ++cx) {
                for (int cy = y0; cy <= y1; ++cy) {
                    double ox = std::min(r.maxX, (cx + 1) * kGrid) - std::max(r.minX, cx * kGrid);
                    double oy = std::min(r.maxY, (cy + 1) * kGrid) - std::max(r.minY, cy * kGrid);
                    if (ox > 0 && oy > 0 && ox * oy >= kMinCover) out.add(cx, cy);
                }
            }
        }
        return out;
    }

    // ------------------------------------------------------------------ learning

    Style learnStyle(LevelData const& level, InfoFn const& infoFn, std::string name, std::vector<std::string> tags) {
        Style style;
        style.name = std::move(name);
        style.tags = std::move(tags);
        style.sourceLevel = level.name;
        style.objectCount = static_cast<int>(level.objects.size());
        style.palette = effectivePalette(level);
        style.animation = animationHabits(level);

        std::unordered_map<int, ObjInfo> info;
        for (auto const& o : level.objects) {
            if (!info.contains(o.id)) info[o.id] = infoFn ? infoFn(o.id) : ObjInfo {};
        }

        // A piece left on its default colour uses its object's default channel (often 1004 Obj, which is black in some
        // levels and white in others): store that channel so palette import brings the creator's colour along.
        auto makePieceD = [&](LevelObject const& o, double u, double v, double baseRot) {
            auto p = makePiece(o, u, v, baseRot);
            auto const& in = info[o.id];
            if (!p.color && in.defColor > 0) p.color = in.defColor;
            if (!p.detail && in.defDetail > 0) p.detail = in.defDetail;
            return p;
        };

        // Blocks: whole blocks on the grid, everything else (slopes...) as shape anchors
        std::vector<Rect> solidRects;
        std::vector<ShapeAnchor> anchors;
        for (auto const& o : level.objects) {
            auto const& in = info[o.id];
            if (in.kind != Kind::Solid || o.noTouch) continue;
            double w = in.w * std::fabs(o.scaleX), h = in.h * std::fabs(o.scaleY);
            if (isStroke(in.slope, w, h)) continue; // an outline stroke: part of the structure, not a shape
            if (!isGridBlock(in.slope, w, h)) {
                ShapeAnchor a;
                a.shape = shapeKey(in.slope, w, h);
                a.x = o.x;
                a.y = o.y;
                a.rot = o.rotation;
                a.fx = o.flipX;
                a.fy = o.flipY;
                a.hw = w / 2;
                a.hh = h / 2;
                anchors.push_back(std::move(a));
                continue;
            }
            double r = norm360(o.rotation);
            if (std::fabs(r - 90) < 1 || std::fabs(r - 270) < 1) std::swap(w, h);
            solidRects.push_back({ o.x - w / 2, o.y - h / 2, o.x + w / 2, o.y + h / 2 });
        }
        CellSet solids = CellSet::fromRects(solidRects);
        std::erase_if(anchors, [&](ShapeAnchor const& a) { return detailOfBlocks(a, solids); });

        // Shape anchors by the cells they reach, to find the ones near a piece quickly
        std::unordered_map<int64_t, std::vector<int>> anchorCells;
        auto cellKey = [](int cx, int cy) { return (static_cast<int64_t>(cx) << 32) | static_cast<uint32_t>(cy); };
        for (int i = 0; i < static_cast<int>(anchors.size()); ++i) {
            auto const& a = anchors[i];
            double const r = std::hypot(a.hw, a.hh) + kShapeReach;
            for (int cx = cellOf(a.x - r); cx <= cellOf(a.x + r); ++cx) {
                for (int cy = cellOf(a.y - r); cy <= cellOf(a.y + r); ++cy) anchorCells[cellKey(cx, cy)].push_back(i);
            }
        }
        std::map<int, std::vector<MotifPiece>> shapePieces; // anchor index -> pieces in its frame

        // Fill pieces: centred on a block (or shape) and the same size as it. Counted, not kept in the motifs.
        auto fillKey = [](MotifPiece const& p) {
            char buf[96];
            std::snprintf(buf, sizeof buf, "%d:%d:%d:%d:%d:%d:%d", p.id, p.color, p.detail, p.zLayer,
                static_cast<int>(std::lround(norm360(p.rot) / 90)) % 4, p.fx ? 1 : 0, p.fy ? 1 : 0);
            return std::string(buf);
        };
        std::map<std::string, std::pair<int, MotifPiece>> blockFills;
        std::map<std::string, std::map<std::string, std::pair<int, MotifPiece>>> shapeFillCounts;
        auto sizeOf = [&](LevelObject const& o, double& w, double& h) {
            auto const& in = info[o.id];
            w = in.w * std::fabs(o.scaleX);
            h = in.h * std::fabs(o.scaleY);
        };

        // Every decoration piece goes to its nearest anchor: a block edge, an outer corner, a block it sits on,
        // or (away from blocks) a background patch.
        std::map<std::tuple<int, int, int>, std::vector<MotifPiece>> edgePieces;   // (cx, cy, side)
        std::map<std::tuple<int, int, int>, std::vector<MotifPiece>> cornerPieces; // (cx, cy, corner)
        std::map<std::pair<int, int>, std::vector<MotifPiece>> cellPieces;
        std::map<std::pair<int, int>, std::vector<MotifPiece>> patchPieces;
        std::map<int, int> roleIds[4], roleLayers[4], roleColors[4]; // edge, corner, on-block, background
        double bgMinX = 1e18, bgMaxX = -1e18;

        auto note = [&](int role, LevelObject const& o) {
            roleIds[role][o.id]++;
            roleLayers[role][o.zLayer]++;
            if (o.color) roleColors[role][o.color]++;
        };

        for (auto const& o : level.objects) {
            auto const k = info[o.id].kind;
            bool const asDeco = k == Kind::Deco || (o.noTouch && (k == Kind::Solid || k == Kind::Hazard));
            if (!asDeco) continue;
            int const cx = cellOf(o.x), cy = cellOf(o.y);
            double const dx = o.x - centerOf(cx), dy = o.y - centerOf(cy);

            // Next to (or on) a slope or other shape anchor: it belongs to that object, in its frame.
            if (!solids.has(cx, cy)) {
                auto it = anchorCells.find(cellKey(cx, cy));
                if (it != anchorCells.end()) {
                    int best = -1;
                    double bestOut = 1e9, blx = 0, bly = 0;
                    for (int i : it->second) {
                        auto const& a = anchors[i];
                        double lx, ly;
                        toLocal(a, o.x - a.x, o.y - a.y, lx, ly);
                        double const out = std::max(std::fabs(lx) - a.hw, std::fabs(ly) - a.hh);
                        if (out <= kShapeReach && out < bestOut) {
                            bestOut = out;
                            best = i;
                            blx = lx;
                            bly = ly;
                        }
                    }
                    if (best >= 0) {
                        auto const& a = anchors[best];
                        MotifPiece p = makePieceD(o, blx, bly, a.rot);
                        double rot = p.rot;
                        throughFlips(a, rot, p.fx, p.fy);
                        p.rot = round1(norm360(rot));
                        double w, h;
                        sizeOf(o, w, h);
                        double const r90 = std::fmod(norm360(p.rot), 90.0);
                        bool const turned = std::lround(norm360(p.rot) / 90) % 2 == 1;
                        if (turned) std::swap(w, h);
                        if (std::fabs(blx) <= 3 && std::fabs(bly) <= 3 && (r90 < 1 || r90 > 89) &&
                            std::fabs(w - 2 * a.hw) <= 4 && std::fabs(h - 2 * a.hh) <= 4) {
                            auto& e = shapeFillCounts[a.shape][fillKey(p)];
                            e.first++;
                            e.second = p;
                            e.second.u = e.second.v = 0;
                            continue;
                        }
                        shapePieces[best].push_back(p);
                        note(0, o);
                        continue;
                    }
                }
            }

            if (solids.has(cx, cy)) {
                {
                    double w, h;
                    sizeOf(o, w, h);
                    double const r = norm360(o.rotation);
                    double const r90 = std::fmod(r, 90.0);
                    if (std::fabs(dx) <= 3 && std::fabs(dy) <= 3 && (r90 < 1 || r90 > 89) && std::fabs(w - kGrid) <= 3 &&
                        std::fabs(h - kGrid) <= 3) {
                        auto p = makePieceD(o, 0, 0, 0);
                        auto& e = blockFills[fillKey(p)];
                        e.first++;
                        e.second = p;
                        continue;
                    }
                }
                // On a block: near an exposed edge it belongs to that edge, otherwise to the block itself.
                int best = -1;
                double bestV = -1e9;
                for (int s = 0; s < 4; ++s) {
                    auto const& f = kFrames[s];
                    if (solids.has(cx + static_cast<int>(f.nx), cy + static_cast<int>(f.ny))) continue;
                    double v = dx * f.nx + dy * f.ny - kHalf;
                    if (v >= -kEdgeBandIn && v > bestV) {
                        bestV = v;
                        best = s;
                    }
                }
                if (best >= 0) {
                    auto const& f = kFrames[best];
                    edgePieces[{ cx, cy, best }].push_back(makePieceD(o, dx * f.tx + dy * f.ty, bestV, f.base));
                    note(0, o);
                }
                else {
                    cellPieces[{ cx, cy }].push_back(makePieceD(o, dx, dy, 0));
                    note(2, o);
                }
                continue;
            }

            // In open space: the closest block edge (within reach) or outer corner, else background.
            double bestDist = 1e9;
            int kind = 0; // 1 edge, 2 corner
            std::tuple<int, int, int> key;
            MotifPiece piece;
            for (int s = 0; s < 4; ++s) {
                auto const& f = kFrames[s];
                // the block would be on the opposite side of this edge's normal
                for (int k = 1; k <= 2; ++k) {
                    int bx = cx - static_cast<int>(f.nx) * k, by = cy - static_cast<int>(f.ny) * k;
                    if (k == 2 && solids.has(cx - static_cast<int>(f.nx), cy - static_cast<int>(f.ny))) break;
                    if (!solids.has(bx, by)) continue;
                    double mx = centerOf(bx) + f.nx * kHalf, my = centerOf(by) + f.ny * kHalf;
                    double v = (o.x - mx) * f.nx + (o.y - my) * f.ny;
                    double u = (o.x - mx) * f.tx + (o.y - my) * f.ty;
                    if (v >= 0 && v <= kEdgeBandOut && std::fabs(u) <= kGrid && v < bestDist) {
                        bestDist = v;
                        kind = 1;
                        key = { bx, by, s };
                        piece = makePieceD(o, u, v, f.base);
                    }
                    break;
                }
            }
            for (int c = 0; c < 4; ++c) {
                int ddx = -kCornerDir[c][0], ddy = -kCornerDir[c][1]; // from the piece towards the block
                int bx = cx + ddx, by = cy + ddy;
                if (!solids.has(bx, by) || solids.has(bx + kCornerDir[c][0], by) || solids.has(bx, by + kCornerDir[c][1])) continue;
                double vx = centerOf(bx) + kCornerDir[c][0] * kHalf, vy = centerOf(by) + kCornerDir[c][1] * kHalf;
                double dist = std::hypot(o.x - vx, o.y - vy);
                if (dist <= kCornerReach && dist < bestDist) {
                    auto const& f = kFrames[c];
                    bestDist = dist;
                    kind = 2;
                    key = { bx, by, c };
                    piece = makePieceD(o, (o.x - vx) * f.tx + (o.y - vy) * f.ty, (o.x - vx) * f.nx + (o.y - vy) * f.ny, f.base);
                }
            }
            if (kind == 1) {
                edgePieces[key].push_back(piece);
                note(0, o);
            }
            else if (kind == 2) {
                cornerPieces[key].push_back(piece);
                note(1, o);
            }
            else {
                int px = static_cast<int>(std::floor(o.x / kPatch)), py = static_cast<int>(std::floor(o.y / kPatch));
                patchPieces[{ px, py }].push_back(makePieceD(o, o.x - (px * kPatch + kPatch / 2), o.y - (py * kPatch + kPatch / 2), 0));
                note(3, o);
                bgMinX = std::min(bgMinX, o.x);
                bgMaxX = std::max(bgMaxX, o.x);
            }
        }

        // Fill material: pieces the creator filled blocks with. Outside a block they're the creator's structure
        // continuing (fake blocks under a platform...), not detail, so edge/corner/shape motifs leave them out.
        std::set<int> fillIds;
        {
            std::map<int, int> byId;
            for (auto const& [k, e] : blockFills) byId[e.second.id] += e.first;
            for (auto const& [k, fills] : shapeFillCounts) {
                for (auto const& [k2, e] : fills) byId[e.second.id] += e.first;
            }
            for (auto const& [id, n] : byId) {
                if (n >= 3) fillIds.insert(id);
            }
        }
        auto dropOutsideFill = [&](std::vector<MotifPiece> pieces) {
            std::erase_if(pieces, [&](MotifPiece const& p) { return fillIds.contains(p.id) && p.v > 8; });
            return pieces;
        };

        // Motif banks
        MotifBank topBank, sideBank, bottomBank, cornerBank, cellBank;
        cellBank.maxSize = kMaxBlockPiece;
        int exposed[4] = { 0, 0, 0, 0 }, corners = 0;
        solids.forEach([&](int cx, int cy) {
            for (int s = 0; s < 4; ++s) {
                if (!solids.has(cx + static_cast<int>(kFrames[s].nx), cy + static_cast<int>(kFrames[s].ny))) exposed[s]++;
            }
            for (int c = 0; c < 4; ++c) {
                int ex = kCornerDir[c][0], ey = kCornerDir[c][1];
                if (!solids.has(cx + ex, cy) && !solids.has(cx, cy + ey) && !solids.has(cx + ex, cy + ey)) corners++;
            }
        });
        int decoratedEdges[4] = { 0, 0, 0, 0 };
        // Period: walk along the edge's row to the next decorated edge (only while the edge stays exposed).
        auto edgePeriod = [&](int cx, int cy, int s) {
            auto const& f = kFrames[s];
            int const tx = static_cast<int>(f.tx), ty = static_cast<int>(f.ty);
            int const nx = static_cast<int>(f.nx), ny = static_cast<int>(f.ny);
            for (int k = 1; k <= 12; ++k) {
                int x = cx + tx * k, y = cy + ty * k;
                if (!solids.has(x, y) || solids.has(x + nx, y + ny)) return 0;
                if (edgePieces.contains({ x, y, s })) return k;
            }
            return 0;
        };
        for (auto& [key, pieces] : edgePieces) {
            auto [cx, cy, s] = key;
            decoratedEdges[s]++;
            int period = edgePeriod(cx, cy, s);
            (s == 0 ? topBank : s == 2 ? bottomBank : sideBank).add(dropOutsideFill(pieces), info, period);
        }
        for (auto& [key, pieces] : cornerPieces) cornerBank.add(dropOutsideFill(pieces), info);
        for (auto& [key, pieces] : cellPieces) {
            int period = 0;
            for (int k = 1; k <= 12; ++k) {
                if (!solids.has(key.first + k, key.second)) break;
                if (cellPieces.contains({ key.first + k, key.second })) {
                    period = k;
                    break;
                }
            }
            cellBank.add(pieces, info, period);
        }

        auto finish = [](MotifBank const& bank, size_t keep, int seen, int decorated) {
            MotifSet s;
            s.motifs = bank.top(keep);
            s.anchorsSeen = seen;
            s.anchorsDecorated = std::min(decorated, seen);
            return s;
        };
        style.top = finish(topBank, kKeepEdgeMotifs, exposed[0], decoratedEdges[0]);
        style.side = finish(sideBank, kKeepEdgeMotifs, exposed[1] + exposed[3], decoratedEdges[1] + decoratedEdges[3]);
        style.bottom = finish(bottomBank, kKeepEdgeMotifs, exposed[2], decoratedEdges[2]);
        style.corner = finish(cornerBank, kKeepCornerMotifs, corners, static_cast<int>(cornerPieces.size()));
        style.interior = finish(cellBank, kKeepInteriorMotifs, static_cast<int>(solids.size()), static_cast<int>(cellPieces.size()));

        // Fills: the creator's most used one, if they used one at all
        {
            int bestN = 0;
            for (auto const& [k, e] : blockFills) {
                if (e.first > bestN) {
                    bestN = e.first;
                    style.blockFill = e.second;
                }
            }
            if (bestN < 3) style.blockFill = MotifPiece {};
            for (auto const& [shape, fills] : shapeFillCounts) {
                int n = 0;
                MotifPiece pick;
                for (auto const& [k, e] : fills) {
                    if (e.first > n) {
                        n = e.first;
                        pick = e.second;
                    }
                }
                if (n >= 2) style.shapeFills[shape] = pick;
            }
        }

        // Shapes: one bank per shape key
        {
            std::map<std::string, MotifBank> banks;
            std::map<std::string, int> seen, decorated;
            for (int i = 0; i < static_cast<int>(anchors.size()); ++i) {
                auto const& a = anchors[i];
                seen[a.shape]++;
                auto it = shapePieces.find(i);
                if (it == shapePieces.end()) continue;
                decorated[a.shape]++;
                auto& bank = banks[a.shape];
                bank.maxSize = std::max(kMaxEdgePiece, 1.5 * 2 * std::max(a.hw, a.hh));
                auto pieces = it->second;
                std::erase_if(pieces, [&](MotifPiece const& p) {
                    return fillIds.contains(p.id) && (std::fabs(p.u) > a.hw + 4 || std::fabs(p.v) > a.hh + 4);
                });
                bank.add(std::move(pieces), info);
            }
            for (auto& [key, bank] : banks) style.shapes[key] = finish(bank, kKeepEdgeMotifs, seen[key], decorated[key]);
        }

        // Background: a spread-out sample of real patches, and how much of the open space has any.
        {
            int seen = 0, decorated = 0;
            if (bgMaxX >= bgMinX) {
                int px0 = static_cast<int>(std::floor(bgMinX / kPatch)), px1 = static_cast<int>(std::floor(bgMaxX / kPatch));
                for (int px = px0; px <= px1; ++px) {
                    for (int py = 0; py < 12; ++py) { // y 0..1080: the part of the level you play through
                        bool hasSolid = false;
                        for (int i = 0; i < 3 && !hasSolid; ++i) {
                            for (int j = 0; j < 3 && !hasSolid; ++j) hasSolid = solids.has(px * 3 + i, py * 3 + j);
                        }
                        if (hasSolid) continue;
                        ++seen;
                        if (patchPieces.contains({ px, py })) ++decorated;
                    }
                }
            }
            std::vector<std::vector<MotifPiece>*> all;
            for (auto& [key, pieces] : patchPieces) {
                if (key.second >= -1 && key.second < 14) all.push_back(&pieces);
            }
            MotifSet bg;
            size_t const n = all.size();
            size_t const take = std::min(n, kKeepPatches);
            for (size_t i = 0; i < take; ++i) {
                auto& pieces = *all[i * n / take];
                Motif m;
                m.pieces = pieces;
                cleanPieces(m.pieces, info, kMaxPatchPiece);
                if (m.pieces.empty()) continue;
                if (m.pieces.size() > kMaxPiecesPerMotif) m.pieces.resize(kMaxPiecesPerMotif);
                bg.motifs.push_back(std::move(m));
            }
            bg.anchorsSeen = seen;
            bg.anchorsDecorated = std::min(decorated, seen);
            style.background = std::move(bg);
        }

        // What each role uses
        static char const* roles[4] = { "edges", "corners", "on_blocks", "background" };
        auto usage = matjson::Value::object();
        for (int r = 0; r < 4; ++r) {
            auto role = matjson::Value::object();
            role["ids"] = topCounts<int>(roleIds[r], 15, [](int id) { return matjson::Value(id); });
            role["layers"] = topCounts<int>(roleLayers[r], 6, [](int z) { return matjson::Value(zLayerName(z)); });
            role["colors"] = topCounts<int>(roleColors[r], 8, [](int c) { return matjson::Value(c); });
            usage[roles[r]] = role;
        }
        style.usage = usage;
        return style;
    }

    // ------------------------------------------------------------------ JSON

    matjson::Value styleToJson(Style const& s) {
        auto o = matjson::Value::object();
        o["format"] = 1;
        o["name"] = s.name;
        auto tags = matjson::Value::array();
        for (auto const& t : s.tags) tags.push(t);
        o["tags"] = tags;
        if (!s.description.empty()) o["description"] = s.description;
        o["source_level"] = s.sourceLevel;
        if (!s.sourceFile.empty()) o["source_file"] = s.sourceFile;
        o["objects"] = s.objectCount;
        auto pal = matjson::Value::array();
        for (auto const& c : s.palette) {
            auto e = matjson::Value::array();
            e.push(c.channel);
            e.push(hexColor(c.r, c.g, c.b));
            e.push(c.blending ? 1 : 0);
            e.push(round1(c.opacity * 100) / 100);
            e.push(c.copyOf);
            e.push(c.playerColor);
            pal.push(e);
        }
        o["palette"] = pal;
        auto motifs = matjson::Value::object();
        motifs["top"] = setJson(s.top);
        motifs["side"] = setJson(s.side);
        motifs["bottom"] = setJson(s.bottom);
        motifs["corner"] = setJson(s.corner);
        motifs["on_blocks"] = setJson(s.interior);
        motifs["background"] = setJson(s.background);
        auto shapes = matjson::Value::object();
        for (auto const& [key, set] : s.shapes) shapes[key] = setJson(set);
        motifs["shapes"] = shapes;
        o["motifs"] = motifs;
        if (s.blockFill.id) o["block_fill"] = pieceJson(s.blockFill);
        auto fills = matjson::Value::object();
        for (auto const& [key, p] : s.shapeFills) fills[key] = pieceJson(p);
        o["shape_fills"] = fills;
        o["usage"] = s.usage;
        o["animation"] = s.animation;
        return o;
    }

    bool styleFromJson(matjson::Value const& o, Style& s) {
        if (!o.isObject() || o["format"].asInt().unwrapOr(0) != 1) return false;
        s.name = o["name"].asString().unwrapOr("");
        s.tags.clear();
        if (o["tags"].isArray()) {
            for (auto const& t : o["tags"]) s.tags.push_back(t.asString().unwrapOr(""));
        }
        s.sourceLevel = o["source_level"].asString().unwrapOr("");
        s.description = o["description"].asString().unwrapOr("");
        s.sourceFile = o["source_file"].asString().unwrapOr("");
        s.objectCount = static_cast<int>(o["objects"].asInt().unwrapOr(0));
        s.palette.clear();
        if (o["palette"].isArray()) {
            for (auto const& e : o["palette"]) {
                if (!e.isArray() || e.size() < 6) continue;
                ColorChannel c;
                c.channel = static_cast<int>(e[0].asInt().unwrapOr(0));
                auto hex = e[1].asString().unwrapOr("#FFFFFF");
                unsigned long v = std::strtoul(hex.c_str() + (hex.starts_with("#") ? 1 : 0), nullptr, 16);
                c.r = (v >> 16) & 255;
                c.g = (v >> 8) & 255;
                c.b = v & 255;
                c.blending = e[2].asInt().unwrapOr(0) != 0;
                c.opacity = e[3].asDouble().unwrapOr(1);
                c.copyOf = static_cast<int>(e[4].asInt().unwrapOr(0));
                c.playerColor = static_cast<int>(e[5].asInt().unwrapOr(0));
                s.palette.push_back(c);
            }
        }
        auto const& m = o["motifs"];
        setFrom(m["top"], s.top);
        setFrom(m["side"], s.side);
        setFrom(m["bottom"], s.bottom);
        setFrom(m["corner"], s.corner);
        setFrom(m["on_blocks"], s.interior);
        setFrom(m["background"], s.background);
        s.blockFill = MotifPiece {};
        if (o.contains("block_fill")) pieceFrom(o["block_fill"], s.blockFill);
        s.shapeFills.clear();
        if (o["shape_fills"].isObject()) {
            for (auto const& field : o["shape_fills"]) {
                auto key = field.getKey();
                MotifPiece p;
                if (key && pieceFrom(field, p)) s.shapeFills[*key] = p;
            }
        }
        s.shapes.clear();
        if (m["shapes"].isObject()) {
            for (auto const& field : m["shapes"]) {
                auto key = field.getKey();
                if (!key) continue;
                MotifSet set;
                setFrom(field, set);
                if (!set.motifs.empty()) s.shapes[*key] = std::move(set);
            }
        }
        s.usage = o["usage"];
        s.animation = o["animation"];
        return !s.name.empty();
    }

    matjson::Value styleSummary(Style const& s, std::function<std::string(int)> const& spriteName, int examples) {
        auto o = matjson::Value::object();
        o["name"] = s.name;
        auto tags = matjson::Value::array();
        for (auto const& t : s.tags) tags.push(t);
        o["tags"] = tags;
        if (!s.description.empty()) o["description"] = s.description;
        o["source_level"] = s.sourceLevel;
        if (!s.sourceFile.empty()) o["source_file"] = s.sourceFile;

        // Palette: the channels the decoration actually uses, most used first.
        std::map<int, int> used;
        for (auto const* set : { &s.top, &s.side, &s.bottom, &s.corner, &s.interior, &s.background }) {
            for (auto const& m : set->motifs) {
                for (auto const& p : m.pieces) {
                    if (p.color) used[p.color] += m.count;
                    if (p.detail) used[p.detail] += m.count;
                }
            }
        }
        std::vector<std::pair<int, int>> order(used.begin(), used.end());
        std::stable_sort(order.begin(), order.end(), [](auto const& a, auto const& b) { return a.second > b.second; });
        auto pal = matjson::Value::array();
        for (size_t i = 0; i < order.size() && i < 16; ++i) {
            for (auto const& c : s.palette) {
                if (c.channel != order[i].first) continue;
                auto e = matjson::Value::object();
                e["channel"] = c.channel;
                e["color"] = hexColor(c.r, c.g, c.b);
                if (c.blending) e["blending"] = true;
                if (c.opacity < 0.999) e["opacity"] = c.opacity;
                pal.push(e);
                break;
            }
        }
        o["palette"] = pal;

        auto rates = matjson::Value::object();
        auto rate = [](MotifSet const& m) { return std::round(m.rate() * 100) / 100; };
        rates["top_edges"] = rate(s.top);
        rates["side_edges"] = rate(s.side);
        rates["bottom_edges"] = rate(s.bottom);
        rates["outer_corners"] = rate(s.corner);
        rates["on_blocks"] = rate(s.interior);
        rates["background_patches"] = rate(s.background);
        for (auto const& [key, set] : s.shapes) rates[key] = rate(set);
        o["how_much_is_decorated"] = rates;
        auto fillJson = [&](MotifPiece const& p) {
            auto f = matjson::Value::object();
            f["id"] = p.id;
            f["sprite"] = spriteName ? spriteName(p.id) : std::string();
            if (p.color) f["color"] = p.color;
            if (p.zLayer) f["z_layer"] = zLayerName(p.zLayer);
            return f;
        };
        auto fills = matjson::Value::object();
        if (s.blockFill.id) fills["blocks"] = fillJson(s.blockFill);
        for (auto const& [key, p] : s.shapeFills) fills[key] = fillJson(p);
        o["fills"] = fills;

        // Usage with sprite names
        auto usage = matjson::Value::object();
        for (char const* role : { "edges", "corners", "on_blocks", "background" }) {
            auto const& u = s.usage[role];
            auto r = matjson::Value::object();
            auto ids = matjson::Value::array();
            if (u["ids"].isArray()) {
                for (auto const& e : u["ids"]) {
                    int id = static_cast<int>(e[0].asInt().unwrapOr(0));
                    auto item = matjson::Value::object();
                    item["id"] = id;
                    item["sprite"] = spriteName ? spriteName(id) : std::string();
                    item["uses"] = e[1];
                    ids.push(item);
                }
            }
            r["pieces"] = ids;
            r["layers"] = u["layers"];
            usage[role] = r;
        }
        o["pieces_by_role"] = usage;
        o["animation"] = s.animation;

        auto ex = matjson::Value::object();
        auto exampleOf = [&](MotifSet const& set) {
            auto arr = matjson::Value::array();
            for (size_t i = 0; i < set.motifs.size() && i < static_cast<size_t>(examples); ++i) {
                auto m = matjson::Value::object();
                m["seen"] = set.motifs[i].count;
                auto pieces = matjson::Value::array();
                for (auto const& p : set.motifs[i].pieces) {
                    auto pj = matjson::Value::object();
                    pj["id"] = p.id;
                    pj["sprite"] = spriteName ? spriteName(p.id) : std::string();
                    pj["u"] = p.u;
                    pj["v"] = p.v;
                    if (p.rot != 0) pj["rotation"] = p.rot;
                    if (p.sx != 1 || p.sy != 1) {
                        pj["scale_x"] = p.sx;
                        pj["scale_y"] = p.sy;
                    }
                    if (p.color) pj["color"] = p.color;
                    if (p.zLayer) pj["z_layer"] = zLayerName(p.zLayer);
                    pieces.push(pj);
                }
                m["pieces"] = pieces;
                arr.push(m);
            }
            return arr;
        };
        ex["note"] = "u runs along the edge, v points away from the block (0 = on the edge); rotation is relative to the edge (top edge = 0).";
        ex["top_edges"] = exampleOf(s.top);
        ex["side_edges"] = exampleOf(s.side);
        ex["corners"] = exampleOf(s.corner);
        for (auto const& [key, set] : s.shapes) ex[key] = exampleOf(set);
        ex["shapes_note"] = "Slope/shape motifs: u, v are in the object's own frame (its rotation and flips undone), centred on it.";
        o["example_motifs"] = ex;
        return o;
    }

    // ------------------------------------------------------------------ decorating

    namespace {
        struct Picked {
            Motif const* motif = nullptr;
            int style = 0;
            Motif const* operator->() const { return motif; }
            Motif const& operator*() const { return *motif; }
            explicit operator bool() const { return motif != nullptr; }
        };

        struct Pool {
            struct Item {
                Motif const* motif;
                double weight;
                int style;
            };
            std::vector<Item> items;
            double rate = 0;
            double total = 0;
            Picked pick(std::mt19937& rng) const {
                if (items.empty() || total <= 0) return {};
                double r = std::uniform_real_distribution<double>(0, total)(rng);
                for (auto const& it : items) {
                    if ((r -= it.weight) <= 0) return { it.motif, it.style };
                }
                return { items.back().motif, items.back().style };
            }
        };

        // Mix the same part of several styles, each style weighing the same.
        Pool poolOf(std::vector<Style const*> const& styles, MotifSet Style::*part, bool byCount) {
            Pool pool;
            int contributing = 0;
            for (int index = 0; index < static_cast<int>(styles.size()); ++index) {
                auto const& set = styles[index]->*part;
                if (set.motifs.empty()) continue;
                ++contributing;
                pool.rate += set.rate();
                double sum = 0;
                for (auto const& m : set.motifs) sum += byCount ? m.count : 1;
                for (auto const& m : set.motifs) {
                    double w = (byCount ? m.count : 1) / sum;
                    pool.items.push_back({ &m, w, index });
                    pool.total += w;
                }
            }
            if (contributing) pool.rate /= contributing;
            return pool;
        }
    }

    ApplyResult applyStyles(std::vector<Style const*> const& styles, CellSet const& solids, std::vector<ShapeAnchor> const& anchors,
        ApplyOptions const& o) {
        ApplyResult res;
        std::mt19937 rng(o.seed);
        std::uniform_real_distribution<double> unit(0, 1);
        double const density = std::clamp(o.density, 0.0, 3.0);
        // Cells a slope sits on: a block edge against a slope gets no edge GLOW (it would cut the slope off from the
        // blocks); the block keeps its other deco there.
        CellSet slopeCells;
        for (auto const& a : anchors) {
            if (a.shape.rfind("slope", 0) != 0) continue;
            for (double dx = -a.hw + 5; dx <= a.hw - 5 + 0.01; dx += 10)
                for (double dy = -a.hh + 5; dy <= a.hh - 5 + 0.01; dy += 10)
                    slopeCells.add(static_cast<int>(std::floor((a.x + dx) / 30.0)), static_cast<int>(std::floor((a.y + dy) / 30.0)));
        }

        // Consistent: each part gets one motif for the whole target (every top edge alike, each slope shape alike,
        // mirrored slopes mirrored), and is decorated everywhere or not at all, the way a creator treats a
        // structure. Otherwise every anchor rolls its own motif and its own chance to stay bare.
        std::map<std::string, Picked> chosen;
        std::map<std::string, bool> partOn;
        auto choose = [&](std::string const& part, Pool const& pool) -> Picked {
            if (!o.consistent) {
                if (unit(rng) >= std::min(1.0, pool.rate * density)) return {};
                return pool.pick(rng);
            }
            auto on = partOn.find(part);
            // slopes always get their pieces when the reference wants their glow inside (it comes with them)
            bool const forceSlope = !o.glowInside.empty() && part.rfind("slope", 0) == 0;
            if (on == partOn.end()) on = partOn.emplace(part, forceSlope || pool.rate * density >= 0.2).first;
            if (!on->second) return {};
            auto it = chosen.find(part);
            if (it == chosen.end()) it = chosen.emplace(part, pool.pick(rng)).first;
            return it->second;
        };

        // Layered: the motifs' glow is left out here; the glow layer at the end puts one glow per part.
        bool const glowLayer = o.layered && static_cast<bool>(o.pieceKind);
        // A big spike (as tall as the spike motif's own) gets the full motif; smaller ones only its centred glow.
        auto bigSpike = [&](int id, double scaleY) {
            if (!o.spriteHeight || o.spikeSeenId <= 0) return true;
            double const ref = o.spriteHeight(o.spikeSeenId) * std::fabs(o.spikeSelfSy);
            return o.spriteHeight(id) * std::fabs(scaleY) >= 0.8 * ref;
        };
        // A shape walled in by blocks on all four sides is a feature (an eye).
        auto isFeature = [&](ShapeAnchor const& a) {
            bool const turned = std::fmod(std::fabs(a.rot), 180.0) > 45 && std::fmod(std::fabs(a.rot), 180.0) < 135;
            double const hw = turned ? a.hh : a.hw, hh = turned ? a.hw : a.hh;
            return solids.has(cellOf(a.x - hw - kHalf), cellOf(a.y)) && solids.has(cellOf(a.x + hw + kHalf), cellOf(a.y)) &&
                solids.has(cellOf(a.x), cellOf(a.y - hh - kHalf)) && solids.has(cellOf(a.x), cellOf(a.y + hh + kHalf));
        };
        auto isGlow = [&](int id) { return glowLayer && o.pieceKind(id) == 2; };
        int stampRole = 1; // 1 detail, 2 background (set before the background pass)
        auto stamp = [&](Picked const& picked, double ax, double ay, Frame const& f) {
            for (auto const& p : picked.motif->pieces) {
                if (isGlow(p.id)) continue;
                if (res.specs.size() >= o.limit) {
                    res.truncated = true;
                    return;
                }
                PlaceSpec spec;
                spec.id = p.id;
                spec.x = ax + p.u * f.tx + p.v * f.nx;
                spec.y = ay + p.u * f.ty + p.v * f.ny;
                spec.rotation = norm360(f.base + p.rot);
                spec.scaleX = p.sx;
                spec.scaleY = p.sy;
                spec.flipX = p.fx;
                spec.flipY = p.fy;
                spec.color = p.color;
                spec.detailColor = p.detail;
                spec.zLayer = p.zLayer;
                spec.zOrder = p.zOrder;
                spec.hasZOrder = p.hasZOrder;
                spec.noTouch = p.noTouch;
                if (p.color) res.channels.insert(p.color);
                if (p.detail) res.channels.insert(p.detail);
                res.specs.push_back(std::move(spec));
                res.styleOf.push_back(picked.style);
                res.roleOf.push_back(static_cast<uint8_t>(stampRole));
            }
        };

        // Cells in a stable order
        std::vector<std::pair<int, int>> cells;
        solids.forEach([&](int cx, int cy) { cells.push_back({ cx, cy }); });
        std::sort(cells.begin(), cells.end());

        // Layer 1: fill every block and slope with one fill piece (the first style that has one), so the structure
        // reads as one solid mass; the details go on top of it.
        if (o.fill) {
            auto put = [&](MotifPiece const& p, double x, double y, double rot, bool fx, bool fy, int style) {
                if (res.specs.size() >= o.limit) {
                    res.truncated = true;
                    return;
                }
                PlaceSpec spec;
                spec.id = p.id;
                spec.x = x;
                spec.y = y;
                spec.rotation = norm360(rot);
                spec.scaleX = p.sx;
                spec.scaleY = p.sy;
                spec.flipX = fx;
                spec.flipY = fy;
                spec.color = p.color;
                spec.detailColor = p.detail;
                spec.zLayer = p.zLayer;
                spec.zOrder = p.zOrder;
                spec.hasZOrder = p.hasZOrder;
                spec.noTouch = p.noTouch;
                if (p.color) res.channels.insert(p.color);
                if (p.detail) res.channels.insert(p.detail);
                res.specs.push_back(std::move(spec));
                res.styleOf.push_back(style);
                res.roleOf.push_back(0);
            };
            int blockStyle = -1;
            for (int i = 0; i < static_cast<int>(styles.size()) && blockStyle < 0; ++i) {
                if (styles[i]->blockFill.id) blockStyle = i;
            }
            // The player's own fill wins; its colour / layer default to the style's fill's.
            auto withStyle = [](MotifPiece p, MotifPiece const* styleFill) {
                if (styleFill) {
                    if (!p.color) p.color = styleFill->color;
                    if (!p.detail) p.detail = styleFill->detail;
                    if (!p.zLayer) p.zLayer = styleFill->zLayer;
                    if (!p.hasZOrder && styleFill->hasZOrder) {
                        p.zOrder = styleFill->zOrder;
                        p.hasZOrder = true;
                    }
                }
                return p;
            };
            std::optional<MotifPiece> blockFill;
            if (auto u = o.userFills.find("blocks"); u != o.userFills.end()) {
                blockFill = withStyle(u->second, blockStyle >= 0 ? &styles[blockStyle]->blockFill : nullptr);
                if (blockStyle < 0) blockStyle = 0;
            }
            else if (blockStyle >= 0) blockFill = styles[blockStyle]->blockFill;
            if (blockFill) {
                auto const& p = *blockFill;
                for (auto const& [cx, cy] : cells) {
                    put(p, centerOf(cx), centerOf(cy), p.rot, p.fx, p.fy, blockStyle);
                    res.blocksFilled++;
                    // Body bevel: the fill again, inset from the body's outline (not each cell's), light then dark, so
                    // the whole body reads as one carved panel. Each cell's piece is shrunk only on sides where the
                    // body ends (no block next to it), so neighbouring pieces meet and the inset follows the outline,
                    // around the eyes too.
                    if (glowLayer) {
                        bool const openL = !solids.has(cx - 1, cy), openR = !solids.has(cx + 1, cy);
                        bool const openD = !solids.has(cx, cy - 1), openU = !solids.has(cx, cy + 1);
                        for (size_t k = 0; k < o.insetDepths.size(); ++k) {
                            double const d = o.insetDepths[k];
                            double const x0 = cx * kGrid + (openL ? d : 0), x1 = cx * kGrid + kGrid - (openR ? d : 0);
                            double const y0 = cy * kGrid + (openD ? d : 0), y1 = cy * kGrid + kGrid - (openU ? d : 0);
                            if (x1 - x0 < 1 || y1 - y0 < 1) continue;
                            MotifPiece q = p;
                            q.sx = p.sx * (x1 - x0) / kGrid;
                            q.sy = p.sy * (y1 - y0) / kGrid;
                            size_t const before = res.specs.size();
                            put(q, (x0 + x1) / 2, (y0 + y1) / 2, p.rot, p.fx, p.fy, blockStyle);
                            if (res.specs.size() == before) break;
                            res.roleOf.back() = static_cast<uint8_t>(k % 2 == 0 ? 4 : 5);
                            res.ringsPlaced++;
                        }
                    }
                }
            }
            for (auto const& a : anchors) {
                if (detailOfBlocks(a, solids)) continue;
                int fs = -1;
                for (int i = 0; i < static_cast<int>(styles.size()) && fs < 0; ++i) {
                    if (styles[i]->shapeFills.contains(a.shape)) fs = i;
                }
                auto user = o.userFills.find(a.shape);
                if (fs < 0 && user == o.userFills.end()) {
                    res.shapesWithoutFill.insert(a.shape);
                    continue;
                }
                // The player's slope fill takes the blocks' fill colour (one solid mass), not the style's slope colour.
                bool const userFill = user != o.userFills.end();
                bool const blockColour = userFill && !user->second.color && blockFill && blockStyle >= 0;
                MotifPiece const p = userFill
                    ? withStyle(user->second, blockColour ? &*blockFill : fs >= 0 ? &styles[fs]->shapeFills.at(a.shape) : nullptr)
                    : styles[fs]->shapeFills.at(a.shape);
                if (blockColour) fs = blockStyle;
                if (fs < 0) fs = 0;
                double x, y;
                toWorld(a, p.u, p.v, x, y);
                double rot = p.rot;
                bool fx = p.fx, fy = p.fy;
                throughFlips(a, rot, fx, fy);
                put(p, x, y, a.rot + rot, fx, fy, fs);
                res.shapesFilled++;
                // A shape walled in by blocks on all four sides is a feature (an eye): it's filled in the bright colour.
                if (glowLayer && isFeature(a)) {
                    res.roleOf.back() = 8;
                    res.features++;
                    // The eye's outline: a no-touch copy of the player's own eye object, coloured to stand out.
                    if (a.id > 0 && res.specs.size() < o.limit) {
                        PlaceSpec c;
                        c.id = a.id;
                        c.x = a.x;
                        c.y = a.y;
                        c.rotation = a.rot;
                        c.flipX = a.fx;
                        c.flipY = a.fy;
                        c.scaleX = a.sx;
                        c.scaleY = a.sy;
                        c.noTouch = true;
                        res.specs.push_back(c);
                        res.styleOf.push_back(fs);
                        res.roleOf.push_back(10);
                    }
                }
            }
        }

        if (o.edges) {
            Pool pools[4] = { poolOf(styles, &Style::top, true), poolOf(styles, &Style::side, true),
                              poolOf(styles, &Style::bottom, true), poolOf(styles, &Style::side, true) };
            for (int s = 0; s < 4; ++s) {
                auto const& f = kFrames[s];
                int const nx = static_cast<int>(f.nx), ny = static_cast<int>(f.ny);
                int const tx = static_cast<int>(f.tx), ty = static_cast<int>(f.ty);
                auto exposed = [&](int cx, int cy) { return solids.has(cx, cy) && !solids.has(cx + nx, cy + ny); };
                // Runs of exposed edges along the side; one motif per run, like a person decorating a ledge.
                for (auto const& [cx, cy] : cells) {
                    if (!exposed(cx, cy) || exposed(cx - tx, cy - ty)) continue;
                    std::vector<std::pair<int, int>> run;
                    for (int x = cx, y = cy; exposed(x, y); x += tx, y += ty) run.push_back({ x, y });
                    auto m = choose(s == 0 ? "top" : s == 2 ? "bottom" : "side", pools[s]);
                    if (!m) continue;
                    for (size_t i = 0; i < run.size(); i += static_cast<size_t>(m->span)) {
                        auto [ex, ey] = run[i];
                        stamp(m, centerOf(ex) + nx * kHalf, centerOf(ey) + ny * kHalf, f);
                        res.edgesDecorated++;
                    }
                }
            }
        }

        if (o.corners) {
            Pool pool = poolOf(styles, &Style::corner, true);
            for (auto const& [cx, cy] : cells) {
                for (int c = 0; c < 4; ++c) {
                    int ex = kCornerDir[c][0], ey = kCornerDir[c][1];
                    if (solids.has(cx + ex, cy) || solids.has(cx, cy + ey) || solids.has(cx + ex, cy + ey)) continue;
                    auto m = choose("corner", pool);
                    if (!m) continue;
                    stamp(m, centerOf(cx) + ex * kHalf, centerOf(cy) + ey * kHalf, kFrames[c]);
                    res.cornersDecorated++;
                }
            }
        }

        if (o.interior) {
            Pool pool = poolOf(styles, &Style::interior, true);
            CellSet covered;
            for (auto const& [cx, cy] : cells) {
                if (covered.has(cx, cy)) continue;
                auto m = choose("on_blocks", pool);
                if (!m) continue;
                stamp(m, centerOf(cx), centerOf(cy), kFrames[0]);
                for (int i = 0; i < m->span; ++i) covered.add(cx + i, cy);
                res.cellsDecorated++;
            }
        }

        if (o.shapes) {
            std::map<std::string, Pool> pools;
            for (auto const& a : anchors) {
                if (detailOfBlocks(a, solids)) continue;
                auto it = pools.find(a.shape);
                if (it == pools.end()) {
                    Pool pool;
                    int contributing = 0;
                    for (int index = 0; index < static_cast<int>(styles.size()); ++index) {
                        auto found = styles[index]->shapes.find(a.shape);
                        if (found == styles[index]->shapes.end() || found->second.motifs.empty()) continue;
                        auto const& set = found->second;
                        ++contributing;
                        pool.rate += set.rate();
                        double sum = 0;
                        for (auto const& m : set.motifs) sum += m.count;
                        for (auto const& m : set.motifs) {
                            pool.items.push_back({ &m, m.count / sum, index });
                            pool.total += m.count / sum;
                        }
                    }
                    if (contributing) pool.rate /= contributing;
                    it = pools.emplace(a.shape, std::move(pool)).first;
                }
                auto const& pool = it->second;
                if (pool.items.empty()) {
                    res.shapesWithoutMotifs.insert(a.shape);
                    continue;
                }
                auto m = choose("shape " + a.shape, pool);
                if (!m) continue;
                for (auto const& p : m->pieces) {
                    if (isGlow(p.id)) continue;
                    if (res.specs.size() >= o.limit) {
                        res.truncated = true;
                        break;
                    }
                    PlaceSpec spec;
                    spec.id = p.id;
                    toWorld(a, p.u, p.v, spec.x, spec.y);
                    double rot = p.rot;
                    spec.flipX = p.fx;
                    spec.flipY = p.fy;
                    throughFlips(a, rot, spec.flipX, spec.flipY);
                    spec.rotation = norm360(a.rot + rot);
                    spec.scaleX = p.sx;
                    spec.scaleY = p.sy;
                    spec.color = p.color;
                    spec.detailColor = p.detail;
                    spec.zLayer = p.zLayer;
                    spec.zOrder = p.zOrder;
                    spec.hasZOrder = p.hasZOrder;
                    spec.noTouch = p.noTouch;
                    if (p.color) res.channels.insert(p.color);
                    if (p.detail) res.channels.insert(p.detail);
                    res.specs.push_back(std::move(spec));
                    res.styleOf.push_back(m.style);
                    res.roleOf.push_back(1);
                }
                res.shapesDecorated++;
            }
        }

        // Layered deco keeps to the structure: no background patches (only glow may go past its edges).
        if (o.background && o.area.valid() && !glowLayer) {
            stampRole = 2;
            Pool pool = poolOf(styles, &Style::background, false);
            int px0 = static_cast<int>(std::floor(o.area.minX / kPatch)), px1 = static_cast<int>(std::floor((o.area.maxX - 0.01) / kPatch));
            int py0 = static_cast<int>(std::floor(o.area.minY / kPatch)), py1 = static_cast<int>(std::floor((o.area.maxY - 0.01) / kPatch));
            if ((px1 - px0 + 1) * static_cast<long long>(py1 - py0 + 1) <= 20000) {
                for (int py = py0; py <= py1; ++py) {
                    for (int px = px0; px <= px1; ++px) {
                        bool hasSolid = false;
                        for (int i = 0; i < 3 && !hasSolid; ++i) {
                            for (int j = 0; j < 3 && !hasSolid; ++j) hasSolid = solids.has(px * 3 + i, py * 3 + j);
                        }
                        if (hasSolid) continue;
                        if (unit(rng) >= std::min(1.0, pool.rate * density)) continue;
                        auto m = pool.pick(rng);
                        if (!m) continue;
                        stamp(m, px * kPatch + kPatch / 2, py * kPatch + kPatch / 2, kFrames[0]);
                        res.patchesDecorated++;
                    }
                }
            }
        }
        // Strokes inside an eye (its corner pieces): copied with the eye's outline.
        if (glowLayer) {
            for (auto const& st : o.strokes) {
                for (auto const& a : anchors) {
                    if (!isFeature(a) || std::fabs(st.x - a.x) > kHalf + 1 || std::fabs(st.y - a.y) > kHalf + 1) continue;
                    if (res.specs.size() >= o.limit) break;
                    PlaceSpec c = st;
                    c.noTouch = true;
                    c.color = c.detailColor = 0;
                    res.specs.push_back(c);
                    res.styleOf.push_back(0);
                    res.roleOf.push_back(10);
                    break;
                }
            }
        }
        // Details inside the body from a reference, laid into this body's box (the mirror pass mirrors them).
        // Only on bodies of 3+ blocks: squeezed into one or two blocks a reference's inside details read as clutter.
        // A monster (a body with eyes) gets none of a reference's copied inside pieces: they read as clutter around the eyes.
        bool const monster = o.monster >= 0 ? o.monster == 1
            : std::any_of(anchors.begin(), anchors.end(), [&](ShapeAnchor const& a) { return !detailOfBlocks(a, solids) && isFeature(a); });
        if (glowLayer && !o.inside.empty() && cells.size() >= 3 && !monster) {
            double x0 = 1e18, x1 = -1e18, y0 = 1e18, y1 = -1e18;
            for (auto const& [cx, cy] : cells) {
                x0 = std::min(x0, cx * kGrid);
                x1 = std::max(x1, cx * kGrid + kGrid);
                y0 = std::min(y0, cy * kGrid);
                y1 = std::max(y1, cy * kGrid + kGrid);
            }
            double const mx = (x0 + x1) / 2, my = (y0 + y1) / 2, hw = (x1 - x0) / 2, hh = (y1 - y0) / 2;
            for (auto const& d : o.inside) {
                if (res.specs.size() >= o.limit) break;
                PlaceSpec c;
                c.id = d.piece.id;
                c.x = mx + d.nx * hw;
                c.y = my + d.ny * hh;
                c.rotation = norm360(d.piece.rot);
                c.scaleX = d.piece.sx * hw;
                c.scaleY = d.piece.sy * hw;
                c.flipX = d.piece.fx;
                c.flipY = d.piece.fy;
                c.noTouch = true; // decoration only: a reference's pit or spike piece must never collide or kill
                // keep it inside the body: its reach (half its longest side) must stay within the body's box and on a
                // block (a long line poking out past the walls is left out); glows may spill
                if (!d.glow) {
                    double const ext = 0.5 * std::max((o.spriteLength ? o.spriteLength(c.id) : 30.0) * std::fabs(c.scaleX),
                                                      (o.spriteHeight ? o.spriteHeight(c.id) : 30.0) * std::fabs(c.scaleY));
                    if (std::fabs(c.x - mx) + ext > hw + 1 || std::fabs(c.y - my) + ext > hh + 1) continue;
                    if (!solids.has(cellOf(c.x), cellOf(c.y))) continue;
                }
                res.specs.push_back(c);
                res.styleOf.push_back(0);
                res.roleOf.push_back(d.glow ? 3 : 11); // a glow inside the body is glow (top layer, glow colour)
            }
        }

        // Ornament templates: the creator's own pieces, scaled to fit their spot, keeping their layers and z order.
        if (glowLayer && !o.ornaments.empty() && !cells.empty()) {
            double x0 = 1e18, x1 = -1e18, y0 = 1e18, y1 = -1e18;
            for (auto const& [cx, cy] : cells) {
                x0 = std::min(x0, cx * kGrid);
                x1 = std::max(x1, cx * kGrid + kGrid);
                y0 = std::min(y0, cy * kGrid);
                y1 = std::max(y1, cy * kGrid + kGrid);
            }
            double const W = x1 - x0, H = y1 - y0, mx = (x0 + x1) / 2, my = (y0 + y1) / 2;
            double const pad = std::max(2.0, 0.06 * std::min(W, H));
            // The creator's fill sat on the default layer, over B2/B1 pieces; ours is on B1 (z 0-2), so anything a
            // template put behind the body (B5..B1, default) goes on B1 above our fill, in its original order.
            int lB1 = 0, lB2 = 0, lB3 = 0, lB4 = 0, lB5 = 0, lDef = 0;
            zLayerFromName("B1", lB1);
            zLayerFromName("B2", lB2);
            zLayerFromName("B3", lB3);
            zLayerFromName("B4", lB4);
            zLayerFromName("B5", lB5);
            zLayerFromName("default", lDef);
            auto liftLayer = [&](MotifPiece const& p, PlaceSpec& c) -> int {
                int band = -1;
                if (p.zLayer == lB5 || p.zLayer == lB4 || p.zLayer == lB3 || p.zLayer == lB2) band = 0;
                else if (p.zLayer == lB1) band = 1;
                else if (p.zLayer == lDef || p.zLayer == 0) band = 2;
                if (band < 0) return band; // T1..T4 stay where the creator put them
                // GD draws additive (blending) pieces behind the normal pieces of their layer, whatever the z order:
                // under our fill and body they would not show, so the second-accent (glow) pieces go on T1, on top
                int lT1 = 0;
                zLayerFromName("T1", lT1);
                c.zLayer = p.color == 2 ? lT1 : lB1;
                c.zOrder = 10 + band * 30 + std::clamp(p.hasZOrder ? p.zOrder : 0, -20, 20) / 2 + 10;
                c.hasZOrder = true;
                return band;
            };
            // kx / ky: positions spread to the target's width / height (a body template fills the body, whatever its
            // shape); pieces keep their own shape at k, except straight glow gradients, which stretch along with it
            auto stampOrn = [&](ApplyOptions::Ornament const& orn, double cx, double cy, double k, double rot, bool mirrored,
                                double kx = 0, double ky = 0) {
                double const r = rot * 3.14159265358979 / 180.0;
                if (kx <= 0) kx = k;
                if (ky <= 0) ky = k;
                for (auto const& p : orn.pieces) {
                    if (res.specs.size() >= o.limit) return;
                    double const u = (mirrored ? -p.u : p.u) * kx, v = p.v * ky;
                    PlaceSpec c;
                    c.id = p.id;
                    c.x = cx + u * std::cos(r) + v * std::sin(r);
                    c.y = cy - u * std::sin(r) + v * std::cos(r);
                    c.rotation = norm360((mirrored ? -p.rot : p.rot) + rot);
                    double psx = k, psy = k;
                    double const q = std::fmod(std::fabs(p.rot), 180.0);
                    bool const straight = q < 2 || q > 178, turned = std::fabs(q - 90) < 2;
                    // big pieces (a dome half, a long bar: over a quarter of the template wide or tall) stretch too, so
                    // halves that met in the creator's box still meet; small glyphs keep their shape
                    double const pw = (o.spriteLength ? o.spriteLength(p.id) : 30.0) * std::fabs(p.sx);
                    double const ph = (o.spriteHeight ? o.spriteHeight(p.id) : 30.0) * std::fabs(p.sy);
                    bool const big = (turned ? ph : pw) > 0.25 * orn.w || (turned ? pw : ph) > 0.25 * orn.h;
                    if (((o.pieceKind && o.pieceKind(p.id) == 2) || big) && (straight || turned) && (kx != k || ky != k)) {
                        psx = straight ? kx : ky;
                        psy = straight ? ky : kx;
                    }
                    c.scaleX = std::round(p.sx * psx * 1000) / 1000;
                    c.scaleY = std::round(p.sy * psy * 1000) / 1000;
                    c.flipX = mirrored ? !p.fx : p.fx;
                    c.flipY = p.fy;
                    c.zLayer = p.zLayer;
                    c.zOrder = p.zOrder;
                    c.hasZOrder = p.hasZOrder;
                    // a body template on a body that isn't a full box: leave out pieces (not glows) that land off the
                    // blocks, in its gaps
                    if (orn.place == "body" && !(o.pieceKind && o.pieceKind(p.id) == 2)) {
                        // the whole piece on blocks: its centre and the ends of its reach (most of half its longest side)
                        double const ext = 0.4 * std::max((o.spriteLength ? o.spriteLength(c.id) : 30.0) * std::fabs(c.scaleX),
                                                          (o.spriteHeight ? o.spriteHeight(c.id) : 30.0) * std::fabs(c.scaleY));
                        bool on = solids.has(cellOf(c.x), cellOf(c.y));
                        for (int q = 0; q < 4 && on; ++q) {
                            double const ex = q == 0 ? ext : q == 1 ? -ext : 0, ey = q == 2 ? ext : q == 3 ? -ext : 0;
                            on = solids.has(cellOf(c.x + ex), cellOf(c.y + ey));
                        }
                        if (!on) continue;
                    }
                    int const band = liftLayer(p, c);
                    c.noTouch = true;
                    res.specs.push_back(c);
                    res.styleOf.push_back(0);
                    // accent pieces the creator kept behind the body (texture) get the dimmed accent copy
                    res.roleOf.push_back(p.color == 2 ? 16 : p.color == 3 ? 17 : band == 0 ? 18 : 15);
                }
            };
            // Body templates follow the structure's shape: the body is split into rectangles (the biggest one first,
            // like a creator building panel by panel) and each rectangle gets the body template whose width/height is
            // closest to its own, laid into it. A plain box is one rectangle.
            auto pickBody = [&](double w0, double h0) -> ApplyOptions::Ornament const* {
                ApplyOptions::Ornament const* pick = nullptr;
                double best = 1e18;
                for (auto const& orn : o.ornaments) {
                    if (orn.place != "body") continue;
                    double const d = std::fabs(std::log(std::max(1.0, orn.w) / std::max(1.0, orn.h)) - std::log(w0 / std::max(1.0, h0)));
                    if (d < best) {
                        best = d;
                        pick = &orn;
                    }
                }
                return pick;
            };
            {
                std::set<std::pair<int, int>> left(cells.begin(), cells.end());
                int guard = 0;
                while (!left.empty() && ++guard < 64) {
                    // the biggest rectangle of remaining cells (by area, then squareness)
                    int bx = 0, by = 0, bw = 0, bh = 0;
                    for (auto const& [sx, sy] : left) {
                        int maxW = 1 << 20;
                        for (int h = 1; left.count({ sx, sy + h - 1 }); ++h) {
                            int w = 0;
                            while (w < maxW && left.count({ sx + w, sy + h - 1 })) ++w;
                            maxW = w;
                            if (w * h > bw * bh || (w * h == bw * bh && std::abs(w - h) < std::abs(bw - bh))) {
                                bx = sx, by = sy, bw = w, bh = h;
                            }
                        }
                    }
                    if (bw * bh == 0) break;
                    for (int x = bx; x < bx + bw; ++x)
                        for (int y = by; y < by + bh; ++y) left.erase({ x, y });
                    double const rw = bw * kGrid, rh = bh * kGrid;
                    if (auto orn = pickBody(rw, rh)) {
                        double const kx = (rw - 2) / std::max(1.0, orn->w), ky = (rh - 2) / std::max(1.0, orn->h), k = std::min(kx, ky);
                        if (k > 0.1) stampOrn(*orn, bx * kGrid + rw / 2, by * kGrid + rh / 2, k, 0, false, kx, ky);
                    }
                }
            }
            for (auto const& orn : o.ornaments) {
                double const w = std::max(1.0, orn.w), h = std::max(1.0, orn.h);
                if (orn.place == "body") continue; // laid in above, one per rectangle
                if (orn.place == "center") {
                    stampOrn(orn, mx, my, std::min(W * 0.35 / w, H * 0.5 / h), 0, false);
                } else if (orn.place == "bottom_mid" || orn.place == "top_mid") {
                    double const k = std::min(W * 0.5 / w, H * 0.55 / h);
                    stampOrn(orn, mx, orn.place == "top_mid" ? y1 - h * k / 2 - pad : y0 + h * k / 2 + pad, k, 0, false);
                } else if (orn.place == "pair_upper" || orn.place == "pair_lower") {
                    double const k = std::min(W * 0.24 / w, H * 0.4 / h);
                    double const dx = W / 2 - w * k / 2 - pad;
                    double const cy = orn.place == "pair_upper" ? y1 - h * k / 2 - pad : y0 + h * k / 2 + pad;
                    stampOrn(orn, mx - dx, cy, k, 0, false);
                    stampOrn(orn, mx + dx, cy, k, 0, true);
                } else if (orn.place == "spike") {
                    for (auto const& sp : o.spikes) stampOrn(orn, sp.x, sp.y, std::fabs(sp.scaleY), sp.rotation, sp.flipX);
                }
            }
        }

        // Slopes get decorated too (not only a fill and a glow): two lines running along the slope just inside its
        // sloped edge (a carved rim, like the body's frame) and a small diamond in its inner corner. A GD slope at
        // rotation 0 is solid below-right of the line from its bottom-left to its top-right corner.
        if (glowLayer) {
            // every slope's sloped edge in world terms, to know at each end whether the edge goes on straight (the next
            // slope continues it: the lines run to the end and join) or turns (the lines stop where they meet)
            struct Hyp { double x0, y0, x1, y1; };
            std::vector<Hyp> hyps;
            for (auto const& b : anchors) {
                if (b.shape.rfind("slope", 0) != 0 || detailOfBlocks(b, solids)) continue;
                Hyp h;
                toWorld(b, -b.hw, -b.hh, h.x0, h.y0);
                toWorld(b, b.hw, b.hh, h.x1, h.y1);
                hyps.push_back(h);
            }
            auto continues = [&](double ex, double ey, double dx, double dy) {
                double const l = std::hypot(dx, dy);
                for (auto const& h : hyps) {
                    double const hx = h.x1 - h.x0, hy = h.y1 - h.y0, hl = std::hypot(hx, hy);
                    if (hl < 1 || l < 1) continue;
                    double const cross = (dx * hy - dy * hx) / (l * hl);
                    if (std::fabs(cross) > 0.05) continue;
                    bool const meets = std::hypot(h.x0 - ex, h.y0 - ey) < 1.5 || std::hypot(h.x1 - ex, h.y1 - ey) < 1.5;
                    // a different slope sharing this end, on the same line
                    bool const self = std::hypot(h.x0 - ex, h.y0 - ey) < 1.5 && std::hypot(h.x1 - ex, h.y1 - ey) < 1.5;
                    if (meets && !self) {
                        double mx_, my_;
                        mx_ = (h.x0 + h.x1) / 2, my_ = (h.y0 + h.y1) / 2;
                        // the other slope must lie beyond this end, not over this slope
                        if ((mx_ - ex) * dx + (my_ - ey) * dy > 0) return true;
                    }
                }
                return false;
            };
            for (auto const& a : anchors) {
                if (a.shape.rfind("slope", 0) != 0 || detailOfBlocks(a, solids)) continue;
                double const hw = a.hw, hh = a.hh, len = std::hypot(2 * hw, 2 * hh);
                double const ax_ = 2 * hw / len, ay_ = 2 * hh / len; // along the sloped edge
                double const nx = hh / std::hypot(hw, hh), ny = -hw / std::hypot(hw, hh); // into the solid side
                double ex0, ey0, ex1, ey1;
                toWorld(a, -hw, -hh, ex0, ey0);
                toWorld(a, hw, hh, ex1, ey1);
                bool const on0 = continues(ex0, ey0, ex0 - ex1, ey0 - ey1); // the edge goes on past the start
                bool const on1 = continues(ex1, ey1, ex1 - ex0, ey1 - ey0); // ... past the end
                auto line = [&](double d, double) {
                    if (res.specs.size() >= o.limit) return;
                    // where the edge turns, stop d short: two lines set d inside a square corner meet exactly there
                    double const c0 = on0 ? 0 : d, c1 = on1 ? 0 : d;
                    double lx0 = -hw + ax_ * c0 + nx * d, ly0 = -hh + ay_ * c0 + ny * d;
                    double lx1 = hw - ax_ * c1 + nx * d, ly1 = hh - ay_ * c1 + ny * d;
                    double x0, y0, x1, y1;
                    toWorld(a, lx0, ly0, x0, y0);
                    toWorld(a, lx1, ly1, x1, y1);
                    double const dx = x1 - x0, dy = y1 - y0, l = std::hypot(dx, dy);
                    if (l < 4) return;
                    double const th = -std::atan2(dy, dx) * 180.0 / 3.14159265358979, r = th * 3.14159265358979 / 180.0;
                    PlaceSpec c;
                    c.id = 507;
                    c.x = (x0 + x1) / 2 - 4 * std::sin(r);
                    c.y = (y0 + y1) / 2 - 4 * std::cos(r);
                    c.rotation = norm360(th);
                    c.scaleX = l / 30;
                    c.noTouch = true;
                    res.specs.push_back(c);
                    res.styleOf.push_back(0);
                    res.roleOf.push_back(12);
                };
                // full length, so the lines of slopes continuing along the same edge join without a gap
                line(4, 0);   // the rim line
                line(8.5, 0); // and one deeper in
                // a small diamond in the inner (right-angle) corner, drawn with four short lines
                double cx, cy;
                toWorld(a, hw - 7, -hh + 7, cx, cy);
                double const dr = 2.6;
                std::pair<double, double> pts[4] = { { cx, cy + dr }, { cx + dr, cy }, { cx, cy - dr }, { cx - dr, cy } };
                for (int i = 0; i < 4 && res.specs.size() < o.limit; ++i) {
                    auto const& p0 = pts[i];
                    auto const& p1 = pts[(i + 1) % 4];
                    double const dx = p1.first - p0.first, dy = p1.second - p0.second, l = std::hypot(dx, dy);
                    double const th = -std::atan2(dy, dx) * 180.0 / 3.14159265358979, r = th * 3.14159265358979 / 180.0;
                    PlaceSpec c;
                    c.id = 507;
                    c.x = (p0.first + p1.first) / 2 - 4 * std::sin(r);
                    c.y = (p0.second + p1.second) / 2 - 4 * std::cos(r);
                    c.rotation = norm360(th);
                    c.scaleX = l / 30;
                    c.noTouch = true;
                    res.specs.push_back(c);
                    res.styleOf.push_back(0);
                    res.roleOf.push_back(12);
                }
            }
        }

        // Layout by rules ("sections"): the creator's single ornaments, placed per section so everything is spaced and
        // flows (built from the hand version the player liked on tsunami day).
        if (glowLayer && o.layout == "sections" && !o.units.empty() && !cells.empty()) {
            std::set<std::pair<int, int>> all(cells.begin(), cells.end());
            int minX = 1 << 30, maxX = -(1 << 30), minY = 1 << 30, maxY = -(1 << 30);
            for (auto const& [cx, cy] : all) {
                minX = std::min(minX, cx), maxX = std::max(maxX, cx), minY = std::min(minY, cy), maxY = std::max(maxY, cy);
            }
            int const rows = maxY - minY + 1;
            // water: the bottom half of the rows, without each row's leftmost cell (that column stays navy for the
            // chevrons); only when the body is at least 2 wide and 2 tall
            std::set<std::pair<int, int>> water, navy;
            if (rows >= 2 && maxX > minX) {
                int const h = std::max(1, rows / 2);
                for (int y = minY; y < minY + h; ++y) {
                    int left = 1 << 30;
                    for (auto const& [cx, cy] : all) if (cy == y) left = std::min(left, cx);
                    for (auto const& [cx, cy] : all) if (cy == y && cx != left) water.insert({ cx, cy });
                }
            }
            for (auto const& c : all) if (!water.count(c)) navy.insert(c);
            auto unit = [&](char const* name, double cx, double cy, bool mirror = false, double k = 1.0) {
                auto it = o.units.find(name);
                if (it == o.units.end()) return;
                for (auto const& p : it->second) {
                    if (res.specs.size() >= o.limit) return;
                    PlaceSpec c;
                    c.id = p.id;
                    c.x = cx + (mirror ? -p.u : p.u) * k;
                    c.y = cy + p.v * k;
                    c.rotation = norm360(mirror ? -p.rot : p.rot);
                    c.scaleX = std::round(p.sx * k * 1000) / 1000;
                    c.scaleY = std::round(p.sy * k * 1000) / 1000;
                    c.flipX = mirror ? !p.fx : p.fx;
                    c.flipY = p.fy;
                    c.zLayer = p.zLayer;
                    c.zOrder = p.zOrder;
                    c.hasZOrder = p.hasZOrder;
                    c.noTouch = true;
                    res.specs.push_back(c);
                    res.styleOf.push_back(0);
                    res.roleOf.push_back(p.color == 2 ? 3 : p.color == 3 ? 9 : p.color == 4 ? 19 : p.color == 5 ? 20 : p.color == 6 ? 17 : p.color == 7 ? 21 : 15);
                }
            };
            auto rowSpan = [&](std::set<std::pair<int, int>> const& s, int y, int& l, int& r) {
                l = 1 << 30, r = -(1 << 30);
                for (auto const& [cx, cy] : s) if (cy == y) l = std::min(l, cx), r = std::max(r, cx);
                return l <= r;
            };
            if (!navy.empty()) {
                int nMinY = 1 << 30, nMaxY = -(1 << 30);
                for (auto const& [cx, cy] : navy) nMinY = std::min(nMinY, cy), nMaxY = std::max(nMaxY, cy);
                // chevrons on both walls, evenly spaced: mirrored pairs where the part is 2+ wide (34 apart), a zigzag
                // where it is one block wide (18 apart)
                bool right = false;
                for (double y = nMinY * kGrid + 12; y <= nMaxY * kGrid + kGrid - 10;) {
                    int l, r;
                    if (!rowSpan(navy, static_cast<int>(std::floor(y / kGrid)), l, r)) { y += 18; continue; }
                    if (r > l) {
                        unit("chevron", l * kGrid + 10, y);
                        unit("chevron", r * kGrid + kGrid - 10, y, true);
                        y += 34;
                    } else {
                        if (right) unit("chevron", l * kGrid + kGrid - 10, y, true);
                        else unit("chevron", l * kGrid + 10, y);
                        right = !right;
                        y += 18;
                    }
                }
                // the crystal (with crescents) in the middle of the widest run of navy rows
                int bestW = 0, bestY0 = nMinY, bestY1 = nMinY, bestL = 0;
                for (int y = nMinY; y <= nMaxY; ++y) {
                    int l, r;
                    if (!rowSpan(navy, y, l, r)) continue;
                    int y1 = y, l2, r2;
                    while (y1 + 1 <= nMaxY && rowSpan(navy, y1 + 1, l2, r2) && l2 == l && r2 == r) ++y1;
                    if (r - l + 1 > bestW || (r - l + 1 == bestW && y1 - y > bestY1 - bestY0)) bestW = r - l + 1, bestY0 = y, bestY1 = y1, bestL = l;
                    y = y1;
                }
                double const ccx = bestL * kGrid + bestW * kGrid / 2.0, ccy = (bestY0 + bestY1 + 1) * kGrid / 2.0;
                unit("crystal", ccx, ccy);
                unit("glow", ccx, ccy + 8, false, 0.9);
                if (bestW >= 2) {
                    unit("crescent", ccx - 16, ccy + 10);
                    unit("crescent", ccx + 16, ccy + 10, true);
                    unit("star", ccx + 10, ccy - 7, false, 0.4);
                    unit("star", ccx + 9, bestY1 * kGrid + kGrid - 11, false, 0.55);
                    for (int i = 0; i < 3; ++i) unit("dot", bestL * kGrid + 14 + 6 * i, bestY1 * kGrid + kGrid - 6);
                }
                // a glow down each one-block-wide run of navy
                for (int x = minX; x <= maxX; ++x) {
                    int y0 = -1, y1 = -1;
                    for (int y = nMinY; y <= nMaxY + 1; ++y) {
                        int l, r;
                        bool narrow = navy.count({ x, y }) && rowSpan(navy, y, l, r) && l == r;
                        if (narrow && y0 < 0) y0 = y;
                        if (narrow) y1 = y;
                        if ((!narrow || y == nMaxY + 1) && y0 >= 0) {
                            double const h = (y1 - y0 + 1) * kGrid;
                            if (h >= 2 * kGrid) unit("glow", x * kGrid + kGrid / 2.0, (y0 * kGrid + y1 * kGrid + kGrid) / 2.0, false, 0.6);
                            y0 = -1;
                        }
                    }
                }
            }
            if (!water.empty()) {
                double sx = 0, sy = 0;
                int wMaxX = -(1 << 30), wMinY = 1 << 30;
                for (auto const& [cx, cy] : water) {
                    double const x = cx * kGrid + kGrid / 2.0, y = cy * kGrid + kGrid / 2.0;
                    sx += x, sy += y;
                    wMaxX = std::max(wMaxX, cx), wMinY = std::min(wMinY, cy);
                    unit("tile", x, y);
                    if (!water.count({ cx, cy + 1 })) unit("foam", x, y);
                    if (!water.count({ cx, cy - 1 })) unit("spikes", x, y);
                    // two bubbles per cell, offset differently per cell so they don't line up
                    int const s = ((cx * 7 + cy * 13) % 4 + 4) % 4;
                    unit("bubble", x - 6 + s * 3, y - 7 + s, false, 0.5 + 0.05 * s);
                    unit("bubble", x + 7 - s * 2, y + 5 - s, false, 0.35 + 0.03 * s);
                    // the seam where water meets navy
                    if (navy.count({ cx - 1, cy })) unit("seam_v", cx * kGrid + 0.5, y);
                    if (navy.count({ cx, cy + 1 })) unit("seam_h", x, cy * kGrid + kGrid - 0.5);
                }
                double const wx = sx / water.size(), wy = sy / water.size();
                unit("fish", wx + 2, wy - 2);
                unit("glow", wx, wy, false, std::min(1.2, 0.5 + 0.15 * water.size()));
                unit("crescent", wMaxX * kGrid + kGrid - 8, wMinY * kGrid + 20, false, 0.85); // the unit sits 10 below its point
            }
        }

        // Drawn shapes: straight lines made of the 3D-line piece 507 (a 30-unit line 4 units above its centre), turned
        // to each segment and stretched to its length, so any flat shape can be drawn edge by edge.
        if (glowLayer && !o.drawShapes.empty() && !cells.empty()) {
            double x0 = 1e18, x1 = -1e18, y0 = 1e18, y1 = -1e18;
            for (auto const& [cx, cy] : cells) {
                x0 = std::min(x0, cx * kGrid);
                x1 = std::max(x1, cx * kGrid + kGrid);
                y0 = std::min(y0, cy * kGrid);
                y1 = std::max(y1, cy * kGrid + kGrid);
            }
            double const mx = (x0 + x1) / 2, my = (y0 + y1) / 2, hh = (y1 - y0) / 2;
            // sizes were made on a body 3 blocks tall; a tall narrow body (a pillar) is sized by its width, so details
            // stay inside it
            double const s = std::clamp(std::min(hh, (x1 - x0) / 2) / 45.0, 0.5, 3.0);
            // thin: draw with the hairline 1754 (a centred 30x1 line) instead of the 3D line - for fine ornaments
            bool thin = false;
            auto seg = [&](double ax, double ay, double bx, double by, int role = 12) {
                if (res.specs.size() >= o.limit) return;
                double const dx = bx - ax, dy = by - ay, len = std::hypot(dx, dy);
                if (len < 0.5) return;
                double const th = -std::atan2(dy, dx) * 180.0 / 3.14159265358979, r = th * 3.14159265358979 / 180.0;
                PlaceSpec c;
                c.id = thin ? 1754 : 507;
                c.x = (ax + bx) / 2 - (thin ? 0 : 4 * std::sin(r));
                c.y = (ay + by) / 2 - (thin ? 0 : 4 * std::cos(r));
                c.rotation = norm360(th);
                c.scaleX = len / 30;
                if (thin) c.scaleY = std::clamp(s * 1.2, 1.0, 2.0);
                c.noTouch = true;
                res.specs.push_back(c);
                res.styleOf.push_back(0);
                res.roleOf.push_back(role);
            };
            auto path = [&](std::vector<std::pair<double, double>> const& p, bool closed, int role = 12) {
                for (size_t i = 0; i + 1 < p.size(); ++i) seg(p[i].first, p[i].second, p[i + 1].first, p[i + 1].second, role);
                if (closed && p.size() > 2) seg(p.back().first, p.back().second, p[0].first, p[0].second, role);
            };
            constexpr double kPi = 3.14159265358979;
            // one piece as it is (ornaments), no-touch
            auto put = [&](int id, double x, double y, double rot, double scale, int role) {
                if (res.specs.size() >= o.limit) return;
                PlaceSpec c;
                c.id = id;
                c.x = x;
                c.y = y;
                c.rotation = norm360(rot);
                c.scaleX = c.scaleY = std::round(scale * 1000) / 1000;
                c.noTouch = true;
                res.specs.push_back(c);
                res.styleOf.push_back(0);
                res.roleOf.push_back(role);
            };
            auto ring = [&](double cx, double cy, double r, double a0, double a1, int n) {
                std::vector<std::pair<double, double>> p;
                for (int i = 0; i <= n; ++i) {
                    double const a = (a0 + (a1 - a0) * i / n) * kPi / 180.0;
                    p.push_back({ cx + r * std::cos(a), cy + r * std::sin(a) });
                }
                return p;
            };
            auto diamond = [&](double cx, double cy, double hw, double hh2, int role) {
                path({ { cx, cy + hh2 }, { cx + hw, cy }, { cx, cy - hh2 }, { cx - hw, cy } }, true, role);
            };
            double const W = x1 - x0, H = y1 - y0;
            // Tsunami ornament layout: each ornament gets its own spot so none overlap - medallions in the upper
            // corners, sunbursts in the lower corners, the sun on the bottom middle with rays that stop short of
            // both, the diamond chain from the top down to the sun's ring. Small bodies drop the sunbursts.
            auto wants = [&](char const* n) { return std::find(o.drawShapes.begin(), o.drawShapes.end(), n) != o.drawShapes.end(); };
            bool const smallBody = W < 120 || H < 75;
            bool const wantSun = wants("sun"), wantMed = wants("medallions"), wantChain = wants("diamond_chain");
            bool const wantBurst = wants("sunbursts") && !(wantSun && W < 150);
            double const pad = std::max(2.5, 0.08 * std::min(W, H));
            double const medR = std::clamp(std::min(W * 0.1, H * 0.17), 3.0, 22.0);
            double const medX = W / 2 - medR - pad, medY = y1 - medR - pad;
            double const burstR = std::clamp(std::min(W * 0.11, H * 0.17), 4.0, 26.0);
            double const burstX = W / 2 - burstR - pad, burstY = y0 + burstR + pad;
            double const sunR = std::clamp(std::min(W, H * 1.6) * 0.13, 4.0, 36.0), sunY = y0 + pad * 0.5;
            double sunRays = std::min({ sunR * 2.6, H - 2 * pad, W / 2 - pad });
            if (wantMed) sunRays = std::min(sunRays, std::hypot(medX, medY - sunY) - medR - pad);
            if (wantBurst) sunRays = std::min(sunRays, burstX - burstR - pad);
            double const chainBot = wantSun ? sunY + sunR + pad * 0.5 : y0 + pad;
            for (auto const& name : o.drawShapes) {
                thin = false;
                if (name == "mouth") {
                    // a zigzag row of teeth across the lower body, the ends turning down
                    double const lo = my - 0.78 * hh, hi = my - 0.56 * hh, half = (x1 - x0) / 2 - 22 * s;
                    int teeth = std::max(4, static_cast<int>(std::round(2 * half / (9.5 * s))));
                    if (teeth % 2) ++teeth;
                    std::vector<std::pair<double, double>> p { { mx - half, (lo + hi) / 2 } };
                    for (int i = 0; i <= teeth; ++i) p.push_back({ mx - half + 2 * half * i / teeth, i % 2 == 0 ? lo : hi });
                    p.push_back({ mx + half, (lo + hi) / 2 });
                    path(p, false);
                    seg(mx - half, (lo + hi) / 2, mx - half - 3 * s, (lo + hi) / 2 - 7 * s);
                    seg(mx + half, (lo + hi) / 2, mx + half + 3 * s, (lo + hi) / 2 - 7 * s);
                } else if (name == "core_frame") {
                    std::vector<std::pair<double, double>> p;
                    for (int i = 0; i < 6; ++i) {
                        double const a = (30 + 60 * i) * 3.14159265358979 / 180.0;
                        p.push_back({ mx + 17 * s * std::cos(a), my + 17 * s * std::sin(a) });
                    }
                    path(p, true);
                } else if (name == "inset_frame" || name == "edge_frame") {
                    // edge_frame: a thin hairline right on the outline (the creator's gold edge), inset_frame: the
                    // 3D-line frame a few units inside
                    // a 3D-line frame tracing the whole outline, d units inside (runs of edge, corners joined)
                    if (name == "edge_frame") thin = true;
                    double const d = name == "edge_frame" ? 1.0 : 4 * s;
                    for (int side = 0; side < 4; ++side) {
                        int const nx = side == 1 ? 1 : side == 3 ? -1 : 0, ny = side == 0 ? 1 : side == 2 ? -1 : 0;
                        int const tx = side == 0 ? 1 : side == 2 ? -1 : 0, ty = side == 1 ? -1 : side == 3 ? 1 : 0;
                        auto exposed = [&](int x, int y) { return solids.has(x, y) && !solids.has(x + nx, y + ny); };
                        for (auto const& [cx, cy] : cells) {
                            if (!exposed(cx, cy) || exposed(cx - tx, cy - ty)) continue;
                            int ex = cx, ey = cy;
                            while (exposed(ex + tx, ey + ty)) {
                                ex += tx;
                                ey += ty;
                            }
                            // edge run from the start cell's start corner to the end cell's end corner
                            double const sx0 = centerOf(cx) + nx * kHalf - tx * kHalf, sy0 = centerOf(cy) + ny * kHalf - ty * kHalf;
                            double const ex0 = centerOf(ex) + nx * kHalf + tx * kHalf, ey0 = centerOf(ey) + ny * kHalf + ty * kHalf;
                            // a corner where the body goes on (concave) pushes the line out by d, an outer corner pulls it in
                            double const ks = solids.has(cx - tx, cy - ty) ? -1 : 1, ke = solids.has(ex + tx, ey + ty) ? 1 : -1;
                            seg(sx0 + tx * d * ks - nx * d, sy0 + ty * d * ks - ny * d, ex0 + tx * d * ke - nx * d, ey0 + ty * d * ke - ny * d);
                        }
                    }
                } else if ((name == "gate" || name == "windows" || name == "pillars" || name == "ledges") && monster) {
                    continue; // castle features don't belong on a monster
                } else if (name == "gate" || name == "windows" || name == "pillars" || name == "ledges") {
                    // castle details: an arched gate in the bottom cell on the middle line, round windows in the other
                    // cells (with a soft glow), pillar lines between bottom cells, a ledge line across tower cells
                    int lowest = 1 << 30;
                    for (auto const& [cx, cy] : cells) lowest = std::min(lowest, cy);
                    int gateCx = INT_MIN;
                    for (auto const& [cx, cy] : cells) {
                        if (cy == lowest && std::fabs(centerOf(cx) - mx) < 1) gateCx = cx;
                    }
                    auto glowAt = [&](double x, double y, double scale) {
                        if (res.specs.size() >= o.limit) return;
                        PlaceSpec c;
                        c.id = 1888;
                        c.x = x;
                        c.y = y;
                        c.scaleX = c.scaleY = scale;
                        c.noTouch = true;
                        res.specs.push_back(c);
                        res.styleOf.push_back(0);
                        res.roleOf.push_back(3);
                    };
                    auto arcPts = [&](double cx, double cy, double r, double a0, double a1, int n) {
                        std::vector<std::pair<double, double>> p;
                        for (int i = 0; i <= n; ++i) {
                            double const a = (a0 + (a1 - a0) * i / n) * 3.14159265358979 / 180.0;
                            p.push_back({ cx + r * std::cos(a), cy + r * std::sin(a) });
                        }
                        return p;
                    };
                    bool featureCell = false;
                    auto inFeature = [&](int cx, int cy) {
                        for (auto const& a : anchors) {
                            if (std::fabs(a.x - centerOf(cx)) < kHalf && std::fabs(a.y - centerOf(cy)) < kHalf) return true;
                        }
                        return false;
                    };
                    (void)featureCell;
                    if (name == "gate" && gateCx != INT_MIN) {
                        double const gx = centerOf(gateCx), by = lowest * kGrid + 4 * s, ay = centerOf(lowest) - 2 * s;
                        seg(gx - 7 * s, by, gx - 7 * s, ay);
                        seg(gx + 7 * s, by, gx + 7 * s, ay);
                        path(arcPts(gx, ay, 7 * s, 0, 180, 8), false);
                        glowAt(gx, ay - 4 * s, 0.3 * s);
                        if (solids.has(gateCx, lowest + 1) || true) {
                            double const dy = ay + 9 * s;
                            path({ { gx, dy + 4 * s }, { gx + 3 * s, dy }, { gx, dy - 3.5 * s }, { gx - 3 * s, dy } }, true);
                        }
                    } else if (name == "windows") {
                        int windowsPut = 0;
                        for (auto const& [cx, cy] : cells) {
                            if ((cx == gateCx && cy == lowest) || inFeature(cx, cy)) continue;
                            // toned down: windows on every other block (checkerboard), at most 8
                            if (((cx + cy) % 2 + 2) % 2 != 0 || windowsPut >= 8) continue;
                            ++windowsPut;
                            double const r = (cy == lowest ? 4 : 5) * s;
                            double const wx = centerOf(cx), wy = centerOf(cy) + (cy == lowest ? 1 : -2) * s;
                            auto p = arcPts(wx, wy, r, 0, 360, 10);
                            p.pop_back();
                            path(p, true);
                            glowAt(wx, wy, 0.18 * s);
                        }
                    } else if (name == "pillars") {
                        for (auto const& [cx, cy] : cells) {
                            if (cy != lowest || !solids.has(cx + 1, cy)) continue;
                            double const px = cx * kGrid + kGrid;
                            seg(px, centerOf(cy) - 7 * s, px, centerOf(cy) + 7 * s);
                        }
                    } else if (name == "ledges") {
                        for (auto const& [cx, cy] : cells) {
                            if (cy == lowest || !solids.has(cx, cy - 1) || solids.has(cx - 1, cy) || solids.has(cx + 1, cy)) continue;
                            seg(centerOf(cx) - 8 * s, cy * kGrid + 4 * s, centerOf(cx) + 8 * s, cy * kGrid + 4 * s);
                        }
                    }
                } else if (name == "sun") {
                    // Tsunami sun: a gold double half-ring on the bottom edge, thin wavy rays curling up out of it, each
                    // ending in a small cyan diamond tick. Rays stop short of the medallions/sunbursts; no middle ray
                    // under a diamond chain.
                    thin = true;
                    path(ring(mx, sunY, sunR, 0, 180, 10), false);
                    if (sunR > 7) path(ring(mx, sunY, sunR - 2.2 * s, 0, 180, 10), false);
                    if (sunRays > sunR + 4 * s) {
                        std::vector<double> angles = smallBody ? std::vector<double> { 45.0, 90.0, 135.0 }
                                                           : std::vector<double> { 30.0, 60.0, 90.0, 120.0, 150.0 };
                        for (double a : angles) {
                            if (wantChain && std::fabs(a - 90) < 1) continue;
                            std::vector<std::pair<double, double>> p;
                            for (int i = 0; i <= 4; ++i) {
                                double const t = i / 4.0, r = sunR + 2.5 * s + t * (sunRays - sunR - 2.5 * s);
                                double const aa = (a + 9 * std::sin(t * kPi * 1.5)) * kPi / 180.0;
                                p.push_back({ mx + r * std::cos(aa), sunY + r * std::sin(aa) });
                            }
                            path(p, false);
                            diamond(p.back().first, p.back().second, 1.3 * s, 2.1 * s, 14);
                        }
                    }
                } else if (name == "medallions") {
                    // cyan star medallions in the upper corners: a soft round glow, a thin ring, a four-point star
                    thin = true;
                    for (int side : { -1, 1 }) {
                        double const cx = mx + side * medX;
                        put(1888, cx, medY, 0, medR / 26.0, 9);
                        auto p = ring(cx, medY, medR, 0, 360, 12);
                        p.pop_back();
                        path(p, true, 14);
                        std::vector<std::pair<double, double>> st;
                        for (int k = 0; k < 8; ++k) {
                            double const a = k * 45 * kPi / 180.0, r = k % 2 ? 0.2 * medR : 0.7 * medR;
                            st.push_back({ cx + r * std::cos(a), medY + r * std::sin(a) });
                        }
                        path(st, true, 14);
                    }
                } else if (name == "sunbursts") {
                    // gold sunbursts in the lower corners: spike art (153) in a ring pointing outward, soft gold glow
                    if (!wantBurst) continue;
                    double const ph = o.spriteHeight ? std::max(1.0, o.spriteHeight(153)) : 30.0;
                    double const k = burstR * 0.8 / ph;
                    for (int side : { -1, 1 }) {
                        double const cx = mx + side * burstX;
                        for (int i = 0; i < 10; ++i) {
                            double const a = i * 36.0 + side * 9.0;
                            double const ar = a * kPi / 180.0;
                            put(153, cx + 0.55 * burstR * std::cos(ar), burstY + 0.55 * burstR * std::sin(ar), 90 - a, k, 11);
                        }
                        put(1888, cx, burstY, 0, burstR / 45.0, 3);
                    }
                } else if (name == "diamond_chain") {
                    // a vertical chain of small cyan diamonds down the middle, from near the top to the sun's ring
                    thin = true;
                    double const step = 7.5 * s, top = y1 - pad - 2.1 * s, bot = chainBot + 2.1 * s;
                    if (top - bot >= 2 * step) {
                        for (double y = top; y >= bot - 0.01; y -= step) diamond(mx, y, 1.5 * s, 2.7 * s, 14);
                    }
                } else if (name == "dotted_arc") {
                    // gold glow dots along a low arch over the bottom edge, under a thin gold dome line (not with a sun:
                    // both sit on the bottom middle)
                    if (wantSun) continue;
                    thin = true;
                    double const R = std::min(W * 0.4, H * 0.65);
                    int const n = std::max(5, static_cast<int>(std::round(kPi * R * 0.78 / (7 * s))));
                    for (int i = 0; i <= n; ++i) {
                        double const a = (20 + 140.0 * i / n) * kPi / 180.0;
                        put(1888, mx + R * std::cos(a), y0 + R * std::sin(a), 0, 0.04 * s, 3);
                    }
                    path(ring(mx, y0, R * 0.6, 0, 180, 10), false);
                } else if (name == "cheek_marks") {
                    // two short slanted lines under each eye's outer side (left; the mirror makes the right)
                    for (double k : { 0.0, 4.0 }) {
                        seg(x0 + 26 * s + k * s, my - 14 * s + k * 0, x0 + 32 * s + k * s, my - 20 * s);
                        seg(x1 - 26 * s - k * s, my - 14 * s, x1 - 32 * s - k * s, my - 20 * s);
                    }
                } else if (name == "nose") {
                    path({ { mx - 7 * s, my - 14 * s }, { mx, my - 19 * s }, { mx + 7 * s, my - 14 * s } }, false);
                } else if (name == "forehead") {
                    double const fy = my + 0.71 * hh;
                    path({ { mx, fy + 8 * s }, { mx + 5 * s, fy }, { mx, fy - 8 * s }, { mx - 5 * s, fy } }, true);
                } else if (name == "corner_cuts") {
                    double const c = 11 * s;
                    seg(x0, y0 + c, x0 + c, y0);
                    seg(x1, y0 + c, x1 - c, y0);
                    seg(x0, y1 - c, x0 + c, y1);
                    seg(x1, y1 - c, x1 - c, y1);
                } else if (name == "corner_brackets") {
                    if (W < 75) continue; // the bend piece is 30 wide: on a narrow body it pokes out past the walls
                    // only where the body really has a block in that top corner (a pyramid's box corners are empty)
                    if (!solids.has(cellOf(x0 + 15), cellOf(y1 - 15)) || !solids.has(cellOf(x1 - 15), cellOf(y1 - 15))) continue;
                    // the bend piece 506 as it is, in the top inner corners (mirrored)
                    for (int side = 0; side < 2 && res.specs.size() < o.limit; ++side) {
                        PlaceSpec c;
                        c.id = 506;
                        c.x = side ? x1 - 27 : x0 + 27;
                        c.y = y1 - 13;
                        c.flipX = side == 1;
                        c.noTouch = true;
                        res.specs.push_back(c);
                        res.styleOf.push_back(0);
                        res.roleOf.push_back(12);
                    }
                }
            }
        }

        // The structure's own spikes: a no-touch deco copy of each (the original gets hidden), so they take the colours
        // and the spike glow like the rest.
        if (glowLayer) {
            for (auto const& sp : o.spikes) {
                if (res.specs.size() >= o.limit) break;
                PlaceSpec c = sp;
                if (bigSpike(sp.id, sp.scaleY)) {
                    c.scaleX *= o.spikeSelfSx;
                    c.scaleY *= o.spikeSelfSy;
                }
                c.noTouch = true;
                c.color = c.detailColor = 0;
                res.specs.push_back(c);
                res.styleOf.push_back(0);
                res.roleOf.push_back(7);
                res.spikesCopied++;
            }
        }

        // Glow layer: one glow per kind of part, a different one for each where the styles have several, taken from
        // the glow the creators put on that part (the most used one), or the player's glows.json, where a part can
        // have a stack (a bright core and a wide halo on the same spot, a doubled spike glow...).
        if (glowLayer) {
            struct GlowSet {
                std::vector<MotifPiece> pieces;
                int style = 0;
            };
            std::set<int> usedGlow;
            auto glowFor = [&](std::string const& key, std::vector<std::pair<MotifSet const*, int>> const& sets, bool centreAlong)
                -> std::optional<GlowSet> {
                if (auto u = o.userGlows.find(key); u != o.userGlows.end()) {
                    if (u->second.empty()) return std::nullopt; // [] in glows.json: no glow on this part
                    return GlowSet { u->second, 0 };
                }
                struct Cand {
                    MotifPiece piece;
                    int style = 0;
                    double weight = 0;
                };
                std::map<std::string, Cand> cands;
                for (auto const& [set, style] : sets) {
                    double total = 0;
                    for (auto const& m : set->motifs) total += m.count;
                    if (total <= 0) continue;
                    for (auto const& m : set->motifs) {
                        for (auto const& p : m.pieces) {
                            if (o.pieceKind(p.id) != 2) continue;
                            MotifPiece q = p;
                            if (centreAlong) q.u = 0;
                            char buf[128];
                            std::snprintf(buf, sizeof buf, "%d|%.0f|%.0f|%.0f|%.1f|%.1f|%d%d", q.id, q.u, q.v, norm360(q.rot), q.sx, q.sy,
                                q.fx ? 1 : 0, q.fy ? 1 : 0);
                            auto& c = cands[std::string(buf)];
                            if (!c.piece.id) {
                                c.piece = q;
                                c.style = style;
                            }
                            c.weight += m.count / total;
                        }
                    }
                }
                Cand const* best = nullptr;
                Cand const* bestNew = nullptr;
                for (auto const& [_, c] : cands) {
                    if (!best || c.weight > best->weight) best = &c;
                    if (!usedGlow.contains(c.piece.id) && (!bestNew || c.weight > bestNew->weight)) bestNew = &c;
                }
                if (bestNew) best = bestNew;
                if (!best) return std::nullopt;
                usedGlow.insert(best->piece.id);
                return GlowSet { { best->piece }, best->style };
            };
            auto putGlow = [&](MotifPiece const& p, int style, double x, double y, double rot, bool fx, bool fy, double scale = 1, double scaleY = -1) {
                if (res.specs.size() >= o.limit) {
                    res.truncated = true;
                    return;
                }
                PlaceSpec spec;
                spec.id = p.id;
                spec.x = x;
                spec.y = y;
                spec.rotation = norm360(rot);
                spec.scaleX = p.sx * scale;
                spec.scaleY = p.sy * (scaleY < 0 ? scale : scaleY);
                spec.flipX = fx;
                spec.flipY = fy;
                spec.color = p.color;
                spec.detailColor = p.detail;
                spec.noTouch = p.noTouch || p.asDetail;
                if (p.hasZOrder) {
                    spec.zOrder = p.zOrder;
                    spec.hasZOrder = true;
                }
                res.specs.push_back(std::move(spec));
                res.styleOf.push_back(style);
                res.roleOf.push_back(p.asDetail ? 13 : p.hot ? 9 : 3);
                res.glowsPlaced++;
            };
            // A stack in a frame (edges / corners): u along, v outward.
            auto putFramed = [&](GlowSet const& g, double ax, double ay, Frame const& f) {
                for (auto const& p : g.pieces) {
                    putGlow(p, g.style, ax + p.u * f.tx + p.v * f.nx, ay + p.u * f.ty + p.v * f.ny, f.base + p.rot, p.fx, p.fy);
                }
            };
            auto setsOf = [&](MotifSet Style::*part) {
                std::vector<std::pair<MotifSet const*, int>> v;
                for (int i = 0; i < static_cast<int>(styles.size()); ++i) v.push_back({ &(styles[i]->*part), i });
                return v;
            };
            if (o.edges) {
                char const* keys[3] = { "top", "side", "bottom" };
                MotifSet Style::*parts[3] = { &Style::top, &Style::side, &Style::bottom };
                std::optional<GlowSet> g[3];
                for (int k = 0; k < 3; ++k) {
                    g[k] = glowFor(keys[k], setsOf(parts[k]), true);
                    if (g[k]) res.glowOf[keys[k]] = g[k]->pieces[0].id;
                }
                for (int s = 0; s < 4; ++s) {
                    auto const& gl = g[s == 0 ? 0 : s == 2 ? 2 : 1];
                    if (!gl) continue;
                    auto const& f = kFrames[s];
                    int const nx = static_cast<int>(f.nx), ny = static_cast<int>(f.ny);
                    int const tx = static_cast<int>(f.tx), ty = static_cast<int>(f.ty);
                    GlowSet perCell { {}, gl->style }, band { {}, gl->style };
                    // a small body (1-2 blocks) gets only the first glow of the stack (the rim): a deeper wash on top
                    // of it fills the whole block
                    for (auto const& p : gl->pieces) {
                        (p.band ? band : perCell).pieces.push_back(p);
                        if (cells.size() < 3) break;
                    }
                    auto exposed = [&](int x, int y) {
                        return solids.has(x, y) && !solids.has(x + nx, y + ny) && !slopeCells.has(x + nx, y + ny);
                    };
                    for (auto const& [cx, cy] : cells) {
                        if (!exposed(cx, cy)) continue;
                        if (!perCell.pieces.empty()) putFramed(perCell, centerOf(cx) + nx * kHalf, centerOf(cy) + ny * kHalf, f);
                        // A band: one piece per run of exposed edge, stretched to the run's length (no gaps between cells).
                        if (band.pieces.empty() || exposed(cx - tx, cy - ty)) continue;
                        int n = 0;
                        for (int x = cx, y = cy; exposed(x, y); x += tx, y += ty) ++n;
                        double const mx = centerOf(cx) + tx * kGrid * (n - 1) / 2.0 + nx * kHalf;
                        double const my = centerOf(cy) + ty * kGrid * (n - 1) / 2.0 + ny * kHalf;
                        for (auto p : band.pieces) {
                            double const w = o.spriteLength ? std::max(1.0, o.spriteLength(p.id)) : kGrid;
                            p.sx = n * kGrid / w;
                            p.u = 0;
                            GlowSet one { { p }, band.style };
                            putFramed(one, mx, my, f);
                        }
                    }
                }
            }
            if (o.corners && cells.size() >= 3) {
                if (auto gl = glowFor("corner", setsOf(&Style::corner), false)) {
                    res.glowOf["corner"] = gl->pieces[0].id;
                    for (auto const& [cx, cy] : cells) {
                        for (int c = 0; c < 4; ++c) {
                            int ex = kCornerDir[c][0], ey = kCornerDir[c][1];
                            if (solids.has(cx + ex, cy) || solids.has(cx, cy + ey) || solids.has(cx + ex, cy + ey)) continue;
                            if (slopeCells.has(cx + ex, cy) || slopeCells.has(cx, cy + ey) || slopeCells.has(cx + ex, cy + ey)) continue;
                            putFramed(*gl, centerOf(cx) + ex * kHalf, centerOf(cy) + ey * kHalf, kFrames[c]);
                        }
                    }
                }
            }
            if (o.shapes) {
                std::map<std::string, std::optional<GlowSet>> perShape;
                std::optional<GlowSet> featureGlow;
                bool featureLooked = false;
                for (auto const& a : anchors) {
                    if (detailOfBlocks(a, solids)) continue;
                    // A feature (eye) gets the "feature" stack: its own glow, the only round glow on the piece.
                    if (isFeature(a)) {
                        if (!featureLooked) {
                            featureLooked = true;
                            if (auto u = o.userGlows.find("feature"); u != o.userGlows.end() && !u->second.empty()) {
                                featureGlow = GlowSet { u->second, 0 };
                                res.glowOf["feature"] = u->second[0].id;
                            }
                        }
                        if (featureGlow) {
                            // Eyes: offsets in screen terms, u towards the body's middle, v up (not turned with the eye,
                            // so both eyes move the same way, mirrored).
                            double sumX = 0;
                            for (auto const& [cx, cy] : cells) sumX += centerOf(cx);
                            double const midX = cells.empty() ? a.x : sumX / cells.size();
                            double const toMid = a.x < midX - 0.5 ? 1 : a.x > midX + 0.5 ? -1 : 0;
                            for (auto const& p : featureGlow->pieces) {
                                putGlow(p, featureGlow->style, a.x + p.u * toMid, a.y + p.v, p.rot, p.fx, p.fy);
                            }
                            continue;
                        }
                    }
                    auto it = perShape.find(a.shape);
                    if (it == perShape.end()) {
                        std::vector<std::pair<MotifSet const*, int>> sets;
                        for (int i = 0; i < static_cast<int>(styles.size()); ++i) {
                            if (auto f = styles[i]->shapes.find(a.shape); f != styles[i]->shapes.end()) sets.push_back({ &f->second, i });
                        }
                        // a slope the player's glows don't name gets their small inside slope glow, not a style's big one
                        auto g = glowFor(a.shape, sets, false);
                        if (!o.userGlows.count(a.shape) && a.shape.rfind("slope", 0) == 0) {
                            if (auto u = o.userGlows.find("slope 30x30"); u != o.userGlows.end())
                                g = u->second.empty() ? std::nullopt : std::optional<GlowSet>(GlowSet { u->second, 0 });
                        }
                        it = perShape.emplace(a.shape, g).first;
                        if (it->second) res.glowOf[a.shape] = it->second->pieces[0].id;
                    }
                    if (!it->second) continue;
                    for (auto const& p : it->second->pieces) {
                        double x, y;
                        toWorld(a, p.u, p.v, x, y);
                        double rot = p.rot;
                        bool fx = p.fx, fy = p.fy;
                        throughFlips(a, rot, fx, fy);
                        putGlow(p, it->second->style, x, y, a.rot + rot, fx, fy);
                    }
                }
            }
            // Spikes in the details get the player's "spike" glow stack on themselves (turned, flipped, scaled with them).
            if (o.isSpike) {
                if (auto g = o.userGlows.find("spike"); g != o.userGlows.end()) {
                    size_t const n = res.specs.size();
                    for (size_t i = 0; i < n; ++i) {
                        if ((res.roleOf[i] != 1 && res.roleOf[i] != 7) || !o.isSpike(res.specs[i].id)) continue;
                        // a style's little spike off the body (a corner motif) is left out later: no glow for it either
                        if (res.roleOf[i] == 1 && !solids.has(cellOf(res.specs[i].x), cellOf(res.specs[i].y))) continue;
                        auto const sp = res.specs[i];
                        double const r = sp.rotation * 3.14159265358979 / 180.0;
                        bool const big = bigSpike(sp.id, sp.scaleY);
                        // A small spike gets the motif's glow shrunk to its height (the motif's own width ratio kept).
                        double k = 1;
                        if (!big && o.spriteHeight && o.spikeSeenId > 0) {
                            double const ref = o.spriteHeight(o.spikeSeenId) * std::fabs(o.spikeSelfSy);
                            if (ref > 0) k = o.spriteHeight(sp.id) * std::fabs(sp.scaleY) / ref;
                        }
                        double const gsx = big ? sp.scaleX : o.spikeSelfSx * k * (sp.scaleX < 0 ? -1 : 1);
                        double const gsy = big ? sp.scaleY : o.spikeSelfSy * k;
                        for (auto const& p : g->second) {
                            if (!big && (p.asDetail || std::fabs(p.u) > 3)) continue; // small spike: centred glow only
                            double const u = (sp.flipX ? -p.u : p.u) * gsx, v = (sp.flipY ? -p.v : p.v) * gsy;
                            putGlow(p, res.styleOf[i], sp.x + u * std::cos(r) + v * std::sin(r), sp.y - u * std::sin(r) + v * std::cos(r),
                                sp.rotation + p.rot, sp.flipX != p.fx, sp.flipY != p.fy, gsx, gsy);
                            res.glowOf["spike"] = p.id;
                        }
                    }
                }
            }
        }

        // Structure bounds (blocks and shapes), for beams and the mirror.
        double bx0 = 1e18, bx1 = -1e18, by0 = 1e18, by1 = -1e18;
        for (auto const& [cx, cy] : cells) {
            bx0 = std::min(bx0, cx * kGrid);
            bx1 = std::max(bx1, cx * kGrid + kGrid);
            by0 = std::min(by0, cy * kGrid);
            by1 = std::max(by1, cy * kGrid + kGrid);
        }
        for (auto const& a : anchors) {
            if (detailOfBlocks(a, solids)) continue;
            double const r = std::max(a.hw, a.hh);
            bool const turned = std::fmod(std::fabs(a.rot), 180.0) > 45 && std::fmod(std::fabs(a.rot), 180.0) < 135;
            double const hw = turned ? a.hh : a.hw, hh = turned ? a.hw : a.hh;
            (void)r;
            bx0 = std::min(bx0, a.x - hw);
            bx1 = std::max(bx1, a.x + hw);
            by0 = std::min(by0, a.y - hh);
            by1 = std::max(by1, a.y + hh);
        }
        bool const haveBounds = bx0 < bx1 && by0 < by1;

        // Beams: only across eyes (features) - thin vertical lines inside each eye, spaced evenly from its middle
        // out, as tall as the eye. Never behind the whole structure (they showed up behind spikes on short towers).
        if (glowLayer && o.beams && o.beamId > 0) {
            double const len = o.spriteLength ? std::max(1.0, o.spriteLength(o.beamId)) : 30.0;
            for (auto const& a : anchors) {
                if (!isFeature(a)) continue;
                bool const turned = std::fmod(std::fabs(a.rot), 180.0) > 45 && std::fmod(std::fabs(a.rot), 180.0) < 135;
                double const hw = turned ? a.hh : a.hw, hh = turned ? a.hw : a.hh;
                int const n = static_cast<int>(std::floor((hw - 1) / o.beamStep));
                for (int k = -n; k <= n; ++k) {
                    if (res.specs.size() >= o.limit) break;
                    PlaceSpec spec;
                    spec.id = o.beamId;
                    spec.x = a.x + k * o.beamStep;
                    spec.y = a.y;
                    spec.rotation = 90;
                    spec.scaleX = spec.scaleY = std::round(2 * hh / len * 100) / 100;
                    res.specs.push_back(spec);
                    res.styleOf.push_back(0);
                    res.roleOf.push_back(6);
                    res.beamsPlaced++;
                }
            }
        }

        // Layers: fill, outlines, details, glow - and only glow outside the structure. Outlines and details sit on
        // the grid: positions on o.snapStep, rotations on 90 degrees.
        if (o.layered && o.pieceKind) {
            auto inside = [&](double x, double y) {
                if (solids.has(cellOf(x), cellOf(y))) return true;
                for (auto const& a : anchors) {
                    if (detailOfBlocks(a, solids)) continue;
                    double lx, ly;
                    toLocal(a, x - a.x, y - a.y, lx, ly);
                    if (std::fabs(lx) <= a.hw + 2 && std::fabs(ly) <= a.hh + 2) return true;
                }
                return false;
            };
            int b1 = 0, t1 = 0, t2 = 0;
            zLayerFromName("B1", b1);
            zLayerFromName("T1", t1);
            zLayerFromName("T2", t2);
            ApplyResult out;
            out.channels.clear();
            std::set<int> textureIds; // edge pieces turned into an inside texture (o.edgeToTexture)
            for (size_t i = 0; i < res.specs.size(); ++i) {
                auto spec = res.specs[i];
                int const role = res.roleOf[i];
                if (role == 0) {
                    spec.zLayer = b1;
                    spec.zOrder = 0;
                    spec.hasZOrder = true;
                }
                else if (role == 3 || role == 9) {
                    spec.zLayer = t2;
                    if (o.glowInside.count(spec.id)) {
                        int t4 = 0;
                        zLayerFromName("T4", t4);
                        spec.zLayer = t4; // the slope glow sits above everything
                    }
                    if (role == 9) {
                        spec.zOrder = 5; // the hot core over the coloured glow
                        spec.hasZOrder = true;
                    }
                }
                else if (role == 7 || role == 10 || role == 11 || role == 12 || role == 13 || role == 14) {
                    spec.zLayer = t1;
                }
                else if (role == 8) {
                    spec.zLayer = b1;
                    spec.zOrder = 20; // above the body's fill and rings
                    spec.hasZOrder = true;
                }
                else if (role == 4 || role == 5) {
                    spec.zLayer = b1;
                    spec.zOrder = role == 4 ? 1 : 2; // the light rim under the dark inner panel
                    spec.hasZOrder = true;
                }
                else if (role == 6) {
                    spec.zLayer = b1;
                    spec.zOrder = 21; // eye beams: just over the eye's dark fill, under the eye glow
                    spec.hasZOrder = true;
                }
                else if (role == 1 && o.edgeToTexture.count(spec.id)) {
                    textureIds.insert(spec.id);
                    continue;
                }
                else if (role == 1) {
                    if (o.glowInside.count(spec.id)) {
                        continue; // the reference's slope glow (glow layer, every slope) replaces the style's copy
                    }
                    if (false) {
                        // move it 20 units into the body (along the slope's inner normal: down-right for a slope at
                        // rotation 0, through its flips and turn), then mirror it across its own line
                        double lx = 0.7071 * 20, ly = -0.7071 * 20;
                        if (spec.flipX) lx = -lx;
                        if (spec.flipY) ly = -ly;
                        double const rr = spec.rotation * 3.14159265358979 / 180.0;
                        spec.x += lx * std::cos(rr) + ly * std::sin(rr);
                        spec.y += -lx * std::sin(rr) + ly * std::cos(rr);
                        spec.rotation = norm360(spec.rotation + (spec.flipX ? -90 : 90));
                        spec.flipX = !spec.flipX;
                        // the slope glow sits above everything else (T4)
                        int t4 = 0;
                        zLayerFromName("T4", t4);
                        spec.zLayer = t4;
                        if (spec.color) out.channels.insert(spec.color);
                        out.specs.push_back(std::move(spec));
                        out.styleOf.push_back(res.styleOf[i]);
                        out.roleOf.push_back(3); // the glow colour: additive (blending)
                        continue;
                    }
                    int const kind = o.pieceKind(spec.id);
                    if (kind != 2 && o.snapStep > 0) {
                        spec.x = std::round(spec.x / o.snapStep) * o.snapStep;
                        spec.y = std::round(spec.y / o.snapStep) * o.snapStep;
                        spec.rotation = norm360(std::round(spec.rotation / 90.0) * 90.0);
                    }
                    if (kind != 2 && !inside(spec.x, spec.y)) {
                        res.droppedOutside++;
                        continue;
                    }
                    spec.zLayer = kind == 1 ? 0 : kind == 2 ? t2 : t1;
                }
                if (spec.color) out.channels.insert(spec.color);
                if (spec.detailColor) out.channels.insert(spec.detailColor);
                out.specs.push_back(std::move(spec));
                out.styleOf.push_back(res.styleOf[i]);
                out.roleOf.push_back(res.roleOf[i]);
            }
            // the edge pieces turned texture: a faint four-way rosette inside every block (at most 24 blocks)
            if (!textureIds.empty()) {
                int const tid = *textureIds.begin();
                size_t n = 0;
                for (auto const& [cx, cy] : cells) {
                    // a monster gets only a few, spread out (every third block, at most 4); otherwise up to 24
                    if (monster && (((cx + cy) % 3 + 3) % 3 != 0 || n >= 4)) continue;
                    if (!monster && ((cx + cy) % 2 + 2) % 2 != 0) continue; // structures: every other block
                    if (++n > 24) break;
                    for (int r = 0; r < 360; r += 90) {
                        double const a = r * 3.14159265358979 / 180.0;
                        PlaceSpec t;
                        t.id = tid;
                        t.x = centerOf(cx) + 7 * std::sin(a);
                        t.y = centerOf(cy) + 7 * std::cos(a);
                        t.rotation = r;
                        t.scaleX = t.scaleY = 0.5;
                        t.zLayer = b1;
                        t.zOrder = 5;
                        t.hasZOrder = true;
                        t.noTouch = true;
                        out.specs.push_back(t);
                        out.styleOf.push_back(0);
                        out.roleOf.push_back(18); // dimmed accent (the family's faint copy)
                    }
                }
            }
            res.specs = std::move(out.specs);
            res.styleOf = std::move(out.styleOf);
            res.roleOf = std::move(out.roleOf);
            res.channels = std::move(out.channels);
        }

        // Mirror: a left-right symmetric structure gets the left half's deco mirrored onto the right, so both sides
        // match exactly (pieces on the middle line stay as they are).
        if (o.mirror && haveBounds) {
            double const axis = (bx0 + bx1) / 2;
            int total = 0, matched = 0;
            for (auto const& [cx, cy] : cells) {
                ++total;
                double const mx = 2 * axis - centerOf(cx);
                if (solids.has(cellOf(mx), cy)) ++matched;
            }
            for (auto const& a : anchors) {
                if (detailOfBlocks(a, solids)) continue;
                ++total;
                for (auto const& b : anchors) {
                    if (b.shape == a.shape && std::fabs(b.x - (2 * axis - a.x)) < 2 && std::fabs(b.y - a.y) < 2) {
                        ++matched;
                        break;
                    }
                }
            }
            if (total > 1 && matched >= total * 0.9) {
                double const eps = 0.75;
                std::vector<PlaceSpec> specs;
                std::vector<int> styleOf;
                std::vector<uint8_t> roleOf;
                for (size_t i = 0; i < res.specs.size(); ++i) {
                    auto const& sp = res.specs[i];
                    if (sp.x > axis + eps) continue; // the right half comes from the mirror
                    specs.push_back(sp);
                    styleOf.push_back(res.styleOf[i]);
                    roleOf.push_back(res.roleOf[i]);
                    if (sp.x < axis - eps) {
                        PlaceSpec m = sp;
                        m.x = 2 * axis - sp.x;
                        m.flipX = !sp.flipX;
                        m.rotation = norm360(-sp.rotation);
                        specs.push_back(m);
                        styleOf.push_back(res.styleOf[i]);
                        roleOf.push_back(res.roleOf[i]);
                    }
                }
                res.specs = std::move(specs);
                res.styleOf = std::move(styleOf);
                res.roleOf = std::move(roleOf);
                res.mirrored = true;
                res.mirrorAxis = axis;
            }
        }
        return res;
    }
}
