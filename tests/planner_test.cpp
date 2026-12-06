// Native tests for the parts with no game code: object strings, the block grid, edge tracing, filling, base64.
#include "Base64.hpp"
#include "DecoPlanner.hpp"
#include "ObjectString.hpp"

#include <cmath>
#include <cstring>
#include <cstdio>
#include <map>
#include <set>

using namespace dm;

namespace {
    int failures = 0;
    void expect(bool ok, char const* what) {
        std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
        if (!ok) ++failures;
    }
    bool near(double a, double b) { return std::fabs(a - b) < 1e-6; }

    Rect block(int cx, int cy) { // a full block in grid cell (cx, cy)
        return { cx * 30.0, cy * 30.0, cx * 30.0 + 30.0, cy * 30.0 + 30.0 };
    }
}

int main() {
    // ---- object strings
    {
        PlaceSpec p;
        p.id = 1764;
        p.x = 105;
        p.y = 135.5;
        p.rotation = -90;
        p.scaleX = 0.5;
        p.scaleY = 0.5;
        p.flipX = true;
        p.color = 12;
        p.detailColor = 13;
        zLayerFromName("b2", p.zLayer);
        p.zOrder = 4;
        p.hasZOrder = true;
        p.groups = { 5, 9 };
        p.editorLayer = 2;
        auto s = buildObjectString(p);
        auto kv = parseObjectString(s);
        std::printf("\nobject string: %s\n", s.c_str());
        expect(kv[1] == "1764" && kv[2] == "105" && kv[3] == "135.5", "id and position are written the game's way");
        expect(kv[6] == "270", "rotation is kept between 0 and 360");
        expect(kv[4] == "1" && !kv.contains(5), "only the flips that are on are written");
        expect(kv[21] == "12" && kv[22] == "13" && kv[24] == "1" && kv[25] == "4", "colors, z layer and z order");
        expect(kv[57] == "5.9" && kv[20] == "2" && kv[128] == "0.5" && kv[129] == "0.5", "groups, editor layer, scale");

        PlaceSpec plain;
        plain.id = 1;
        plain.x = 15;
        plain.y = 105;
        expect(buildObjectString(plain) == "1,1,2,15,3,105", "defaults are left out entirely");
        expect(formatNumber(1.23456) == "1.235" && formatNumber(-0.0001) == "0" && formatNumber(30) == "30", "numbers");
        int z = 99;
        expect(zLayerFromName("T4", z) && z == 11 && zLayerName(-5) == "B5" && !zLayerFromName("T9", z), "z layer names");
    }

    // ---- the block grid
    {
        SolidGrid g({ block(3, 3), block(4, 3), { 150, 90, 165, 120 } /* half-width */, { 300, 90, 309, 99 } /* tiny */ });
        expect(g.solid(3, 3) && g.solid(4, 3), "full blocks fill their cells");
        expect(g.solid(5, 3), "a half block (50%) counts as solid");
        expect(!g.solid(10, 3), "a tiny piece (9%) doesn't");
        SolidGrid big({ { 0, 90, 90, 150 } }); // 3x2 scaled block
        expect(big.cells().size() == 6, "a scaled block fills every cell it covers");
    }

    // ---- trace_edges on a 3x2 rectangle of blocks
    {
        std::vector<Rect> solids;
        for (int x = 0; x < 3; ++x) for (int y = 3; y < 5; ++y) solids.push_back(block(x, y));
        SolidGrid g(solids);
        EdgeOptions o;
        o.objectId = 1764;
        auto all = traceEdges(g, o);
        std::map<double, int> byRotation;
        for (auto const& p : all) byRotation[p.rotation]++;
        std::printf("\ntrace_edges 3x2: %zu pieces (top %d, right %d, bottom %d, left %d)\n", all.size(), byRotation[0],
            byRotation[90], byRotation[180], byRotation[270]);
        expect(all.size() == 10 && byRotation[0] == 3 && byRotation[180] == 3 && byRotation[90] == 2 && byRotation[270] == 2,
            "one piece per exposed edge, rotated to its side");
        bool topPlaced = false;
        for (auto const& p : all) {
            if (p.rotation == 0 && near(p.x, 45) && near(p.y, 150)) topPlaced = true;
        }
        expect(topPlaced, "top edge pieces sit centred on the block's top edge");

        o.offset = 5;
        o.top = o.left = o.right = false;
        auto bottom = traceEdges(g, o);
        expect(bottom.size() == 3 && near(bottom[0].y, 85), "offset moves pieces outward (bottom: down)");

        EdgeOptions sparse;
        sparse.objectId = 1;
        sparse.left = sparse.right = sparse.bottom = false;
        sparse.step = 2;
        expect(traceEdges(g, sparse).size() == 2, "step 2 keeps every other edge along a run");

        EdgeOptions corners;
        corners.objectId = 1;
        corners.top = corners.bottom = corners.left = corners.right = false;
        corners.cornerObjectId = 7;
        auto c = traceEdges(g, corners);
        std::set<double> rots;
        for (auto const& p : c) rots.insert(p.rotation);
        expect(c.size() == 4 && rots.size() == 4, "four outer corners, each turned its own way");

        EdgeOptions styled;
        styled.objectId = 1;
        styled.style.color = 12;
        styled.style.zLayer = -3;
        styled.rotationOffset = 180;
        auto s = traceEdges(g, styled);
        expect(!s.empty() && s[0].color == 12 && s[0].zLayer == -3, "style carries over to every piece");
        bool flipped = false;
        for (auto const& p : s) if (near(p.rotation, 180) && p.y > 140) flipped = true;
        expect(flipped, "rotation_offset turns every piece");
    }

    // ---- fill_area
    {
        SolidGrid g({ block(2, 3), block(3, 3) });
        FillOptions o;
        o.area = { 0, 90, 300, 390 };
        o.objectIds = { 1, 2 };
        auto all = fillArea(g, o, 5000);
        expect(all.size() == 100, "a 10x10 area at spacing 30 gives 100 spots");

        o.where = Where::Empty;
        expect(fillArea(g, o, 5000).size() == 98, "where=empty skips the 2 block cells");
        o.where = Where::Solid;
        expect(fillArea(g, o, 5000).size() == 2, "where=solid keeps only them");
        o.where = Where::AboveSolid;
        auto above = fillArea(g, o, 5000);
        expect(above.size() == 2 && near(above[0].y, 135), "where=above_solid is the cell on top of each block");

        o.where = Where::Any;
        o.density = 0.5;
        o.seed = 7;
        auto a = fillArea(g, o, 5000);
        auto b = fillArea(g, o, 5000);
        bool same = a.size() == b.size();
        for (size_t i = 0; same && i < a.size(); ++i) same = a[i].x == b[i].x && a[i].id == b[i].id;
        std::printf("\nfill density 0.5: %zu of 100\n", a.size());
        expect(same && a.size() > 30 && a.size() < 70, "density thins it, and the same seed gives the same result");

        o.density = 1;
        o.jitter = 1;
        o.scaleMin = 0.5;
        o.scaleMax = 1.5;
        o.rotationChoices = { 0, 90, 180, 270 };
        auto j = fillArea(g, o, 5000);
        bool inRange = true, rotOk = true, idsOk = true;
        for (auto const& p : j) {
            inRange = inRange && p.scaleX >= 0.5 && p.scaleX <= 1.5;
            rotOk = rotOk && (p.rotation == 0 || p.rotation == 90 || p.rotation == 180 || p.rotation == 270);
            idsOk = idsOk && (p.id == 1 || p.id == 2);
        }
        expect(inRange && rotOk && idsOk, "random scale, rotation and object stay within what was asked");
        expect(fillArea(g, o, 10).size() == 10, "the limit is respected");
    }

    // ---- base64
    {
        auto enc = [](char const* s) { return base64Encode(reinterpret_cast<uint8_t const*>(s), std::strlen(s)); };
        expect(enc("") == "" && enc("f") == "Zg==" && enc("fo") == "Zm8=" && enc("foo") == "Zm9v" && enc("foobar") == "Zm9vYmFy",
            "base64 matches the standard test vectors");
    }

    std::printf("\n%s (%d failures)\n", failures ? "TESTS FAILED" : "ALL TESTS PASSED", failures);
    return failures ? 1 : 0;
}
