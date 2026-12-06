#include "DecoPlanner.hpp"

#include <algorithm>
#include <cmath>
#include <random>

namespace dm {
    SolidGrid::SolidGrid(std::vector<Rect> const& solids) {
        constexpr double kMinCover = 0.4 * kGrid * kGrid;
        for (auto const& r : solids) {
            if (!r.valid()) continue;
            int x0 = cellOf(r.minX + 0.01), x1 = cellOf(r.maxX - 0.01);
            int y0 = cellOf(r.minY + 0.01), y1 = cellOf(r.maxY - 0.01);
            // (guard against absurd sizes)
            if (x1 - x0 > 4000 || y1 - y0 > 4000) continue;
            for (int cx = x0; cx <= x1; ++cx) {
                for (int cy = y0; cy <= y1; ++cy) {
                    double ox = std::min(r.maxX, (cx + 1) * kGrid) - std::max(r.minX, cx * kGrid);
                    double oy = std::min(r.maxY, (cy + 1) * kGrid) - std::max(r.minY, cy * kGrid);
                    if (ox > 0 && oy > 0 && ox * oy >= kMinCover) m_cells.insert({ cx, cy });
                }
            }
        }
    }

    PlaceSpec PieceLook::apply(int id, double x, double y, double rotation) const {
        PlaceSpec p;
        p.id = id;
        p.x = x;
        p.y = y;
        p.rotation = rotation;
        p.scaleX = scaleX;
        p.scaleY = scaleY;
        p.flipX = flipX;
        p.flipY = flipY;
        p.color = color;
        p.detailColor = detailColor;
        p.zLayer = zLayer;
        p.zOrder = zOrder;
        p.hasZOrder = hasZOrder;
        p.noTouch = noTouch;
        p.groups = groups;
        return p;
    }

    std::vector<PlaceSpec> traceEdges(SolidGrid const& grid, EdgeOptions const& o) {
        std::vector<PlaceSpec> out;
        if (o.objectId <= 0) return out;
        int const step = std::max(1, o.step);
        double const half = kGrid / 2.0;

        struct Side {
            bool on;
            int dx, dy;     // neighbour that must be empty
            double rotation;
        };
        Side const sides[] = {
            { o.top, 0, 1, 0 }, { o.right, 1, 0, 90 }, { o.bottom, 0, -1, 180 }, { o.left, -1, 0, 270 },
        };

        for (auto const& side : sides) {
            if (!side.on) continue;
            // Walk exposed edges in order along the side's direction so "every n-th" is even along each run.
            std::vector<std::pair<int, int>> edges;
            for (auto const& [cx, cy] : grid.cells()) {
                if (!grid.solid(cx + side.dx, cy + side.dy)) edges.push_back({ cx, cy });
            }
            bool const horizontal = side.dy != 0; // top/bottom edges run along x
            std::sort(edges.begin(), edges.end(), [&](auto const& a, auto const& b) {
                return horizontal ? std::pair(a.second, a.first) < std::pair(b.second, b.first) : a < b;
            });
            int run = 0;
            std::pair<int, int> prev { 0, 0 };
            bool havePrev = false;
            for (auto const& e : edges) {
                bool contiguous = havePrev && (horizontal ? (e.second == prev.second && e.first == prev.first + 1)
                                                          : (e.first == prev.first && e.second == prev.second + 1));
                run = contiguous ? run + 1 : 0;
                prev = e;
                havePrev = true;
                if (run % step != 0) continue;
                double x = SolidGrid::centerOf(e.first) + side.dx * (half + o.offset);
                double y = SolidGrid::centerOf(e.second) + side.dy * (half + o.offset);
                out.push_back(o.style.apply(o.objectId, x, y, side.rotation + o.rotationOffset));
            }
        }

        if (o.cornerObjectId > 0) {
            // Outer corners: both neighbouring sides exposed and the diagonal empty.
            struct Corner {
                int dx, dy;
                double rotation;
            };
            Corner const corners[] = { { 1, 1, 0 }, { 1, -1, 90 }, { -1, -1, 180 }, { -1, 1, 270 } };
            for (auto const& [cx, cy] : grid.cells()) {
                for (auto const& c : corners) {
                    if (grid.solid(cx + c.dx, cy) || grid.solid(cx, cy + c.dy) || grid.solid(cx + c.dx, cy + c.dy)) continue;
                    double x = SolidGrid::centerOf(cx) + c.dx * (half + o.offset);
                    double y = SolidGrid::centerOf(cy) + c.dy * (half + o.offset);
                    out.push_back(o.style.apply(o.cornerObjectId, x, y, c.rotation + o.cornerRotationOffset));
                }
            }
        }
        return out;
    }

    bool whereFromName(std::string const& name, Where& out) {
        if (name == "any") out = Where::Any;
        else if (name == "empty") out = Where::Empty;
        else if (name == "solid") out = Where::Solid;
        else if (name == "above_solid") out = Where::AboveSolid;
        else if (name == "below_solid") out = Where::BelowSolid;
        else return false;
        return true;
    }

    std::vector<PlaceSpec> fillArea(SolidGrid const& grid, FillOptions const& o, size_t limit) {
        std::vector<PlaceSpec> out;
        if (o.objectIds.empty() || !o.area.valid()) return out;
        double const sx = std::max(1.0, o.spacingX), sy = std::max(1.0, o.spacingY);
        double const density = std::clamp(o.density, 0.0, 1.0);
        double const jitter = std::clamp(o.jitter, 0.0, 1.0);
        double const sMin = std::min(o.scaleMin, o.scaleMax), sMax = std::max(o.scaleMin, o.scaleMax);

        std::mt19937 rng(o.seed);
        std::uniform_real_distribution<double> unit(0.0, 1.0);

        for (double y = o.area.minY + sy / 2.0; y < o.area.maxY; y += sy) {
            for (double x = o.area.minX + sx / 2.0; x < o.area.maxX; x += sx) {
                // Draw every random number for every spot, so the same seed gives the same layout whatever
                // gets filtered out.
                double const keep = unit(rng);
                double const jx = (unit(rng) * 2 - 1) * jitter * sx / 2.0;
                double const jy = (unit(rng) * 2 - 1) * jitter * sy / 2.0;
                double const pick = unit(rng);
                double const rotPick = unit(rng);
                double const rotJ = (unit(rng) * 2 - 1) * o.rotationJitter;
                double const scalePick = unit(rng);

                int const cx = SolidGrid::cellOf(x), cy = SolidGrid::cellOf(y);
                bool ok = true;
                switch (o.where) {
                    case Where::Any: break;
                    case Where::Empty: ok = !grid.solid(cx, cy); break;
                    case Where::Solid: ok = grid.solid(cx, cy); break;
                    case Where::AboveSolid: ok = !grid.solid(cx, cy) && grid.solid(cx, cy - 1); break;
                    case Where::BelowSolid: ok = !grid.solid(cx, cy) && grid.solid(cx, cy + 1); break;
                }
                if (!ok || keep >= density) continue;

                int const id = o.objectIds[std::min(o.objectIds.size() - 1, static_cast<size_t>(pick * o.objectIds.size()))];
                double rotation = o.rotation;
                if (!o.rotationChoices.empty()) {
                    rotation = o.rotationChoices[std::min(o.rotationChoices.size() - 1, static_cast<size_t>(rotPick * o.rotationChoices.size()))];
                }
                rotation += rotJ;
                double const scale = sMin + (sMax - sMin) * scalePick;

                auto spec = o.style.apply(id, x + jx + o.xOffset, y + jy + o.yOffset, rotation);
                spec.scaleX *= scale;
                spec.scaleY *= scale;
                out.push_back(std::move(spec));
                if (out.size() >= limit) return out;
            }
        }
        return out;
    }
}
