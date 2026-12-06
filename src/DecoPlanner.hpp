#pragma once

#include "Types.hpp"

#include <cmath>
#include <cstdint>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace dm {
    // Which 30x30 grid cells the given solid hitboxes fill (a cell counts when at least 40% of it is covered).
    class SolidGrid {
    public:
        explicit SolidGrid(std::vector<Rect> const& solids);
        bool solid(int cx, int cy) const { return m_cells.contains({ cx, cy }); }
        std::set<std::pair<int, int>> const& cells() const { return m_cells; }
        static int cellOf(double v) { return static_cast<int>(std::floor(v / kGrid)); }
        static double centerOf(int c) { return c * kGrid + kGrid / 2.0; }

    private:
        std::set<std::pair<int, int>> m_cells;
    };

    // How every placed object should look (id aside).
    struct PieceLook {
        double scaleX = 1, scaleY = 1;
        bool flipX = false, flipY = false;
        int color = 0, detailColor = 0, zLayer = 0, zOrder = 0;
        bool hasZOrder = false;
        bool noTouch = false;
        std::vector<int> groups;
        PlaceSpec apply(int id, double x, double y, double rotation) const;
    };

    // ---- trace_edges: an object along every exposed side of the solid cells
    struct EdgeOptions {
        int objectId = 0;
        bool top = true, bottom = true, left = true, right = true;
        double offset = 0;          // how far outside the block's edge (negative = inside)
        double rotationOffset = 0;  // added to the side's rotation (top 0, right 90, bottom 180, left 270)
        int step = 1;               // every n-th exposed edge along a run
        int cornerObjectId = 0;     // optional piece on outer corners (rotation: top-right 0, then clockwise)
        double cornerRotationOffset = 0;
        PieceLook style;
    };
    std::vector<PlaceSpec> traceEdges(SolidGrid const& grid, EdgeOptions const& options);

    // ---- fill_area: a (jittered, thinned) grid of objects over an area
    enum class Where { Any, Empty, Solid, AboveSolid, BelowSolid };
    bool whereFromName(std::string const& name, Where& out);

    struct FillOptions {
        Rect area;
        std::vector<int> objectIds;     // picked at random per spot
        double spacingX = 30, spacingY = 30;
        double density = 1.0;           // 0..1: share of spots that get an object
        double jitter = 0.0;            // 0..1: random shift, as a share of the spacing
        Where where = Where::Any;
        double xOffset = 0, yOffset = 0;
        double rotation = 0;
        std::vector<double> rotationChoices; // if set, one is picked at random per object
        double rotationJitter = 0;      // +- degrees
        double scaleMin = 1, scaleMax = 1;
        uint32_t seed = 1;
        PieceLook style;
    };
    std::vector<PlaceSpec> fillArea(SolidGrid const& grid, FillOptions const& options, size_t limit);
}
