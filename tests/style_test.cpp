// Native tests for learning a style from a level and decorating with it.
#include "LevelData.hpp"
#include "ObjectString.hpp"
#include "Style.hpp"

#include <cmath>
#include <cstdio>
#include <string>

using namespace dm;

namespace {
    int failures = 0;
    void expect(bool ok, char const* what) {
        std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
        if (!ok) ++failures;
    }
    bool close(double a, double b) { return std::fabs(a - b) < 0.11; }

    ObjInfo info(int id) {
        if (id == 1) return { Kind::Solid, 30, 30 };
        if (id == 899 || id == 1006 || id == 901) return { Kind::Trigger, 30, 30 };
        if (id == 500) return { Kind::Deco, 30, 6 };
        return { Kind::Deco, 30, 30 };
    }

    // A small level: a 6-block floor with the same two pieces on every top edge, one side piece, one corner piece,
    // a background piece, a colour header, a colour trigger near the start and a few animation triggers.
    std::string sampleLevel() {
        std::string s = "kS38,1_255_2_0_3_0_6_5_5_1_7_0.5|1_10_2_10_3_10_6_7|,kA2,0;";
        auto obj = [&](PlaceSpec p) { s += buildObjectString(p) + ";"; };
        for (int cx = 0; cx < 6; ++cx) {
            PlaceSpec block;
            block.id = 1;
            block.x = cx * 30 + 15;
            block.y = 105;
            obj(block);
            PlaceSpec line;
            line.id = 500;
            line.x = cx * 30 + 15;
            line.y = 122;
            line.color = 5;
            line.zLayer = 1;
            obj(line);
            PlaceSpec glow;
            glow.id = 600;
            glow.x = cx * 30 + 15;
            glow.y = 130;
            glow.scaleX = glow.scaleY = 1.5;
            glow.color = 7;
            obj(glow);
        }
        PlaceSpec side;
        side.id = 501;
        side.x = 183;
        side.y = 105;
        side.rotation = 90;
        obj(side);
        PlaceSpec corner;
        corner.id = 700;
        corner.x = 185;
        corner.y = 125;
        obj(corner);
        PlaceSpec bg;
        bg.id = 800;
        bg.x = 600;
        bg.y = 400;
        bg.zLayer = -3;
        obj(bg);
        s += "1,899,2,30,3,300,23,7,7,0,8,128,9,255,10,0;";                       // colour 7 becomes blue at the start
        s += "1,1006,2,300,3,300,45,0,46,0.05,47,0,7,255,8,0,9,0,23,5;";           // hard flash
        s += "1,1006,2,360,3,300,45,0,46,0.05,47,0,7,255,8,0,9,0,23,5;";
        s += "1,901,2,400,3,300,28,0,29,30,10,1,30,1,51,3;";                       // move up 30 over 1s, ease in out
        return s;
    }

    Style manualStyle() {
        Style s;
        s.name = "manual";
        MotifPiece p;
        p.id = 501;
        p.u = 0;
        p.v = 3;
        p.rot = 0;
        Motif m;
        m.pieces = { p };
        s.side.motifs = { m };
        s.side.anchorsSeen = s.side.anchorsDecorated = 10;
        MotifPiece c;
        c.id = 700;
        c.u = 5;
        c.v = 5;
        Motif cm;
        cm.pieces = { c };
        s.corner.motifs = { cm };
        s.corner.anchorsSeen = s.corner.anchorsDecorated = 4;
        return s;
    }
}

int main() {
    auto level = parseLevelString(sampleLevel());
    expect(level.objects.size() == 6 * 3 + 3 + 4 && level.colors.size() == 2, "the level string parses (objects and colour header)");
    expect(level.objects.back().trigger.contains(28), "trigger objects keep all their settings");

    auto style = learnStyle(level, info, "Sample", { "test", "clean" });
    std::printf("\nlearned: top %zu motifs (rate %.2f), side %zu, corner %zu, background %zu\n", style.top.motifs.size(),
        style.top.rate(), style.side.motifs.size(), style.corner.motifs.size(), style.background.motifs.size());

    // ---- learning
    expect(!style.top.motifs.empty() && style.top.motifs[0].count == 6 && style.top.motifs[0].pieces.size() == 2,
        "the repeated top-edge pattern is one motif seen 6 times, with both pieces");
    bool linePiece = false, glowPiece = false;
    for (auto const& p : style.top.motifs[0].pieces) {
        if (p.id == 500 && close(p.u, 0) && close(p.v, 2) && p.color == 5 && p.zLayer == 1) linePiece = true;
        if (p.id == 600 && close(p.v, 10) && close(p.sx, 1.5)) glowPiece = true;
    }
    expect(linePiece && glowPiece, "pieces keep their offset from the edge, colour, layer and scale");
    expect(style.top.anchorsSeen == 6 && style.top.anchorsDecorated == 6, "every top edge was decorated (rate 1)");
    expect(style.side.motifs.size() == 1 && close(style.side.motifs[0].pieces[0].v, 3) && close(style.side.motifs[0].pieces[0].rot, 0),
        "the side piece is stored relative to its edge (rotation 90 on a right edge = 0)");
    expect(style.corner.motifs.size() == 1 && close(style.corner.motifs[0].pieces[0].u, 5) && close(style.corner.motifs[0].pieces[0].v, 5),
        "the corner piece is stored relative to the corner");
    expect(style.background.motifs.size() == 1 && style.background.motifs[0].pieces[0].zLayer == -3, "the far-away piece is a background patch");

    bool blue = false;
    for (auto const& c : style.palette) {
        if (c.channel == 7 && c.b == 255 && c.g == 128) blue = true;
    }
    expect(blue, "a colour trigger at the start overrides the header colour in the palette");
    expect(style.animation["pulse"]["count"].asInt().unwrapOr(0) == 2 &&
           style.animation["pulse"]["fade_in_hold_fade_out"][0][0].asString().unwrapOr("") == "0/0.05/0",
        "pulse habits: count and the usual fade timing");
    expect(style.animation["pulse"]["spacing_units"][0][0].asInt().unwrapOr(0) == 60, "pulse rhythm in level units");
    expect(style.animation["move"]["easing"][0][0].asString().unwrapOr("") == "ease in out", "move easing");

    // ---- saving and loading
    auto json = styleToJson(style);
    Style back;
    expect(styleFromJson(json, back) && back.top.motifs.size() == style.top.motifs.size() &&
           back.top.motifs[0].count == 6 && back.palette.size() == style.palette.size() && back.tags.size() == 2,
        "a style survives saving and loading");
    auto summary = styleSummary(style, [](int id) { return "spr_" + std::to_string(id); });
    expect(summary["palette"].size() >= 1 && summary["example_motifs"]["top_edges"].size() == 1 &&
           summary["pieces_by_role"]["edges"]["pieces"][0]["sprite"].isString(),
        "the summary has the palette, sprite names and example motifs");

    // ---- decorating new blocks with it
    {
        CellSet target;
        for (int cx = 20; cx < 24; ++cx) target.add(cx, 10); // a 4-block ledge, top at y = 330
        ApplyOptions o;
        o.corners = o.background = false;
        auto r = applyStyles({ &style }, target, {}, o);
        int lines = 0;
        bool placedRight = true;
        for (auto const& p : r.specs) {
            if (p.id == 500) {
                ++lines;
                placedRight = placedRight && close(p.y, 332) && close(std::fmod(p.x - 15, 30), 0) && p.color == 5;
            }
        }
        std::printf("\napplied to a 4-block ledge: %zu pieces, %d edges\n", r.specs.size(), r.edgesDecorated);
        expect(lines == 4 && placedRight, "the learned top motif goes on every edge of the new ledge, 2 units above it");
        expect(r.channels.contains(5) && r.channels.contains(7), "it reports the colour channels it used (for the palette)");
    }
    {
        Style manual = manualStyle();
        CellSet target;
        target.add(0, 0); // a single block at (15, 15)
        ApplyOptions o;
        o.edges = true;
        o.corners = true;
        o.background = false;
        auto r = applyStyles({ &manual }, target, {}, o);
        bool left = false, right = false, top = false, corners = 0;
        int cornerCount = 0;
        for (auto const& p : r.specs) {
            if (p.id == 501 && close(p.x, -3) && close(p.y, 15) && close(p.rotation, 270)) left = true;
            if (p.id == 501 && close(p.x, 33) && close(p.y, 15) && close(p.rotation, 90)) right = true;
            if (p.id == 501 && close(p.y, 33)) top = true;
            if (p.id == 700) ++cornerCount;
        }
        (void)corners;
        expect(left && right, "a side motif turns to fit the left side (270) and the right side (90)");
        expect(!top, "side motifs stay off top edges");
        expect(cornerCount == 4, "a lone block gets all four outer corners");
        bool trCorner = false;
        for (auto const& p : r.specs) {
            if (p.id == 700 && close(p.x, 35) && close(p.y, 35)) trCorner = true;
        }
        expect(trCorner, "the top-right corner piece sits 5,5 out from the corner");
    }
    {
        CellSet target;
        target.add(0, 0);
        ApplyOptions o;
        o.edges = o.corners = false;
        o.background = true;
        o.area = { 0, 90, 900, 900 };
        o.density = 3;
        o.limit = 5;
        auto r = applyStyles({ &style }, target, {}, o);
        std::printf("\nbackground: rate %.3f (%d of %d), %zu pieces from %d patches\n", style.background.rate(),
            style.background.anchorsDecorated, style.background.anchorsSeen, r.specs.size(), r.patchesDecorated);
        expect(r.specs.size() == 5 && r.truncated, "the object limit stops it and says so");
    }

    std::printf("\n%s (%d failures)\n", failures ? "TESTS FAILED" : "ALL TESTS PASSED", failures);
    return failures ? 1 : 0;
}
