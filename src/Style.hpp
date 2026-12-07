#pragma once

#include "LevelData.hpp"
#include "Types.hpp"

#include <matjson.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

// Learning a decoration style from a finished level, and decorating with it.
//
// A style is a set of *motifs*: the actual groups of pieces a creator put on block tops, sides, bottoms and
// outer corners, on top of blocks, and in background patches, each stored relative to its anchor (so it can
// be stamped onto any block edge), with how often the creator repeated it and how often they left an edge bare.
// Plus the palette (each channel's colour early in the level), layer habits, and the creator's animation
// habits (pulse timings and rhythm, move/rotate/alpha/colour trigger settings).
namespace dm {
    enum class Kind : uint8_t { Solid, Hazard, Deco, Trigger, Other };

    struct ObjInfo {
        Kind kind = Kind::Other;
        double w = 30, h = 30; // unscaled size in level units
        bool slope = false;
        int defColor = 0, defDetail = 0; // channels used when the level sets none (e.g. 1004 Obj)
    };

    // A solid that isn't a whole grid block (a slope, half block, thin platform...): it's decorated as one object,
    // with motifs learned around solids of the same shape, stored in the object's own frame (its rotation and
    // flips undone) so they turn and flip with it.
    struct ShapeAnchor {
        std::string shape;      // e.g. "slope 30x30", "slope 60x30", "block 30x15"
        double x = 0, y = 0;    // centre
        double rot = 0;         // degrees clockwise
        bool fx = false, fy = false;
        double hw = 15, hh = 15; // half size (unrotated, scaled)
        int id = 0;             // the object (to copy a feature's own outline)
        double sx = 1, sy = 1;
    };
    // Whole blocks go on the 30-unit grid; everything else is a shape anchor.
    bool isGridBlock(bool slope, double w, double h);
    bool isStroke(bool slope, double w, double h); // a thin outline stroke (under 8 units), never a shape anchor
    std::string shapeKey(bool slope, double w, double h);
    using InfoFn = std::function<ObjInfo(int id)>;

    // Fast set of solid 30x30 cells.
    class CellSet {
    public:
        void add(int cx, int cy) { m_cells.insert(key(cx, cy)); }
        bool has(int cx, int cy) const { return m_cells.contains(key(cx, cy)); }
        size_t size() const { return m_cells.size(); }
        template <class Fn>
        void forEach(Fn&& fn) const {
            for (auto k : m_cells) fn(static_cast<int>(k >> 32), static_cast<int>(static_cast<int32_t>(k & 0xffffffff)));
        }
        // Cells covered >= 40% by these rectangles.
        static CellSet fromRects(std::vector<Rect> const& rects);

    private:
        static int64_t key(int cx, int cy) { return (static_cast<int64_t>(cx) << 32) | static_cast<uint32_t>(cy); }
        std::unordered_set<int64_t> m_cells;
    };

    struct MotifPiece {
        int id = 0;
        double u = 0, v = 0;  // along the edge / outward from it (or relative to a patch / cell centre)
        double rot = 0;       // relative to the anchor's rotation
        double sx = 1, sy = 1;
        bool fx = false, fy = false;
        int color = 0, detail = 0, zLayer = 0, zOrder = 0;
        bool hasZOrder = false;
        bool noTouch = false; // a solid/hazard the creator used as decoration
        bool hot = false;     // glows.json: a hot glow (the yellow-white core colour, not the glow colour)
        bool band = false;    // glows.json edges: one piece stretched along each whole run of edge (a continuous band)
        bool asDetail = false; // glows.json spike stack: a detail piece (no-touch, detail colour), not a glow
    };

    struct Motif {
        std::vector<MotifPiece> pieces;
        int count = 1;  // how often this pattern appeared
        int span = 1;   // how many 30-unit cells it covers along its edge (stamp every `span` edges)
    };

    struct MotifSet {
        std::vector<Motif> motifs; // most common first
        int anchorsSeen = 0;       // edges / corners / cells / patches that could have had decoration
        int anchorsDecorated = 0;  // ... and how many did
        double rate() const { return anchorsSeen ? double(anchorsDecorated) / anchorsSeen : 0; }
    };

    struct Style {
        std::string name;
        std::vector<std::string> tags;
        std::string description; // what the person said the style is ("hell", "clean glow, solid colours")
        std::string sourceLevel;
        std::string sourceFile;
        int objectCount = 0;
        std::vector<ColorChannel> palette; // effective colours (after colour triggers near the start)
        MotifSet top, side, bottom, corner, interior, background;
        std::map<std::string, MotifSet> shapes; // per shape key (slopes and other non-grid solids)
        // The piece the creator filled whole blocks with (centred, block-sized), and per shape (a slope-shaped fill,
        // in the shape's own frame). id 0 = none found.
        MotifPiece blockFill;
        std::map<std::string, MotifPiece> shapeFills;
        matjson::Value usage = matjson::Value::object();     // which objects / layers / colours each role uses
        matjson::Value animation = matjson::Value::object(); // trigger habits
    };

    // Learns a style from a parsed level. `info` tells which ids are blocks, hazards, decoration.
    Style learnStyle(LevelData const& level, InfoFn const& info, std::string name, std::vector<std::string> tags);

    matjson::Value styleToJson(Style const& style);
    bool styleFromJson(matjson::Value const& json, Style& out);

    // A readable digest for the AI: palette, the pieces each role uses (with sprite names), layers, rates,
    // animation habits, and a few example motifs.
    matjson::Value styleSummary(Style const& style, std::function<std::string(int)> const& spriteName, int examples = 3);

    // ---- decorating with one or more styles
    struct ApplyOptions {
        bool edges = true, corners = true, interior = false, background = true, shapes = true;
        double density = 1.0;   // scales how much gets decorated (1 = as much as the creator did)
        bool consistent = true; // one motif per part (top, sides, bottom, corners, each shape) across the target
        bool fill = true;       // first fill every block and slope with the style's fill piece, then the details
        // The player's own fills (fills.json): key "blocks" or a shape key. A colour / layer of 0 takes the style's.
        std::map<std::string, MotifPiece> userFills;
        // Layered: fill (B1), then outlines (default layer), details (T1), glow (T2), in that order; outlines and
        // details must sit inside the structure (only glow may spill past its edges). pieceKind: 0 detail,
        // 1 outline, 2 glow (from the sprite name).
        // In layered mode the motifs' own glow pieces are left out and a glow layer is added last, with a different
        // glow piece for each kind of part (top / side / bottom edges, outer corners, each slope shape), taken from
        // the glow the styles' creators used on that part. userGlows (glows.json) override it per part key.
        bool layered = true;
        std::function<int(int id)> pieceKind;
        std::map<std::string, std::vector<MotifPiece>> userGlows; // a list per part: stacked glows (core + halo)
        std::function<bool(int id)> isSpike; // details that get the "spike" glow (glows.json) on themselves
        double snapStep = 7.5; // outlines and details: positions on this grid, rotations on 90 degrees
        // Body bevel: the fill again, inset this far (units) from the body's outline, light then dark in turn: a thin
        // light line runs round the body just inside its edge (a carved panel).
        std::vector<double> insetDepths { 3, 6 };
        // Mirror: when the structure is left-right symmetric, decorate the left half and mirror it onto the right.
        bool mirror = true;
        // Beams: thin vertical lines behind the structure (B2), every beamStep units, as tall as it.
        bool beams = true;
        int beamId = 1754;
        double beamStep = 6;
        std::function<double(int id)> spriteLength; // a piece's unscaled width (for sizing beams)
        // The structure's own spikes: each gets a no-touch deco copy (the original is hidden) with the spike glow.
        std::vector<PlaceSpec> spikes;
        // The structure's outline strokes: those inside a feature (an eye's corner piece) are copied as its outline.
        std::vector<PlaceSpec> strokes;
        // Details inside the body from a reference: positions as fractions of the body's half size from its middle
        // (nx, ny in -1..1), size relative to the reference body (scaled to this one), turned freely (not snapped).
        struct InsideDetail {
            MotifPiece piece;
            double nx = 0, ny = 0;
            bool outline = false, glow = false;
        };
        std::vector<InsideDetail> inside;
        // Ornament templates from a reference: a creator's real pieces for one ornament (a sun, a medallion, a whole
        // box interior), u/v from the ornament's centre at the size it was built (w x h), with their own layer and
        // z order. color holds the tint: 1 accent (detail colour), 2 second accent (hot colour), 3 fill.
        // place: body (fills the body box), center, bottom_mid, top_mid, pair_upper / pair_lower (two, mirrored, in
        // the upper / lower corners), spike (on every spike, in the spike's own frame: v toward its tip).
        struct Ornament {
            std::string name, place;
            double w = 30, h = 30;
            std::vector<MotifPiece> pieces;
        };
        std::vector<Ornament> ornaments;
        // Layout by rules (reference "layout": "sections"): the creator's single ornaments ("units", u/v from the unit's
        // centre, color = tint 1 accent, 2 glow, 3 hot, 4 white, 5 own colour) placed per section of the body - a navy
        // part (chevrons on both walls evenly spaced, a crystal framed by crescents, stars, a dot row, glow) and a water
        // part (tiles, foam on top, spikes below, bubbles, a fish, glow, a seam where they meet).
        // Edge pieces the player wants as a texture instead (reference "edge_to_texture": ids): left off the edges and
        // laid inside every block as a faint four-way rosette (dimmed accent), behind the details.
        std::set<int> edgeToTexture;
        // The player says what it is: 1 a monster, 0 a structure, -1 decide from the shape (a body with eyes = monster).
        int monster = -1;
        // Slope outline pieces whose built-in glow should face inside (reference "glow_inside": ids): mirrored across
        // their own sloped line (turned 90 degrees and flipped).
        std::set<int> glowInside;
        std::string layout;
        std::map<std::string, std::vector<MotifPiece>> units;
        // Flat line shapes drawn on the body with 3D-line pieces (not 3D): mouth, core_frame, nose, forehead,
        // corner_brackets, corner_cuts. Sized to the body; mirrored with it.
        std::vector<std::string> drawShapes;
        // The spike motif's own spike size (glows.json "spike_self"): each spike copy is scaled by this.
        double spikeSelfSx = 1, spikeSelfSy = 1;
        // Only spikes about as tall as the motif's own (spikeSeenId) get the full motif; smaller ones get its centred
        // glow only, at their own width.
        int spikeSeenId = 0;
        std::function<double(int id)> spriteHeight;
        uint32_t seed = 1;
        Rect area;              // where background patches may go
        size_t limit = 3000;
    };

    struct ApplyResult {
        std::vector<PlaceSpec> specs;
        int edgesDecorated = 0, cornersDecorated = 0, cellsDecorated = 0, patchesDecorated = 0, shapesDecorated = 0;
        int blocksFilled = 0, shapesFilled = 0;
        std::set<std::string> shapesWithoutFill;
        std::set<std::string> shapesWithoutMotifs; // shapes in the target none of the styles has deco for
        std::set<int> channels; // colour channels the placed pieces use (to import the palette)
        std::vector<int> styleOf; // for each spec, which of the given styles it came from
        std::vector<uint8_t> roleOf; // for each spec: 0 fill, 1 detail (edges, corners, slopes, on blocks), 2 background, 3 glow,
                                 // 4 inset ring (light), 5 inset ring (dark), 6 beam, 7 the structure's spike (deco copy),
                                 // 8 a feature's fill (a shape inside the body: eyes), 9 hot glow (yellow-white core),
                                 // 10 a feature's outline (a copy of the player's own eye object), 11 a detail inside
                                 // the body (from a reference), 12 a line of a drawn shape, 13 a detail piece of the spike motif
        int droppedOutside = 0;      // details left out because they sat outside the structure
        int glowsPlaced = 0, ringsPlaced = 0, beamsPlaced = 0, spikesCopied = 0, features = 0;
        bool mirrored = false;
        double mirrorAxis = 0;
        std::map<std::string, int> glowOf; // which glow piece each part got
        bool truncated = false;
    };

    ApplyResult applyStyles(std::vector<Style const*> const& styles, CellSet const& solids, std::vector<ShapeAnchor> const& anchors,
        ApplyOptions const& options);
}
