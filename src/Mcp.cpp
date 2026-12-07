#include "Mcp.hpp"

#include <algorithm>
#include <cstdlib>

namespace dm {
    namespace {
        constexpr char const* kInstructions =
            "Deco MCP drives the Geometry Dash level editor that is open on this computer, for decorating.\n"
            "Coordinates are level units: one grid block is 30 units, x grows to the right, y grows upward, and the "
            "top of the ground is at y = 90 (so the first row of blocks is centred at y = 105). Rotation is in "
            "degrees, clockwise. Full blocks sit on a 30-unit grid with centres at 15 + 30n.\n"
            "Good workflow: (1) get_editor_state, which includes a screenshot of the editor view, to see the level and "
            "what is selected; (2) get_objects on the selection or view to read the structure (each object has an "
            "id, its sprite name, kind solid/hazard/deco, position and colors); (3) search_objects to find decoration "
            "pieces by words in their sprite names, e.g. glow, line, outline, cloud, chain, gear, spike, grass, "
            "pillar, ball; (4) add decoration with trace_edges (an object along every exposed side of the selected "
            "blocks), fill_area (a grid or scatter of objects over an area) or place_objects (exact objects); "
            "(5) call screenshot to check the result, and undo to take back the last batch.\n"
            "Every call that adds or removes objects is one undo step (Ctrl+Z in the editor) and selects what it "
            "added, so the player can review it. Prefer kind 'deco' objects: solids and hazards change gameplay. "
            "Keep to a few color channels: set them with set_color_channel and give objects color / detail_color; "
            "channels 1-999 are free to use (check get_color_channels first so you don't overwrite ones the level "
            "already uses). Use z_layer B1-B5 to put decoration behind blocks and T1-T4 in front. The player sees "
            "every change live, so work in small batches and look at a screenshot between steps.\n"
            "Style library: decoration styles learned from real, well-decorated levels, each tagged with themes "
            "(hell, space, water, clean...). When the player asks for a look or a theme (\"hell themed deco for this "
            "part\"), call list_styles, choose the styles whose tags and description fit (mixing two or three styles "
            "of the same theme reads less machine-made than one), select or pick the blocks, and call "
            "decorate_with_style. It stamps those creators' real motifs (what they put on block tops, sides, bottoms "
            "and outer corners, plus background pieces) with their spacing and how much they left bare, and brings "
            "their colours into free channels. Then look at a screenshot: change density (0.5 sparse, 1 like the "
            "creator, 1.5 busy), turn parts on or off, or undo and try another seed. get_style shows a style's "
            "palette, the pieces it uses (with sprite names), its layers and the creator's animation habits (pulse "
            "fade timings and rhythm, move distances and easing, rotate speeds); match those when you add pieces "
            "by hand, so everything belongs together. To add styles: open_styles_folder, then learn_style.";

        // Properties every placing tool takes for how its objects look.
        constexpr char const* kStyleProperties = R"({
            "scale": {"type": "number", "description": "Uniform scale (1 = normal)."},
            "scale_x": {"type": "number", "description": "Horizontal scale; overrides scale."},
            "scale_y": {"type": "number", "description": "Vertical scale; overrides scale."},
            "flip_x": {"type": "boolean"},
            "flip_y": {"type": "boolean"},
            "no_touch": {"type": "boolean", "description": "No collision: lets solid blocks and spikes be used as decoration."},
            "color": {"type": "integer", "description": "Main color channel (1-999, or 1000 BG, 1001 G1, 1002 Line, 1004 Obj, 1009 G2, 1013 MG, 1014 MG2). Omit for the object's default."},
            "detail_color": {"type": "integer", "description": "Detail (second) color channel. Omit for the object's default."},
            "z_layer": {"type": "string", "enum": ["B5", "B4", "B3", "B2", "B1", "default", "T1", "T2", "T3", "T4"], "description": "B layers are behind the blocks, T layers in front."},
            "z_order": {"type": "integer", "description": "Draw order within the layer (higher = in front)."},
            "groups": {"type": "array", "items": {"type": "integer"}, "description": "Group IDs to put the objects in (for triggers to move/animate them later)."}
        })";

        constexpr char const* kAreaSchema = R"({
            "type": "object",
            "description": "A rectangle in level coordinates.",
            "properties": {"x1": {"type": "number"}, "y1": {"type": "number"}, "x2": {"type": "number"}, "y2": {"type": "number"}},
            "required": ["x1", "y1", "x2", "y2"]
        })";

        constexpr char const* kTools = R"([
          {
            "name": "get_editor_state",
            "title": "Look at the editor",
            "description": "What the editor shows right now: level name, object count, the visible area in level coordinates, the current editor layer, how many objects are selected and their bounding box, whether a playtest is running. Includes a screenshot of the editor view (without the editor's buttons) unless screenshot is false.",
            "inputSchema": {"type": "object", "properties": {"screenshot": {"type": "boolean", "description": "Include a picture of the editor view (default true)."}}},
            "annotations": {"readOnlyHint": true}
          },
          {
            "name": "screenshot",
            "title": "Screenshot the editor",
            "description": "A picture of the editor (without its buttons), as the player sees it. By default the current view. area: frame exactly that area, large (a structure, one block), then the camera goes back. uids: only those objects (framed on them), to look at pieces one by one; context=true shows the rest faded behind them.",
            "inputSchema": {"type": "object", "properties": {
              "area": "$AREA",
              "uids": {"type": "array", "items": {"type": "integer"}, "description": "Show only these objects (from get_objects or a placing call)."},
              "context": {"type": "boolean", "description": "With uids: the rest of the level faded behind them instead of hidden."},
              "width": {"type": "integer", "description": "Picture width in pixels (default 1280, 320-2048)."}
            }},
            "annotations": {"readOnlyHint": true}
          },
          {
            "name": "get_objects",
            "title": "Read objects",
            "description": "Objects in the selection, the visible view, or an area: uid, object id, sprite name, kind (solid, hazard, deco, trigger, other), position, size, rotation, scale, flips, color channels, z layer/order, groups and editor layer.",
            "inputSchema": {"type": "object", "properties": {
              "source": {"type": "string", "enum": ["selection", "view", "area"], "description": "Default: selection."},
              "area": "$AREA",
              "include_triggers": {"type": "boolean", "description": "Default false."},
              "limit": {"type": "integer", "description": "Most objects to return (default 300, max 2000)."}
            }},
            "annotations": {"readOnlyHint": true}
          },
          {
            "name": "search_objects",
            "title": "Find objects to place",
            "description": "Search the game's object list by words in the sprite name (all words must match) and/or kind. Returns object id, sprite name, kind and size in units. Decoration sprites usually start with d_; useful words: glow, line, outline, cloud, chain, gear, grass, pillar, ball, spike, square, circle, brick, light, art.",
            "inputSchema": {"type": "object", "properties": {
              "query": {"type": "string", "description": "Words to look for in the sprite name, e.g. \"glow\" or \"line 01\"."},
              "kind": {"type": "string", "enum": ["deco", "solid", "hazard", "any"], "description": "Default: any (triggers and gameplay objects are never listed)."},
              "limit": {"type": "integer", "description": "Default 60, max 300."}
            }},
            "annotations": {"readOnlyHint": true}
          },
          {
            "name": "place_objects",
            "title": "Place objects",
            "description": "Create exact objects. One undo step; the new objects get selected. Max 1000 per call.",
            "inputSchema": {"type": "object", "properties": {
              "objects": {"type": "array", "description": "Objects to create.", "items": {"type": "object", "properties": {
                "id": {"type": "integer", "description": "Object id (from search_objects or get_objects)."},
                "x": {"type": "number"}, "y": {"type": "number"},
                "rotation": {"type": "number", "description": "Degrees, clockwise."},
                "$STYLE": true
              }, "required": ["id", "x", "y"]}}
            }, "required": ["objects"]}
          },
          {
            "name": "trace_edges",
            "title": "Decorate block edges",
            "description": "Put an object along every exposed side of the solid blocks in the selection (or an area): top edges get rotation 0, right 90, bottom 180, left 270, plus rotation_offset. Each piece is centred on the middle of a 30-unit edge, moved out by offset. Optional corner pieces on outer corners (top-right 0, bottom-right 90, bottom-left 180, top-left 270). One undo step; the new objects get selected.",
            "inputSchema": {"type": "object", "properties": {
              "source": {"type": "string", "enum": ["selection", "area"], "description": "Which blocks: the selected ones (default) or every block in area."},
              "area": "$AREA",
              "object_id": {"type": "integer", "description": "The piece to put on each edge (e.g. a line or glow)."},
              "sides": {"type": "array", "items": {"type": "string", "enum": ["top", "bottom", "left", "right"]}, "description": "Default: all four."},
              "offset": {"type": "number", "description": "Units outward from the edge (negative = inward). Default 0."},
              "rotation_offset": {"type": "number", "description": "Added to each side's rotation (use 180 if the piece faces the wrong way)."},
              "step": {"type": "integer", "description": "Only every n-th edge along each run (default 1)."},
              "corner_object_id": {"type": "integer", "description": "Optional piece for outer corners."},
              "corner_rotation_offset": {"type": "number"},
              "$STYLE": true
            }, "required": ["object_id"]}
          },
          {
            "name": "fill_area",
            "title": "Fill or scatter over an area",
            "description": "Lay objects on a grid over an area (the selection's bounding box, the view, or a given area), optionally thinned (density), shifted (jitter), only where there are or aren't blocks (where), with random rotation/scale/object choice. Deterministic for a given seed. One undo step; the new objects get selected. Max 1500 objects.",
            "inputSchema": {"type": "object", "properties": {
              "source": {"type": "string", "enum": ["selection", "view", "area"], "description": "Default: selection (its bounding box)."},
              "area": "$AREA",
              "object_ids": {"type": "array", "items": {"type": "integer"}, "description": "One is picked at random for each spot."},
              "spacing_x": {"type": "number", "description": "Default 30."},
              "spacing_y": {"type": "number", "description": "Default 30."},
              "density": {"type": "number", "description": "0-1, share of spots that get an object (default 1)."},
              "jitter": {"type": "number", "description": "0-1, random shift as a share of the spacing (default 0)."},
              "where": {"type": "string", "enum": ["any", "empty", "solid", "above_solid", "below_solid"], "description": "Only spots in empty space, inside blocks, just above blocks (e.g. grass), or just below them (default any)."},
              "x_offset": {"type": "number"}, "y_offset": {"type": "number"},
              "rotation": {"type": "number"},
              "rotation_choices": {"type": "array", "items": {"type": "number"}, "description": "Pick one of these rotations at random."},
              "rotation_jitter": {"type": "number", "description": "Random +- degrees."},
              "scale_min": {"type": "number"}, "scale_max": {"type": "number"},
              "seed": {"type": "integer"},
              "$STYLE": true
            }, "required": ["object_ids"]}
          },
          {
            "name": "set_color_channel",
            "title": "Set a color channel",
            "description": "Set a level color channel's color (the level's starting color for that channel).",
            "inputSchema": {"type": "object", "properties": {
              "channel": {"type": "integer", "description": "1-999, or 1000 BG, 1001 G1, 1002 Line, 1004 Obj, 1009 G2, 1013 MG, 1014 MG2."},
              "color": {"type": "string", "description": "#RRGGBB"},
              "blending": {"type": "boolean", "description": "Additive blending (glow look). Default false."},
              "opacity": {"type": "number", "description": "0-1 (default 1)."}
            }, "required": ["channel", "color"]}
          },
          {
            "name": "get_color_channels",
            "title": "Read color channels",
            "description": "The level's color channels that are set: channel, color, blending, opacity.",
            "inputSchema": {"type": "object", "properties": {}},
            "annotations": {"readOnlyHint": true}
          },
          {
            "name": "delete_objects",
            "title": "Delete objects",
            "description": "Delete objects by uid (from get_objects or a placing call). One undo step.",
            "inputSchema": {"type": "object", "properties": {"uids": {"type": "array", "items": {"type": "integer"}}}, "required": ["uids"]},
            "annotations": {"destructiveHint": true}
          },
          {
            "name": "select_objects",
            "title": "Select objects",
            "description": "Select objects by uid so the player can see or edit them.",
            "inputSchema": {"type": "object", "properties": {"uids": {"type": "array", "items": {"type": "integer"}}}, "required": ["uids"]}
          },
          {
            "name": "set_hidden",
            "title": "Hide or show objects",
            "description": "Set the Hide option of objects by uid (hidden objects still collide but aren't drawn in the level). decorate_with_style hides the blocks it decorates; this shows them again.",
            "inputSchema": {"type": "object", "properties": {"uids": {"type": "array", "items": {"type": "integer"}}, "hidden": {"type": "boolean", "description": "Default true."}}, "required": ["uids"]}
          },
          {
            "name": "recolor_objects",
            "title": "Move objects to other colour channels",
            "description": "Changes the main and detail colour channel of objects: every object on a channel in map moves to the channel it maps to (e.g. merge colour families and free channels). By uid, or the whole level when uids is left out. Objects are rebuilt with every other setting kept (new uids).",
            "inputSchema": {"type": "object", "properties": {"map": {"type": "object", "description": "{\"old channel\": new channel, ...}"}, "hsv": {"type": "object", "description": "Also turn on the objects' own HSV: {h: hue shift, s, v, s_add, v_add, detail}. With hsv and no map, every object in uids gets it."}, "uids": {"type": "array", "items": {"type": "integer"}, "description": "Only these objects (default: the whole level)."}}, "required": ["map"]}
          },
          {
            "name": "paste_objects",
            "title": "Put saved objects back",
            "description": "Creates objects exactly from saved level-string objects (\"1,id,2,x,3,y,...\"), e.g. restoring from a backup: any kind of object, every setting kept. One undo step.",
            "inputSchema": {"type": "object", "properties": {"objects": {"type": "array", "items": {"type": "string"}}}, "required": ["objects"]}
          },
          {
            "name": "make_background",
            "title": "Make a background",
            "description": "Builds a learned background (styles/references/<name> background.json) behind an area on B4-B2: the creator's repeating bands (far wash, huge spike row) across it and their hand-placed debris chunks shuffled and mirrored around its middle, coloured by role in free channels. \"make a grief background\": tags [\"grief\"]; \"injury\" gives the deep-blue set. One undo step.",
            "inputSchema": {"type": "object", "properties": {
              "tags": {"type": "array", "items": {"type": "string"}, "description": "grief / injury, or a learned background's theme word (\"<word> background\" reference)."},
              "reference": {"type": "string", "description": "Background reference name (default \"grief background\")."},
              "area": {"type": "object", "properties": {"x1": {"type": "number"}, "y1": {"type": "number"}, "x2": {"type": "number"}, "y2": {"type": "number"}}, "description": "Default: the selection's bounds, else the view."},
              "colors": {"type": "object", "description": "Hex per role to override: base, hot, black, accent."},
              "debris": {"type": "boolean", "description": "Lay the debris chunks (default true)."},
              "gap": {"type": "number", "description": "Extra space between debris chunks (default 0)."},
              "seed": {"type": "integer"},
              "group": {"type": "integer", "description": "Put every piece in this group (e.g. to move it with a trigger)."},
              "first_channel": {"type": "integer", "description": "First channel to try for the colours (default 20)."}
            }}
          },
          {
            "name": "open_level",
            "title": "Open a level",
            "description": "Opens one of the player's created levels in the editor by name (close spellings: a unique part of the name). Call it twice: the first call goes to the level's page, the second enters the editor. No name: lists the created levels. With the editor open it refuses unless save_current is true (saves the open level, then leaves) - only pass that when the player says so.",
            "inputSchema": {"type": "object", "properties": {"name": {"type": "string"}, "save_current": {"type": "boolean", "description": "Save the level open in the editor and leave it (default false)."}}}
          },
          {
            "name": "undo",
            "title": "Undo",
            "description": "Undo the editor's last action (like Ctrl+Z).",
            "inputSchema": {"type": "object", "properties": {}}
          }
        ])";

        matjson::Value parseOrNull(char const* text) {
            return matjson::parse(text).unwrapOr(matjson::Value(nullptr));
        }

        // Swap the "$AREA" / "$STYLE" placeholders for their schemas.
        void expand(matjson::Value& node, matjson::Value const& area, matjson::Value const& style) {
            if (node.isObject()) {
                if (node.contains("$STYLE")) {
                    node.erase("$STYLE");
                    for (auto const& prop : style) {
                        if (auto key = prop.getKey()) node[*key] = prop;
                    }
                }
                for (auto& child : node) {
                    if (child.isString() && child.asString().unwrapOr("") == "$AREA") child = area;
                    else expand(child, area, style);
                }
            }
            else if (node.isArray()) {
                for (auto& child : node) expand(child, area, style);
            }
        }

        // The style library's tools (a separate literal: compilers limit the length of one string literal).
        constexpr char const* kStyleTools = R"([
          {
            "name": "list_styles",
            "title": "List decoration styles",
            "description": "The decoration styles learned from levels, with their tags (themes), descriptions and size, every tag with the styles that have it, and level files in the styles folder that aren't learned yet.",
            "inputSchema": {"type": "object", "properties": {"tag": {"type": "string", "description": "Only styles with this tag."}}},
            "annotations": {"readOnlyHint": true}
          },
          {
            "name": "get_style",
            "title": "Read a decoration style",
            "description": "One style in detail: its palette (colour per channel), the pieces each part uses (id, sprite name, how often), layers, how much of each part the creator decorated, the creator's animation habits (pulse fade-in/hold/fade-out and rhythm, move distance/duration/easing, rotate speed, alpha, colour changes) and example motifs (pieces with offsets u along the edge, v outward).",
            "inputSchema": {"type": "object", "properties": {
              "name": {"type": "string", "description": "Style name (from list_styles); close spellings work."},
              "examples": {"type": "integer", "description": "Example motifs per part (0-10, default 3)."}
            }, "required": ["name"]},
            "annotations": {"readOnlyHint": true}
          },
          {
            "name": "learn_style",
            "title": "Learn a decoration style",
            "description": "Learns a style from a decorated level: a .gdlvl or .gmd file in the styles folder (or a full path), every new level file in a folder (all=true for the styles folder), or the level open in the editor. Tags and a description come from the arguments, else from tags.json in the styles folder. A big level takes about a second.",
            "inputSchema": {"type": "object", "properties": {
              "file": {"type": "string", "description": "Level file name in the styles folder (extension optional) or a full path."},
              "all": {"type": "boolean", "description": "Learn every level file in the styles folder that isn't learned yet."},
              "folder": {"type": "string", "description": "Learn every level file in this folder instead."},
              "relearn": {"type": "boolean", "description": "With all/folder: learn files again even if they were learned before."},
              "from_open_level": {"type": "boolean", "description": "Learn from the level open in the editor."},
              "name": {"type": "string", "description": "Style name (default: the level's name)."},
              "tags": {"type": "array", "items": {"type": "string"}, "description": "Themes, e.g. [\"hell\", \"red\"]."},
              "description": {"type": "string", "description": "What the style looks like, in the player's words."}
            }}
          },
          {
            "name": "tag_style",
            "title": "Tag a decoration style",
            "description": "Sets a style's tags (themes) and description, and keeps tags.json in step.",
            "inputSchema": {"type": "object", "properties": {
              "name": {"type": "string"},
              "tags": {"type": "array", "items": {"type": "string"}, "description": "Replace all tags with these."},
              "add_tags": {"type": "array", "items": {"type": "string"}},
              "remove_tags": {"type": "array", "items": {"type": "string"}},
              "description": {"type": "string"}
            }, "required": ["name"]}
          },
          {
            "name": "decorate_with_style",
            "title": "Decorate in a learned style",
            "description": "Decorates blocks the way the chosen styles' creators did: their motifs on block tops, sides, bottoms and outer corners (and optionally on the blocks themselves), background pieces in empty space, with their spacing and how often they left things bare. Several styles mix evenly. Colours: by default each colour the pieces use is given a channel here (one with the same colour if the level has it, else a free channel set to that colour). One undo step; the new objects are selected.",
            "inputSchema": {"type": "object", "properties": {
              "styles": {"type": "array", "items": {"type": "string"}, "description": "Style names to use."},
              "tags": {"type": "array", "items": {"type": "string"}, "description": "Use every style with one of these tags (e.g. [\"hell\"])."},
              "target": {"type": "string", "enum": ["selection", "area", "view"], "description": "Which blocks to decorate (default: the selection if anything is selected, else the area if given, else the view)."},
              "area": "$AREA",
              "parts": {"type": "object", "description": "Which parts to decorate.", "properties": {
                "edges": {"type": "boolean", "description": "Block tops, sides and bottoms (default true)."},
                "corners": {"type": "boolean", "description": "Outer corners (default true)."},
                "on_blocks": {"type": "boolean", "description": "Pieces on the blocks' faces (default false)."},
                "background": {"type": "boolean", "description": "Background pieces in empty space around them (default true)."},
                "beams": {"type": "boolean", "description": "Layered: thin vertical light lines across each eye (feature), as tall as the eye; none elsewhere (default true)."},
                "inside": {"type": "boolean", "description": "With a reference: its details inside the body (lines, bars, small pieces), laid into this body (default true)."},
                "fill": {"type": "boolean", "description": "First fill every block and slope with the style's fill piece so the structure is one solid mass, then add the details on top (default true)."},
                "slopes": {"type": "boolean", "description": "Slopes and other solids that aren't whole blocks (half blocks, thin platforms), each with motifs learned around solids of the same shape, turned and flipped to match (default true)."}
              }},
              "density": {"type": "number", "description": "How much to decorate: 1 = as much as the creators did, 0.5 = half, up to 3."},
              "object_color": {"type": "boolean", "description": "With scene_colors: also the Object colour (1004), the default colour of blocks and spikes, so the level's blocks take the style's colour (hell: black). Recolours every object on 1004 (default false)."},
              "layered": {"type": "boolean", "description": "Fill (B1), then outlines (default layer), details (T1), glow (T2); outlines and details only inside the structure (default true)."},
              "hide_blocks": {"type": "boolean", "description": "Hide the decorated blocks (still solid) so only the decoration shows (default true; set_hidden shows them again)."},
              "color_family": {"type": "boolean", "description": "Layered: one base channel in the style's accent colour, with copies of it for outlines, details, glow, beams and ring edges (pulse the base to recolour all). Default true."},
              "mirror": {"type": "boolean", "description": "Mirror the left half's deco onto the right when the structure is left-right symmetric. Default true."},
              "inset": {"type": "boolean", "description": "Inset rings: smaller copies of the fill on each block, light and dark in turn (a carved bevel). Default true."},
              "group": {"type": "boolean", "description": "Put all the deco in one new free group (when no groups are given). Default true."},
              "visible_on_dark": {"type": "boolean", "description": "Layered: outlines and details that would be dark on a dark scene take the style's brightest colour (details a darker shade). Default true."},
              "scene_colors": {"type": "boolean", "description": "Also set the level's background, ground, middleground and line colours to the style's, so the deco is seen the way its creator lit it (default false; the old colours are in the answer)."},
              "consistent": {"type": "boolean", "description": "One motif per part across the target, every top edge alike, each slope shape alike (default true). false: every edge picks its own."},
              "seed": {"type": "integer", "description": "Random seed; the same seed gives the same result. Default: random (the answer says which)."},
              "limit": {"type": "integer", "description": "Most objects to place (default 2000, at most 4000)."},
              "palette": {"type": "string", "enum": ["import", "keep", "none"], "description": "import (default): bring the styles' colours in; keep: use the styles' channel numbers as they are; none: objects' default colours."},
              "groups": {"type": "array", "items": {"type": "integer"}, "description": "Group IDs to put every new piece in (to animate them later)."},
              "pulses": {"type": "boolean", "description": "Layered: pulse triggers on the colour family (default true): the base channel on the beat, the eyes' hot core flickering, with the styles' creators' timings."},
              "reference": {"type": "string", "description": "A reference learned with learn_reference: its glow per part, colours, pulses and mirror become the defaults (a brief still wins)."},
              "pulses_only": {"type": "boolean", "description": "decorate_with_style: place only brief.pulses (targets as channel numbers) for deco that's already there; nothing else changes."},
              "brief": {"type": "object", "description": "The edited editable_brief from plan_deco: shapes (list of drawn flat shapes: mouth, cheek_marks, core_frame, nose, forehead, corner_brackets, corner_cuts, sun, medallions, sunbursts, diamond_chain, dotted_arc, inset_frame, edge_frame, gate, windows, pillars, ledges; [] for none), colors {base, hot (hex), outlines, details, glow, beams, ring_light (opacity 0-1)}, glows (glows.json format, per part), pulses (list of {name, target: base|hot|channel, color, fade_in, hold, fade_out, from_x, to_x, every} or {x: [...]}, or false for none)."}
            }}
          },
          {
            "name": "plan_deco",
            "title": "Plan a styled decoration: the brief",
            "description": "Dry run of decorate_with_style with the same arguments: changes nothing, and returns a full brief of what it would do - the structure it sees (blocks, eyes, spikes, symmetry), every layer with its pieces, every colour channel (hex, blending, opacity, which copy which), the glow on each part, and the pulse triggers (channel, colour, fade in/hold/fade out, spacing). Expand a short request into this brief, show it to the player, edit editable_brief as they say, then call decorate_with_style with brief = the edited editable_brief.",
            "inputSchema": {"type": "object", "properties": {
              "styles": {"type": "array", "items": {"type": "string"}, "description": "Style names to use."},
              "tags": {"type": "array", "items": {"type": "string"}, "description": "Use every style with one of these tags (e.g. [\"hell\"])."},
              "target": {"type": "string", "enum": ["selection", "area", "view"], "description": "Which blocks to decorate (default: the selection if anything is selected, else the area if given, else the view)."},
              "area": "$AREA",
              "parts": {"type": "object", "description": "Which parts to decorate.", "properties": {
                "edges": {"type": "boolean", "description": "Block tops, sides and bottoms (default true)."},
                "corners": {"type": "boolean", "description": "Outer corners (default true)."},
                "on_blocks": {"type": "boolean", "description": "Pieces on the blocks' faces (default false)."},
                "background": {"type": "boolean", "description": "Background pieces in empty space around them (default true)."},
                "beams": {"type": "boolean", "description": "Layered: thin vertical light lines across each eye (feature), as tall as the eye; none elsewhere (default true)."},
                "inside": {"type": "boolean", "description": "With a reference: its details inside the body (lines, bars, small pieces), laid into this body (default true)."},
                "fill": {"type": "boolean", "description": "First fill every block and slope with the style's fill piece so the structure is one solid mass, then add the details on top (default true)."},
                "slopes": {"type": "boolean", "description": "Slopes and other solids that aren't whole blocks (half blocks, thin platforms), each with motifs learned around solids of the same shape, turned and flipped to match (default true)."}
              }},
              "density": {"type": "number", "description": "How much to decorate: 1 = as much as the creators did, 0.5 = half, up to 3."},
              "object_color": {"type": "boolean", "description": "With scene_colors: also the Object colour (1004), the default colour of blocks and spikes, so the level's blocks take the style's colour (hell: black). Recolours every object on 1004 (default false)."},
              "layered": {"type": "boolean", "description": "Fill (B1), then outlines (default layer), details (T1), glow (T2); outlines and details only inside the structure (default true)."},
              "hide_blocks": {"type": "boolean", "description": "Hide the decorated blocks (still solid) so only the decoration shows (default true; set_hidden shows them again)."},
              "color_family": {"type": "boolean", "description": "Layered: one base channel in the style's accent colour, with copies of it for outlines, details, glow, beams and ring edges (pulse the base to recolour all). Default true."},
              "mirror": {"type": "boolean", "description": "Mirror the left half's deco onto the right when the structure is left-right symmetric. Default true."},
              "inset": {"type": "boolean", "description": "Inset rings: smaller copies of the fill on each block, light and dark in turn (a carved bevel). Default true."},
              "group": {"type": "boolean", "description": "Put all the deco in one new free group (when no groups are given). Default true."},
              "visible_on_dark": {"type": "boolean", "description": "Layered: outlines and details that would be dark on a dark scene take the style's brightest colour (details a darker shade). Default true."},
              "scene_colors": {"type": "boolean", "description": "Also set the level's background, ground, middleground and line colours to the style's, so the deco is seen the way its creator lit it (default false; the old colours are in the answer)."},
              "consistent": {"type": "boolean", "description": "One motif per part across the target, every top edge alike, each slope shape alike (default true). false: every edge picks its own."},
              "seed": {"type": "integer", "description": "Random seed; the same seed gives the same result. Default: random (the answer says which)."},
              "limit": {"type": "integer", "description": "Most objects to place (default 2000, at most 4000)."},
              "palette": {"type": "string", "enum": ["import", "keep", "none"], "description": "import (default): bring the styles' colours in; keep: use the styles' channel numbers as they are; none: objects' default colours."},
              "groups": {"type": "array", "items": {"type": "integer"}, "description": "Group IDs to put every new piece in (to animate them later)."},
              "pulses": {"type": "boolean", "description": "Layered: pulse triggers on the colour family (default true): the base channel on the beat, the eyes' hot core flickering, with the styles' creators' timings."},
              "reference": {"type": "string", "description": "A reference learned with learn_reference: its glow per part, colours, pulses and mirror become the defaults (a brief still wins)."},
              "pulses_only": {"type": "boolean", "description": "decorate_with_style: place only brief.pulses (targets as channel numbers) for deco that's already there; nothing else changes."},
              "brief": {"type": "object", "description": "The edited editable_brief from plan_deco: shapes (list of drawn flat shapes: mouth, cheek_marks, core_frame, nose, forehead, corner_brackets, corner_cuts, sun, medallions, sunbursts, diamond_chain, dotted_arc, inset_frame, edge_frame, gate, windows, pillars, ledges; [] for none), colors {base, hot (hex), outlines, details, glow, beams, ring_light (opacity 0-1)}, glows (glows.json format, per part), pulses (list of {name, target: base|hot|channel, color, fade_in, hold, fade_out, from_x, to_x, every} or {x: [...]}, or false for none)."}
            }}
          },
          {
            "name": "learn_reference",
            "title": "Learn from a decorated piece",
            "description": "Select a decorated piece the player likes (its blocks and all its deco) and name it: learns which glow sits on which part (spikes, eyes, top/side/bottom edges, corners) with stack sizes and offsets, the colour family (base, hot core, fill, opacities), the pulse triggers aimed at it (timings, colours, spacing) and whether it is mirrored, and saves it as a reference profile (styles/references). Then decorate_with_style / plan_deco with reference = the name.",
            "inputSchema": {"type": "object", "properties": {
              "name": {"type": "string", "description": "Name for the reference, e.g. \"green creature\"."},
              "spike_motif": {"type": "boolean", "description": "Learn one decorated spike (default when the selection has spikes but no body): every piece relative to the biggest spike (other spikes and non-glow pieces as details, glows as glows), saved as the spike stack (glows \"spike\" + \"spike_self\")."},
              "use_as_default": {"type": "boolean", "description": "Also write its glows into styles/glows.json, the default for every decorate (a backup is kept as glows.backup.json). Default false."}
            }, "required": ["name"]}
          },
          {
            "name": "open_styles_folder",
            "title": "Open the styles folder",
            "description": "Opens the folder for level files to learn from (and its tags.json) in Explorer, and lists what's in it.",
            "inputSchema": {"type": "object", "properties": {}}
          }
        ])";

        matjson::Value buildTools() {
            auto tools = parseOrNull(kTools);
            for (auto const& tool : parseOrNull(kStyleTools)) tools.push(tool);
            auto area = parseOrNull(kAreaSchema);
            auto style = parseOrNull(kStyleProperties);
            expand(tools, area, style);
            return tools;
        }

        matjson::Value rpcResult(matjson::Value const& id, matjson::Value result) {
            auto out = matjson::Value::object();
            out["jsonrpc"] = "2.0";
            out["id"] = id;
            out["result"] = std::move(result);
            return out;
        }

        matjson::Value rpcError(matjson::Value const& id, int code, std::string const& message) {
            auto err = matjson::Value::object();
            err["code"] = code;
            err["message"] = message;
            auto out = matjson::Value::object();
            out["jsonrpc"] = "2.0";
            out["id"] = id;
            out["error"] = err;
            return out;
        }

        // Answer with the version the client asked for when it's a dated MCP version we can serve (this server
        // only uses tools, which every version has); otherwise our own.
        std::string negotiateVersion(matjson::Value const& params) {
            auto requested = params["protocolVersion"].asString().unwrapOr("");
            bool dated = requested.size() == 10 && requested[4] == '-' && requested[7] == '-';
            if (dated && requested >= "2024-11-05") return requested;
            return "2025-06-18";
        }

        bool originAllowed(std::string const& origin) {
            if (origin.empty() || origin == "null") return true;
            for (char const* ok : { "http://localhost", "https://localhost", "http://127.0.0.1", "https://127.0.0.1", "http://[::1]" }) {
                std::string prefix = ok;
                if (origin.compare(0, prefix.size(), prefix) == 0) {
                    char next = origin.size() > prefix.size() ? origin[prefix.size()] : '\0';
                    if (next == '\0' || next == ':' || next == '/') return true;
                }
            }
            return false;
        }

        // One JSON-RPC message; returns null for notifications and responses (nothing to send back).
        matjson::Value handleMessage(matjson::Value const& msg, ToolRunner const& runner) {
            if (!msg.isObject() || !msg.contains("method")) return matjson::Value(nullptr);
            auto method = msg["method"].asString().unwrapOr("");
            bool const isNotification = !msg.contains("id");
            matjson::Value const id = isNotification ? matjson::Value(nullptr) : msg["id"];
            matjson::Value const& params = msg["params"];
            if (isNotification) return matjson::Value(nullptr);

            if (method == "initialize") {
                auto result = matjson::Value::object();
                result["protocolVersion"] = negotiateVersion(params);
                auto caps = matjson::Value::object();
                auto tools = matjson::Value::object();
                tools["listChanged"] = false;
                caps["tools"] = tools;
                result["capabilities"] = caps;
                auto info = matjson::Value::object();
                info["name"] = "gd-deco-mcp";
                info["title"] = "Geometry Dash Deco";
                info["version"] = kServerVersion;
                result["serverInfo"] = info;
                result["instructions"] = kInstructions;
                return rpcResult(id, result);
            }
            if (method == "ping" || method == "logging/setLevel") return rpcResult(id, matjson::Value::object());
            if (method == "tools/list") {
                auto result = matjson::Value::object();
                result["tools"] = toolDefinitions();
                return rpcResult(id, result);
            }
            if (method == "resources/list" || method == "resources/templates/list" || method == "prompts/list") {
                auto result = matjson::Value::object();
                result[method == "prompts/list" ? "prompts" : method == "resources/list" ? "resources" : "resourceTemplates"] =
                    matjson::Value::array();
                return rpcResult(id, result);
            }
            if (method == "tools/call") {
                auto name = params["name"].asString().unwrapOr("");
                if (!isKnownTool(name)) return rpcError(id, -32602, "Unknown tool: " + name);
                matjson::Value args = params.contains("arguments") && params["arguments"].isObject() ? params["arguments"]
                                                                                                     : matjson::Value::object();
                ToolResult r = runner ? runner(name, args) : ToolResult { "no editor connection", true };
                auto content = matjson::Value::array();
                auto text = matjson::Value::object();
                text["type"] = "text";
                text["text"] = r.text;
                content.push(text);
                if (!r.imageBase64.empty()) {
                    auto image = matjson::Value::object();
                    image["type"] = "image";
                    image["data"] = r.imageBase64;
                    image["mimeType"] = r.imageMime;
                    content.push(image);
                }
                auto result = matjson::Value::object();
                result["content"] = content;
                result["isError"] = r.isError;
                return rpcResult(id, result);
            }
            return rpcError(id, -32601, "Method not found: " + method);
        }
    }

    matjson::Value const& toolDefinitions() {
        static matjson::Value const tools = buildTools();
        return tools;
    }

    bool isKnownTool(std::string const& name) {
        for (auto const& tool : toolDefinitions()) {
            if (tool["name"].asString().unwrapOr("") == name) return true;
        }
        return false;
    }

    HttpReply handleMcpRequest(HttpRequest const& request, ToolRunner const& runner) {
        HttpReply reply;
        if (!originAllowed(request.origin)) {
            reply.status = 403;
            reply.body = R"({"jsonrpc":"2.0","id":null,"error":{"code":-32600,"message":"Origin not allowed"}})";
            return reply;
        }
        if (request.method != "POST") {
            // No server-to-client stream and no sessions to end.
            reply.status = 405;
            reply.contentType = "text/plain";
            reply.body = "Method Not Allowed";
            return reply;
        }

        auto parsed = matjson::parse(request.body);
        if (!parsed) {
            reply.status = 400;
            reply.body = rpcError(matjson::Value(nullptr), -32700, "Parse error").dump(0);
            return reply;
        }
        auto const& body = parsed.unwrap();

        if (body.isArray()) {
            auto responses = matjson::Value::array();
            for (auto const& msg : body) {
                auto r = handleMessage(msg, runner);
                if (!r.isNull()) responses.push(std::move(r));
            }
            if (responses.size() == 0) {
                reply.status = 202;
                return reply;
            }
            reply.body = responses.dump(0);
            return reply;
        }

        if (!body.isObject()) {
            reply.status = 400;
            reply.body = rpcError(matjson::Value(nullptr), -32600, "Invalid Request").dump(0);
            return reply;
        }
        auto r = handleMessage(body, runner);
        if (r.isNull()) {
            reply.status = 202; // notification or response: accepted, nothing to return
            return reply;
        }
        reply.body = r.dump(0);
        return reply;
    }
}
