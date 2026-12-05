# OPAD agent guide

What an agent needs to model in OPAD and cannot read from the tool schemas. The same text is served by both MCP
servers as the resource `opad://guide/agent`, each `##` section as `opad://guide/agent#<id>` (the heading in lower case,
words joined by `-`: `opad://guide/agent#units-and-expressions`). `live_diagnostics` with `include_guide: true` lists the
sections; `guide_section: "<id>"` returns one, `"all"` the whole guide.

## Units and expressions

- Geometry is in millimetres and degrees. A plain number is mm for a length input, degrees for an angle input and a
  plain number for a count.
- A string is an expression: `"20 mm"`, `"width / 2"`, `"2 * pi * r"`, `"30 deg"`, `"count - 1"`. Units: `mm cm m
  um in ft deg rad`. Functions: `sin cos tan asin acos atan atan2 sqrt abs min max floor ceil round pow exp ln log
  hypot sign clamp mod if select assert`. Constants: `pi PI E`.
- Conditions: `< <= > >= == !=` (1 or 0; units must match), `&&`, `||`, `!`, `c ? a : b`, `if(c, a, b)`,
  `select(i, v0, v1, ...)` (counting from 0). The branch not taken may fail, so `if(x > 0 mm, sqrt(x * 1 mm), 0 mm)`
  is a guard. `clamp(x, lo, hi)`; `mod(a, b)` and `a % b` take the divisor's sign (`mod(-30 deg, 360 deg)` is 330 deg).
- Checks: `assert(condition, "message")` is 1 while the condition holds. A change that makes any parameter fail (an
  assert, a sqrt of a negative) is refused with that parameter's name and message, and the document is unchanged.
- Values carry their dimension: `10 mm * 2 mm` is an area and is refused where a length is asked for. Write units
  explicitly; inside `sin()` a plain number is radians, so write `sin(30 deg)`. A typed plain number added to an angle
  is degrees (`30 deg + 15` is 45 deg), but a plain number a function computed (`tan(x)`, a comparison) is refused
  there: multiply it by `1 rad` or `1 deg`. A power must give a whole power of length: `(x / 1 mm)^1.5`, not `x^1.5`.
- Parameters (`param`) are named expressions; `param` with `rename` renames one and rewrites every expression that
  uses it. A change regenerates what depends on it, and only that.
- Sketch dimensions have document-wide names `d1`, `d2`, `d3`...: one number across every sketch, given in the order the
  dimensions are made and never given again (a deleted dimension's number stays taken). Any numeric input may name one:
  a feature's value (`"distance": "d3 / 2"`), a parameter (`"half": "d1 / 2"`), another sketch's dimension. It stands
  for the value as its sketch solved it, and an edit of that dimension regenerates exactly what names it. A dimension of
  a sketch later in the timeline than the one asking is refused (d7 is a dimension of "Sketch3", which comes later in
  the timeline), as is one that names itself through others; a deleted dimension or sketch makes the feature that names
  it fail with that reason (d4 was deleted from "Sketch2"), keeping its last result until the name is fixed.
  `d` followed by digits is reserved: a parameter cannot be called so. `sketch_details` gives each dimension's `name`;
  `sketch`, `sketch_edit` and `sketch_tool` return `dimension_names` (constraint id -> name) for what they made.

## Identifiers and results

- `feature_id` is a history operation, `body_ids` are bodies (scene nodes), `sketch_id` a sketch, `component_id` a
  component. A feature id is never a body id. `ids`/`operation_ids` are operation ids.
- `body_ids` lists the bodies a feature made or changed:
  - creation features (box, cylinder, extrude, revolve, ...) with `operation: new`: one body per separate solid, so an
    extrude of three separate profiles gives three;
  - with `operation: join | cut | intersect`: the target bodies that changed;
  - modifying features (fillet, chamfer, shell, draft, press pull, scale, move without copy): the bodies they changed;
  - mirror, pattern_rect, pattern_circ, pattern_points: only the new copies (a count of 3 gives 2); `all_body_ids`
    adds the picked bodies first;
  - move with `copy: true`: the copies; split: every piece, the original body first;
  - combine: the target; removed bodies (tools, remove) are not listed.

## Planes and frames

- Base planes, each seen from its positive normal with x to the right:
  - `xy`: x = +X, y = +Y, normal = +Z (top);
  - `xz`: x = +X, y = +Z, normal = -Y (front);
  - `yz`: x = +Y, y = +Z, normal = +X (right).
- A plane input is `{"base": "xy"}`, `{"face": <planar face ref>}`, `{"feature": <construction plane feature id>}`,
  `{"frame": {"origin": [..], "x": [..], "y": [..]}}` or `{"origin": [x, y, z], "normal": [x, y, z]}` with an optional
  `"x"`. Without `x`, world X laid onto the plane is its x (world Y when X is the normal), so a cylinder along Y is
  just `"plane": {"origin": [0, 0, 0], "normal": [0, 1, 0]}`. The resolved frame is returned and stored.
- Sketch coordinates (u, v) are in the sketch's frame: world point = origin + u * x + v * y.

## Sketch geometry

- `{"points": [...], "entities": [...], "constraints": [...]}`. Every id is unique across the whole sketch: points,
  entities and constraints share one id space, so point 1 and entity 1 collide. Number them apart, for example points
  1-99, entities 100-199, constraints 200 and up.
- Stored geometry keeps the joins older builds cannot read (Smooth, Curvature or Tangent between a spline and a line,
  circle or arc) in `more_constraints`. `sketch_details` lists both in its constraints section; send new constraints in
  `constraints`.
- Point: `{"id": 1, "x": 0, "y": 0}` in sketch mm.
- Entities, `p` lists point ids:
  - line `[start, end]`;
  - circle `[centre]` plus `r`;
  - arc `[centre, start, end]`, counter-clockwise from start to end, both ends at the same radius (the solver keeps
    them there); for a clockwise arc swap start and end;
  - ellipse `[centre, end of the major axis]` plus `r` = the minor radius;
  - spline: `p` are fit points, interpolated in order (knots at chord lengths). It is closed and smooth (C2) through
    the seam with `periodic: true`, with the first point's id repeated last, or with a last point lying on the first;
    a closed one is the same curve whichever point comes first and whichever way they run. `start_tangent` and
    `end_tangent` ([dx, dy]) set an open one's end directions;
  - a spline with `equation: {"x": ..., "y": ..., "t0": "0 deg", "t1": "360 deg", "tolerance": 0.001}` is the
    curve x(t), y(t) (expressions over `t` and the parameters, lengths in mm): computing the sketch samples it until
    the spline through the samples is within `tolerance` mm (default 0.01) everywhere, so the point count follows
    from the tolerance, and parameters reshape it. `p` may be left out; given as [start, end], those two point ids
    become the curve's ends, so lines can join it. Its points are fixed. Give t0 and t1 in deg when the equations
    add t to angles (a plain t is not taken as degrees). Ends that meet make it closed;
  - with `degree`, `p` are the control poles of an exact B-spline. `knots` with `multiplicities` (same length) and
    `weights` (one per pole) are optional: without them the knots are uniform, clamped at both ends (the curve starts
    and ends on the end poles) or periodic with `periodic: true`, and the weights 1. Given, an open spline's
    multiplicities add up to poles + degree + 1, a clamped end taking degree + 1;
  - `construction: true` for guide geometry that is never part of a profile.
- Curves share points by id: two lines meeting at point 3 are joined; no coincident constraint is needed.
- Constraints, `refs` lists ids: `coincident horizontal vertical parallel perpendicular collinear tangent equal
  concentric midpoint symmetric fix smooth curvature`; dimensions `distance hdistance vdistance radius diameter angle
  arc_length major_radius minor_radius` take `value` (mm, or radians for angles) and optionally `expr` (`"width / 2"`,
  `"d2 * 2"`), which then drives it. Each takes its document-wide name (`d<N>`, see Units and expressions), the next free
  numbers in the order the constraints are listed (`d1`, `d2`... in a document without any), so a sketch's own
  expressions may name them; when unsure, add the `expr` in a later `sketch_edit` with the names `dimension_names`
  gave. A constraint's id is not its name. An ellipse is dimensioned by `major_radius` and `minor_radius`
  (`[ellipse]`), not `radius`.
- `smooth` (G2) and `curvature` join a spline's end to another spline, a line, a circle or an arc: smooth puts the end on
  it, along it and bending as it does, curvature only bends it so (straight by a line); `tangent` takes a spline too.
  These take open control-point splines of degree 2 or more (`degree` given), not fit splines. Both curves move as
  little as they can: fix the one that must stay.
- `hdistance`/`vdistance` between two points drive the size of the difference and keep the side it is on; with
  `signed: true` they drive `q - p` itself, so a negative value or expression puts q before p. On one point they are
  its coordinate from the sketch origin, signed: two of them fix a point at (expression, expression).
- A change the solver cannot satisfy is refused; nothing is over-constrained. `sketch_details` reports the degrees of
  freedom and the closed profiles.
- `sketch_tool` mirror: about `inputs.axis` (a line id; else the line through `cx`, `cy` at half of `angle`).
  `inputs.result`: `copy` (default, nothing ties it), `symmetric` (the copy held by symmetric constraints on its point
  pairs, equal on circles; without an axis line a fixed construction line is made) or `flip` (the curves themselves are
  reflected, their rigid groups along).

## Shapes

- `geometry.shapes: [{"kind", "picks": [[u, v], ...], "options", "first_id"}]` draws common outlines without working
  out points, centres or tangents by hand. Shapes are added after the listed points, entities and constraints and
  become ordinary ones before the sketch is stored. The result's `id_map` has one entry per shape with the
  `points`, `entities` and `constraints` it made (and for outline text the `profiles`: a point inside each letter).
- Any point, entity or constraint without an `id` gets the next free one; `first_id` makes a shape's ids run
  consecutively from that number, so constraints in the same call can refer to them.
- A pick's u or v, and the length options (`radius`, `diameter`, `width`, `height`, `distance`, `fillet`, `fillets`),
  may be parameter expressions (`[["-w / 2", 0], ["w / 2", "h"]]`, `"radius": "r + 1 mm"`) as dimensions are. They are
  evaluated once, when the sketch is made or edited: the curves keep the values, so add a dimension with `expr` where
  the shape must follow a parameter later.
- Kinds (picks, then options):
  - `point` [p]; `line` [a, b]; `circle` [centre] with `radius` or `diameter` (or [centre, point on it]);
  - `rect2` [corner, corner] and `rect_center` [centre, corner], axis-aligned; `rect3` [a, b, height point], turned;
  - `rounded_rect` [corner, corner] with `radius` (`center: true`: [centre, corner]);
  - `arc3` [start, middle, end]; `arc_radius` [start, end] with `radius`, `direction` ccw (default) or cw, `large`;
  - `slot` [centre, centre] with `width`; `cslot` [middle, end, width point]; `arcslot` [centre, start, end] with
    `width`;
  - `path` [points...]: `closed` (default true), `fillet` (radius at every corner between straight segments),
    `fillets` (one per point, 0 for none), `segments` (one per segment: "line", "tangent" = an arc tangent to the
    segment before, "tangent_next" = tangent to the one after, or a radius, + counter-clockwise, - clockwise);
  - `offset` with `shape` (index of an earlier shape in the list), `entity` or `entities`, `distance` (+ outward,
    - inward) and `round`;
  - `text` [baseline start] with `text`, `height` (mm), `style` "outline" (closed block letters to extrude) or
    "stroke" (single lines), `weight` (stroke width / height, default 0.14), `align` left, center or right. The
    built-in font has Latin capitals (lower case is drawn in capitals), digits and `- _ + / . , : ( ) ! ?`; it is
    the same on every machine;
  - also `polygon_outer` [centre, edge midpoint] with `sides` (every side touches its construction circle, whose diameter
    is the size across the flats), `circle2` [a, b], `conic`, `control_spline`,
    `tangent_arc` [line end, end] with `line`, `tangent_circle` [near point] with `lines` and `radius`.
- A boat hull section with straight sides, rounded stern corners and a pointed bow of two arcs tangent to the sides:
  `{"kind": "path", "picks": [[0,-12], [40,-12], [60,0], [40,12], [0,12]], "options": {"segments": ["line",
  "tangent", "tangent_next", "line", "line"], "fillets": [4, 0, 0, 0, 4]}}`.
- A frame outline and its inner offset: `[{"kind": "rounded_rect", "picks": [[0,0], [70,150]], "options":
  {"radius": 8}}, {"kind": "offset", "options": {"shape": 0, "distance": -2}}]`.
- Engraving: add a `text` shape to the part's sketch, extrude every region (`{"sketch": id}`) for the part, then the
  letters (`{"sketch": id, "at": p}` for each of the shape's `profiles`) with `operation: "cut"` and a
  `start_offset`.

## Profiles

- A profile input takes sketch regions or planar faces: `{"sketch": id, "at": [u, v]}` is the region containing that
  point; `{"sketch": id, "boundary": [21, -22]}` is the region bounded by those entities (signed ids, as
  `sketch_details` lists them; in any order, and without signs while that names one region), which keeps naming it
  when parameters move it; `{"sketch": id}` or `{"sketch": id, "all": true}` is every closed region of the sketch.
  `sketch_details` with `section: "profiles"` lists the regions with a point inside each and their boundaries. A
  boundary no region has is an error listing the ones there are.
- A planar body face (`"<body>/face/3"`) is a profile too.

## References

- Bodies: the body id, or `{"body": id, "kind": "body"}`; a component id stands for every body under it.
- Faces, edges, vertices: `"<body>/face/<n>"`, `"<body>/edge/<n>"`, `"<body>/vertex/<n>"` (zero-based ordinals), or
  `{"body": id, "kind": "face", "index": n}`. `"<body>/center/<n>"` is the centre of circular edge n. A free point is
  `{"kind": "point", "point": [x, y, z]}`.
- Ordinals change when a body's topology changes. Features store a `hint` with each reference (centre, size, entity
  counts): with the same counts the ordinal is trusted, otherwise the nearest matching entity is taken (the result's
  `rehinted` lists those, and the timeline marks the feature).
- Rules pick by what an entity is, not its number: `{"body": id, "kind": "edge", "select": {...}, "expect": 4}` is
  every edge of the body matching the `query_entities` filters in `select` (`curve`, `surface`, `radius_min`,
  `radius_max`, `parallel_to` "x"|"y"|"z" or [x,y,z], `normal` "+z".. or [x,y,z], `at_plane` {axis, value}, `bounds`
  {min, max}) when the feature is computed or regenerated. A different count than `expect` (or than one with
  `ambiguity: "unique"`) fails the feature instead of guessing. The result's `selected` records what each rule
  matched. Example: the four top edges of a box of height 20: `{"curve": "line", "at_plane": {"axis": "z", "value":
  20}}` with `"expect": 4`. `query_entities` returns what it matched as such a `rule`, ready to pass as an input; a
  feature given face/edge indices answers with a warning that points to it.
- Rule values that are lengths (`radius_min/max`, `length_min/max`, `at_plane`'s value, `bounds` coordinates) may be
  expressions of the parameters: `{"at_plane": {"axis": "z", "value": "height"}}` follows `height` when it changes.
  `bounds_mode` "intersects" takes what reaches into the box, "outside" what stays wholly out of it (an arc that reaches
  into the box is not outside, even when most of it is out), "not_inside" whatever is not wholly in it (default
  "inside": wholly in it); the test is the entity's tight box. A `null` coordinate leaves that side open (`"min": [null,
  null, 100]`). `length_min/max` (edges) and
  `area_min/max` (faces, mm²) tell the outer and inner rim of a ring apart by size; `"loop": "inner"` picks the edges on
  a hole of a face (a ring face's inner rim, a pocket's rim), `"outer"` every other edge.
- `of_face` keeps the edges of the faces it names: a face index, or face filters (`{"normal": "+z", "at_plane":
  {"axis": "z", "value": "height"}}`). With it, `loop` is those faces' own: `{"of_face": {"normal": "+z"}, "loop":
  "outer"}` is the top face's outer rim (arcs and lines alike), `"inner"` the rims of its holes. Prefer it to a box
  around the outline.
- Recognised details as a rule (faces only): `"select": {"recognized": "hole", "diameter": 6, "through": true}` is
  every face of the body's holes of that size; also `fillet` (`radius`), `chamfer` (`distance`), `wall`
  (`thickness`), `boss`, `pocket`; hole `type` simple|counterbore|countersink, `depth`, `cb_diameter`,
  `cs_diameter`. `query_entities` takes the same keys in `filters`.
- `query_entities` with `detail: "compact"` answers each item as its `ref` and a few rounded numbers (`curve` or
  `surface`, `length` or `area`, `radius`, `start`/`end`, `center`, `normal`, `direction`, `point`: about a tenth of a full
  item); the page's `reference` holds the body's `geometry` and `placement` once, the token of every item with its ref.
  The live server counts those refs as given.
- Live server: a face/edge/vertex input is accepted when the connection was given that reference (by
  `entity_details`, `query_entities`, the selection or a change list) and its body still has the same key and
  placement; otherwise put its token in the call's `references`. A token needs only `ref`, `geometry` and
  `placement` (`document` is the bound one, `signature` is only used by `resolve_reference` with `remap`). A body
  that changed since makes the reference stale: ask for it again.
- Axes: `{"base": "x"}`, `{"edge": ref}` (a straight edge's line or a circular edge's centre axis), `{"face": ref}`
  (a cylinder's, cone's or torus's axis, or a planar face's normal), `{"sketch": id, "entity": line id}` or
  `{"feature": construction axis id}`, or written out: `{"direction": [x, y, z], "origin": [x, y, z]}` (origin
  optional).
- The construction `plane` feature's `mode: "point_normal"` goes through `point` square to `normal` (any axis form).

## Fitted references (meshes and scans)

- A mesh body (STL, OBJ, 3MF, a 3D scan) has no exact faces or edges: its "faces" are triangles. Planes and axes on it
  are fitted: `{"fit": {...}}` wherever a plane or an axis is taken (Align's from/to plane and line, Move's axis, a
  sketch's plane, construction planes and axes, mirror, split, patterns).
- Region from a seed: `{"fit": {"body": id, "seed": n, "tolerance": "10 deg"}}`; `seed` is a triangle index (the `n`
  of `<body>/face/<n>`, e.g. from the live selection). A flat grows while its facets face within the tolerance of the
  region's mean normal (default 10 deg; noise is averaged out, a sharp edge stops it). Or name the triangles:
  `"triangles": [n, [first, last], ...]`.
- Points: `{"fit": {"points": [[x, y, z] | vertex refs (a mesh's `<body>/vertex/<n>` is its node), ...]}}`: 3 or more
  for a plane (best fit, a stray point left out; its normal turns as the first three non-collinear points), 2 or more
  for `"of": "line"`. With `"body"` the points move with that body.
- Points by ordinal: `{"fit": {"body": id, "vertices": [n, [first, last], ...]}}` (node ordinals: a point cloud's points,
  whose bodies have no triangles to grow a region on; a mesh's nodes too) fits a plane, a `normal` or a `line`.
- Kinds (`"of"`): planes `plane` (default for a plane input) and `scan_axes`; axes `auto` (default for an axis input: a
  round region's axis, else the flat's normal), `cylinder` (a hole or a boss: tolerance neighbour to neighbour, default
  20 deg), `normal`, `wall` (a flat wall's long direction), `line` (points), `intersection` (`"planes": [plane, plane]`,
  any plane forms, fitted ones too: where they meet).
- `fit_reference` fits one now and returns it with its `result` plus `world` (origin, normal or dir, x, radius) and
  `quality`: `rms_mm`, `max_mm`, `used` of `total`, `extent_mm` and `grade` good | fair | poor. Poor means the region is
  not that shape (a curved region taken for a plane): pick elsewhere or lower the tolerance. Pass the returned ref on
  as it is: a feature keeps `result` (with the body key it was fitted on) and never fits again while the mesh is the
  same; a feature given a `fit` without one fits it and stores it.
- Standing a scan on the axes: `scan_axes {body}` (a mesh or a point cloud) lists the candidates, never one guess:
  `bases` with `kind`, quality and share. `method: "flats"`: flats found by mean shift of the area-weighted normals, the
  ones the whole scan lies behind first, then by area. `method: "plane"` (no flat by the normals, as on a point cloud or
  a scan with noisy normals): the dominant plane fitted by position (the densest band along the normals' main
  direction, least median of squares, grown to its 3-sigma inliers, kept only when flat), then the principal
  directions. `method: "pca"`: no plane either, the principal directions, the least spread first (the thin direction
  stands up). Each base has its `outline` (`size_mm` of the outline's minimum-area rectangle seen square to the base,
  `turn_deg` from the unsquared X to it, `unsquared_mm` the box the unsquared X gives; `squared: false` when the outline
  has no one clear rectangle, round or oval, and X stays unsquared) and its X `turns`: with `x:
  "outline"` (the default) the rectangle's long side and its quarter turns, then the wall directions; `x: "walls"` the
  walls' main direction (else the longest direction) and its quarter turns. Squaring matters: a few degrees off adds
  millimetres to every side of the part's box. `align_inputs` is a ready Align: `from_plane: {"fit": {"body", "of": "scan_axes",
  "base": 0, "turn": 0, "origin": "auto", "x": "outline"}}` onto `{"base": "xy"}` with `"frame": true` (origin and X onto
  the plane's too); its stored result keeps `outline`. Choose another with `base` / `turn` / `x`, `"flip": true` stands
  it the other way up, `origin` "base" (centred, on its base) or "centre" (the box centre; a principal base's default).
- Live server: a `seed` or `triangles` names no entity and needs no reference token (a triangle the user selected is
  the `n` of its `<body>/face/<n>`); vertex refs in `points` do, as any vertex input, so pass coordinates there.
- Align's `frame` (to a plane): the From plane's frame onto the To plane's, origin, normal and x; `offset` and `angle`
  then lift and turn it about the To normal.

## Meshes for printing

- Mesh bodies (STL, OBJ, 3MF, PLY) are edited as meshes, never turned into solids: `scale` (meshes and solids; `mode`
  factor | percent | axes (`factor_x/y/z`) | size (`size_x/y/z` mm, 0 keeps an axis; `lock` true scales all three by
  the first given), of the picked bodies' box together; `about` origin | centre | bed: the middle of its bottom, it stays
  on the bed), `mirror`, the patterns (`operation` new only) and `move` copies take meshes.
- `combine` with a mesh among target and tools is a mesh Boolean: the result is a mesh (a solid target becomes one),
  solids meshed at `tolerance` (0: automatic). A mesh with holes or non-manifold edges is refused: `mesh_repair` it first.
- `split` on meshes: `keep` both | above | below (along the plane's normal); a closed mesh's cut is capped, an open one
  (a scan) is clipped uncapped (result `uncapped`). `split_parts`: a mesh's disconnected shells (or a body's solids)
  become bodies, the largest keeping the node.
- `mesh_check` (read-only) per body: open edges and holes, non-manifold and flipped edges, degenerate and duplicate
  triangles, self-intersections, `closed`, `printable`. `mesh_repair` {weld (mm), clean, orient, fill_holes,
  max_hole_edges} stores its report (`repair`: before, after, counts) in the result; `mesh_simplify` {mode ratio
  (percent) | count | tolerance (mm), keep_borders} reports before/after and the surface moved (`simplify`).
- Print placement in the model: `drop_to_bed` {bodies, center} moves each body or component down (or up) until its
  lowest point is at Z = 0 (placed as it is, nothing rebuilt). Lay flat is `align` with `from: "plane"` on the face that
  goes down (a mesh triangle as a `fit` seed) onto `{"base": "xy"}`. Export-time placement (build_direction, drop_to_bed,
  center_xy on an STL/3MF export) leaves the model as it is.

## Feature conventions

- Primitives (box, cylinder, sphere, cone, torus, coil) sit on their `plane` at (`x`, `y`) in its frame and grow along
  its normal.
  - `box`: `length` along the plane's x, `width` along its y, `height` along the normal; a negative height grows the
    other way. `centered` (default true) centres the box in x and y only, never in height.
  - `cylinder` and `cone`: the axis is the plane normal, the base on the plane; a negative cylinder height grows the
    other way.
- `extrude`: `direction: "one"` pulls `distance` along the profile normal (`flip` reverses it); `"symmetric"` splits
  `distance` in half on each side; `"two"` uses `distance` and `distance2`. `extent: "all"` goes through everything; `"to_face"` (with
  `extent_face`) ends on that face, a planar one on its whole plane even when tilted; `"to_body"` (with
  `extent_body`) ends where the extrusion meets that body. Up-to extents go one way, and a profile that partly misses
  the target is refused.
  `start: "offset"` moves the start by `start_offset` along the sketch normal, so one sketch can feed features at
  several heights; `start: "face"` starts at a parallel planar face. `taper` tilts the sides.
- `revolve`: `axis` and `angle` (default 360 deg); `symmetric` splits the angle.
- Creation features take `operation: new | join | cut | intersect` and optional `targets`. Without targets, every body
  the new material touches takes part, and the ones that did are written back into the op. Named join targets take
  the material even where it does not touch them: a body may hold several separate solids (three screws, a word's
  letters). A cut that parts a body keeps the pieces in it; `split` makes separate bodies.
- Patterns: `count` includes the original, which stays where it is; `pattern_rect` steps `spacing` along `axis` (and
  optionally a second direction), `pattern_circ` spreads the copies evenly over `angle` about `axis`. With
  `operation: join` the copies join the targets instead of becoming bodies; `targets: [<the original>]` makes the
  original and its copies one body (without targets only bodies the copies touch take them).
- `pattern_points` copies `bodies` to `points` (sketch points, vertices or points in space): the bodies stand at the
  first point and a copy goes to every other one; `from: "origin"` when they were modelled at the origin (then every
  point gets a copy). One boss or hole tool and a points-only sketch replace a step per point.
- `combine`: `target` may list several bodies: `cut` and `intersect` work on each of them, `join` makes the first one
  body with the others and the tools.
- Construction `axis` in `mode: "two_points"` (and `point` in `mode: "normal"`) take vertices, sketch points
  `{sketch, point}` or points in space: `"point/x,y,z"`, `{"point": [x, y, z]}` or `[x, y, z]`.
- `hole` takes the same points. A sketch point drills into the material behind its sketch; a vertex or a point in
  space drills into the nearest body's face along its inward normal (`targets` narrows the bodies), or along
  `direction` when given (any axis form, e.g. `{"direction": [0, 0, -1]}`); `flip` reverses either.
- Sketch `patterns`: `{"id", "seeds": [entity ids], "inputs": {"count", "rows", "dx", "dy"}}` repeats the seed curves in
  rows and columns, `{"polar": true, "count", "angle", "cx", "cy"}` about a centre; inputs may be expressions (a
  parameter for the count). The copies are made when the sketch is computed; its `id` shares the sketch's id space.
- `move`: with `rotate: true` the bodies first turn by `angle` about `axis`, then move by `dx dy dz` in world axes;
  `copy: true` keeps the original.
- `feature` and `feature_edit` take `suppress_if`, an expression over the parameters: while it is true (nonzero) the
  feature is suppressed, and a parameter change that flips it regenerates (`"joint_type == 1"`, `"joints < 3"`);
  `feature_edit` with `suppress_if: ""` removes it. What it last made is kept for when it comes back.
- Locked bodies (`appearance` `locked: true`, everything under a locked component, a drawing layer locked in its
  file; `context` nodes report `locked`) are not changed, moved (`transform`, `reparent`) or removed: such a command is
  refused naming the body.
  They still serve as references and sources of copies, and automatic join/cut targets leave them out.

## New bodies: names, colours, components

- A body made from scratch is named after its feature (`name`); several are numbered "Board screw 1", "Board screw 2".
- Copies and pieces (patterns, mirror, move with copy, split) are named after their source ("Screw" -> "Screw 2") and
  go into its component with its colour.
- `feature` takes `body_name` (several bodies are numbered; `{n}` marks where the number goes), `color` `[r, g, b]` in
  0..1 and `parent` (a component id) for the bodies it makes, applied in the same step. A feature that makes no new
  body says so in `warnings`.
- `feature` and `sketch` take `component`: the component they are made in. New bodies (and a construction plane or
  axis) go into it and stay there when the feature regenerates; `parent` still moves the bodies afterwards. A sketch,
  plane or axis made in a component moves with it when the component moves later (`transform`, `reparent`), as its
  bodies do, and features made afterwards read it where it is now.
- `rename`, `appearance` and `reparent` take `targets` (a list) instead of `target`; `rename` then numbers the names.

## Batches

- `model_batch` runs up to 100 typed steps atomically. `@{<step id>#/<path>}` (or `@{<step id>/<path>}`) is a value
  from an earlier step's result; the path starts at that result: `@{cabin#/body_ids/0}`, `@{group#/component_id}`.
- `@{<step id>#/body_ids/*}` is the whole list wherever a list is accepted: as the list itself (`"targets":
  "@{row#/body_ids/*}"`) or spliced into one (`"targets": ["@{cabin#/body_ids/0}", "@{row#/body_ids/*}"]`).
- A reference may name a step of an earlier batch on the same connection, when this batch has no step with that id
  (an id this batch defines is always its own step, so a reference to a later one is an error).
- The batch's `parent` is the default component for every body its feature steps make; its `component` the default
  component its feature and sketch steps are made in. A step that makes no body (a fillet, a join) ignores the default
  without a warning; it warns only when the step set body_name, color or parent itself.
- A failing step discards the whole batch and names the step (`failed_step`; its receipt in `steps` has state `failed`
  and the error); inputs and backward references are checked before anything runs. Every step's new and changed solids
  must pass solid validation, as a single `feature` call's do, so an invalid body fails the step that made it even when
  a later step would have used it up.
- `validate: "final"` checks only the batch's end state, for a change that passes through a broken state (a cut moved
  off the part and back, a parameter changed before the sketch that follows it): the steps record their regenerate
  errors instead of failing (a step's result lists them in `errors`), and at the end every feature, sketch and parameter
  must be as sound as before the batch and every changed solid valid. A failure there is `failed_step: "final"` with
  `final_check.errors` naming each item that failed and why; it is still one atomic step, nothing is kept.

## History and files

- Headless scripts can set `OPAD_DETERMINISTIC=<seed>` for `opad-cli` / `opad-cli mcp`: ids then follow from the seed,
  the command and the document's state, and timestamps are fixed, so the same script writes the same file (one seed
  per document).
- `undo` and `redo` (live) step the document's history as Edit > Undo does, one step at a time, whoever made it; they
  need `expected_revision` and `request_id`, and not during a transaction.
- `export` inside a transaction writes its staged state; outside, the document. STEP files are reproducible: the
  header carries the document's last change time and the file's name, so the same document exports the same bytes.
- Meshes for a printer (`stl`, `3mf`, `obj`, `ply`; world mm, 3MF and PLY with shared vertices): `build_direction`
  (as `validate` print takes it: "+x".."-z" or [x, y, z], up from the bed) is turned to +Z, or `bed_face` (a face
  reference) is laid down on the bed; `drop_to_bed` puts the lowest point at Z = 0 (the default once turned) and
  `center_xy` the box's middle at X = Y = 0. Everything exported turns together; `per_body` STL files are dropped and
  centred one by one. The result's `placement` gives `up`, `rotation` (3x3 rows), `translation` and the `bbox`
  written (per file under `files`). Check first with `validate` print and the same `build_direction`.
- Exploded views: `explode` lists the units (what moves together) and their moves at `t` (0 assembled, 1 exploded).
  `levels` is how deep components split (0 = all); `keep` holds a component together (a PCB), `split` spreads its
  parts beyond the level (screws), `groups` move node lists as one, small parts ride on what they touch; `mode`
  radial, axis or stack (along `axis`). `name` saves it as a view op, `view` + `update` saves into that view (an
  `edit`). `measure` and `render` take `explode` (a view id or the spec) and see the parts where they are drawn.
- `import` with `link: true` links the file instead of copying it (a bought part, a KiCad board, a picture to design
  around): the document records where it is and its hash, and reads it whenever it opens. Its parts are read-only:
  use them as references, sketch projections and tools (`combine` cut with `keep_tools: true`); a feature that would
  change, move, copy or consume one is refused ("embed the file first"), and automatic join/cut targets skip them.
  Status, sync (after the file changed), embed (an editable copy) and pack (a copy in `assets/`) are the `opad-cli
  asset` command.
- Pictures (`.png .jpg .bmp .gif .webp`) import as a flat canvas on XY at the picture's resolution (96 dpi unless the
  file says), or on `plane` at `width` mm (with `center: true` its centre on the plane's origin). The headless `canvas`
  command places it in its plane (`set`: `x`, `y` of its centre, `width` or `height` keeping its proportions, both to
  stretch it, `angle` in degrees), calibrates it (`points` [a, b] of it and their real `distance`), aligns it
  (`points` [a, a_to, b, b_to]: its points onto model points), sets its flags (`set`: `selectable`, `display_through`,
  `flip`), replaces its picture in place and turns a sketch's backdrop images into canvases (`from_backdrop`); `info`
  reports all of it. Opacity and lock are `appearance`.
- Which feature made a face: `entity_details` of a face or edge has `created_by` (`op`, `name`, `kind`, `category`:
  body, boss, pocket, hole, groove, fillet, chamfer, shell, draft, press_pull, pattern, mirror, combine, split,
  transform or imported). `related` with `refs` lists, for the picked faces/edges, each owning feature with every
  face it made on those bodies (`refs`, `count`), the one holding the whole selection first: "delete the boss" is a
  `delete` of that feature's `op`. Copies (pattern, mirror, move with copy) are the copying feature's, with `via`
  naming the source's feature; `merged` marks a face that a Boolean made one with an older coplanar face (it is
  listed under the older feature). Imported bodies have no history: their faces belong to the import.
- `related` also lists what the geometry shows, on any solid (imported ones too): `hole` (params diameter, depth,
  through, type, cb_/cs_diameter), `fillet` chains (radius, convex), `chamfer`, `boss`, `pocket`, `wall` (thickness),
  `tangent` chains, `loop`s of edges, and `similar` rules ("All holes Ø6 through"). Groups holding the picks come
  after a feature that made part of the body and before the one that made all of it. A body picked whole with
  `kinds` lists every group of those kinds. To delete a detail of an imported body, run the feature `remove_faces`
  with its faces (or a `recognized` rule): the faces around it are extended to close the gap.

## Git

- The git tools work on a repository: headless, the one `repo` names (a folder or file inside it); live, the bound
  document's (save it first; writes need edit access and a `request_id`). Read: `git_status`, `git_log`,
  `git_branches`, `git_diff` (line counts per file and OPAD's semantic diff of each `.opad`). Write: `git_init`,
  `git_fetch`, `git_branch_create`, `git_switch`, `git_commit`, `git_merge`, `git_merge_abort`, `git_resolve`,
  `git_pull`, `git_push`, `git_tag`. A refusal is `{error: {code, message, next}}`: read the message, it says what to do.
- Protected branches are the user's (OPAD Preferences > Version control > Branch protection; default `main` and
  `master`): commits to them and merges into them are refused (`protected_branch`), pushes of them when the user set
  that. Do not ask to get around it: `git_branch_create` a branch of your own (it switches to it), commit there, push
  it, and tell the user it is ready to merge. A fast-forward `git_pull` of a protected branch is allowed.
- `git_init` (live) on the document's folder refuses (`shared_folder`) when other files share it: ask the user, then
  call it again with `own_folder: true` (the document moves into a new folder of its own first, `moved_to`) or
  `own_folder: false` (the repository takes in the whole folder).
- `git_init` writes OPAD's `.gitignore` block (an existing `.gitignore` keeps its own lines): by default the groups
  `models` (exported STEP, IGES, STL, 3MF, OBJ, glTF, PLY, VRML), `drawings` (DXF, DWG, SVG, PDF), `images` (PNG),
  `opad` (temporary saves, merge leftovers, caches) and `system` (Thumbs.db, .DS_Store...); `simulation` (solver results)
  is off. `ignore: false` writes none, `ignore: ["opad", "system"]` only those groups (`ignore_groups` in the result).
  Files a document links (a linked STEP, image or drawing) stay tracked whatever their type: `git_commit` and
  `git_init` with `paths` keep a `!/<path>` line for each in OPAD's block and stage the `.gitignore` with them (unless it
  had other changes), so an export is ignored and an asset is not. Do not edit those blocks by hand.
- File size: GitHub refuses any file over 100 MB. `git_commit` refuses a staged file over that (`file_too_large`,
  unstaged again) unless `allow_large`, and from 50 MB lists `size_warnings`. `size` tells what makes an `.opad` big,
  entry by entry: a scan whose import was deleted, or results later changes replaced, stay in the body store until
  cleaned. Cleaning is the user's: File > File size in OPAD (one undoable step), or `optimize` on a closed file
  (headless). A big scan is better linked (`import` with `link`).
- `git_commit` stages exactly `paths` (or everything with `all`); it refuses an empty commit. `git_switch`,
  `git_merge` and `git_pull` refuse uncommitted changes rather than carry or discard them: commit first.
- Merges of `.opad` files go through OPAD's record-aware driver. Preview first (`preview: true`): it lists what
  comes in and the conflicts the driver would stop on. A stopped merge (`state: conflicts`): `git_resolve` the file
  without `keep` or `choices` to list its conflicts, then decide them (`keep` ours|theirs, or `choices` per index),
  then `git_commit`; or `git_merge_abort`. When both sides changed the design (`regenerate_after`), run `regenerate`.
- Not offered: force push, reset, rebase, deleting branches or tags, clean, stash drop, discarding changes, history
  rewrites. If one is truly needed, it can be done with the git CLI, but only after asking the user and getting
  explicit confirmation, and only when needed.

## Motion and simulation

- Parts are bodies or components; everything under a part moves with it. `joint` joins two parts: `kind`, `part` (what
  moves), `base` (what it moves on; omitted: the node `at` is on, else the world), `at` (the joint's frame). A frame is a
  face, edge or vertex reference (a circular edge: its centre and axis, the axis pointing out of the flat face it borders;
  a cylinder or cone face: its axis at the face's middle; a planar face: its centre and outward normal), an axis
  (`{"base": "z"}`, `{"direction", "origin"}`) or `{"origin": [..], "z": [..], "x": [..]}`; `flip`, `offset` (mm along
  z) and `x` adjust it. z is the joint's axis.
- Kinds and their coordinates (degrees and mm): `revolute` (rotation about z), `slider` (translation along z),
  `cylindrical` (rotation, translation), `pin_slot` (rotation about z, translation along x), `planar` (x, y, rotation in
  the plane normal to z), `ball` (none tracked), `screw` (rotation; advances `pitch` mm per turn), `rigid` (none),
  `ground` (fixes `part` where it is; `rigid` and `ground` need no `at`). A part joined to nothing that holds it keeps still while its mechanism moves
  around it; ground one part of every mechanism.
- `at_part` snaps: the part moves so its own frame meets `at`, turned against it (faces meet; `mate: false` keeps them
  the same way), at `angle` (deg) and `offset` (mm). A knob into a panel's hole: `at` the hole's rim edge on the panel's
  face, `at_part` the rim of the knob's shaft end, `offset: -depth` to sink it in. Check the result's `frame` and `values`.
- Relations couple two joints' coordinates, counted from where they are when made: `gear` (`teeth: [t1, t2]`, ratio
  -t1/t2; `internal: true` +t1/t2; or `ratio`), `rack_pinion` (`radius` = pinion pitch radius: mm per radian), and
  `lead_screw` (`lead` mm per turn of the first). `joints: [first, second]`. Planet gears: `carrier: <arm part>` counts
  both joints' turns relative to the carrier arm (sun-planet and planet-ring pairs of a planetary set).
- `limits: {"rotation": [-90, 90]}` bounds a coordinate (driving past a limit stops there and says so); `locked: true`
  holds a joint at its values. `joint` with `id` changes name, limits, lock, drive, spring, friction, pitch or ratio, and re-anchors
  it with `at`, `part` or `base` (parts, values, poses and limits stay; `base` is kept unless given).
- `joint_set` drives joints (`values: {joint: 30}` or `[rotation, translation]`, null leaves one free) or drags a part
  (`part` + world `matrix`); every other part follows through the joints and one pose op is written (`preview: true` only
  reports). A position the joints cannot reach is refused with the joints that cannot all be met. Live, a preview is
  also staged (state `staged`, `preview_id`, no revision or request id needed): `viewport_image` with that `preview_id`
  renders the trial pose, `preview_commit` applies it, `preview_cancel` or the next write drops it. Inside a
  transaction (or with view-only access) a preview only reports.
- `mechanism` lists joints, values, which coordinates are free, degrees of freedom and redundant equations (the
  ground's are not counted; `redundant_joints` names the joints that repeat others, e.g. the one closing a loop).
- Gears for mechanisms: `feature kind=gear` (`type` spur | internal | rack, `module`, `teeth`, `width`, `bore`,
  `phase`). Pitch diameter = module x teeth; two spur gears mesh with their centres the sum of their pitch radii apart
  (an internal pair: the difference) and the second's `phase` = 180 + 180/teeth deg when it sits on the first's +X side.
- `study` runs and records an analysis (`kind`, `settings`; `id` runs one again; `series: true` returns sampled curves,
  `pose_at: t` writes the parts' pose at that time):
  - `motion` (kinematic): `duration` s, `frames`, `drivers: [{"joint", "coordinate"?, "to": 360 (from its value now;
    `profile`: linear | smooth | cycloidal) | "speed": deg/s or mm/s | "expr": "360 deg * t" | "table": [[t, v], ...]}]`,
    `traces: [{"part", "point": [x, y, z] now, "name"}]`. Without drivers, joints with a position or speed `drive` run.
    Returns each coordinate's range, speed and acceleration, and the traced paths. `clearance: true` (or `{"a", "b",
    "ignore", "clearance_mm"}`: bodies or components; a alone: against the mechanism's other bodies) checks every frame:
    `clearance.status` collision | too_close | clear, `first_collision` (t, pair, kind intersecting | touching | inside,
    `volume_mm3`, `depth_mm`, `at_limit`: joints of the pair held at a limit then), `min_distance_mm` and `closest`
    (exact), `too_close` pairs, and the series "Minimum distance" (meshes: within
    `mesh_tolerance_mm`, over 1 mm up to 5% high). Pairs already touching at the start (a pin in its bore)
    are listed in `in_contact_at_start` and not followed; collisions between frames are not seen (raise `frames` for
    fast motion). `contact_tolerance_mm` (default 0) makes faces that touch, or overlap no deeper than that (a hard
    stop meshed a hair into its seat), a contact instead of a collision: `contacts` (pair, t, frame, kind,
    `depth_mm`, `at_limit`, `expected` when a joint of the pair is at its limit), `contact_pairs`, and status `contact`
    when nothing else is found; the closest approach leaves those pairs out. 0.05 mm suits printed and machined stops.
  - `id` with `settings` merges them key by key (an array, such as drivers, is replaced whole; null removes a key).
  - `dynamic` (Project Chrono): masses and inertias from the solids and their materials (steel when none, said in
    warnings), `gravity` (true: 9.81 m/s2 down -Z; false; or [x, y, z] mm/s2), joints with their `drive` (`mode`
    position deg|mm, speed deg/s|mm/s, torque N.mm, force N; `value`, `expr` of t, or `to`), `spring` (stiffness N/mm or
    N.mm/deg, damping, `rest`), `friction` (N.mm or N), `contacts` (true or [parts]: their meshes collide; jointed pairs
    and the ground's bodies are kept apart where joined), `friction`/`restitution` of contacts, `free: [nodes]` (bodies
    with no joint that fall freely), `step` s. Outputs joint values, reaction forces and torques, motor torque and power,
    relation tooth forces, kinetic/potential/total energy, contact count and traces. Bodies in no joint stay put (ground).
  - `static` and `modal` (Netgen + CalculiX's ccx): `case` (load case, default the first), `bodies` (default the bodies
    the loads name; bodies touching along faces are bonded), `mesh_size` mm, `modes` (modal), `materials` overrides
    (`{"all" | body: {"E", "nu", "density", "yield"}}`). Static returns max von Mises and displacement with where, per
    body safety factor against yield, support reactions and bolt stresses; modal the natural frequencies (Hz).
  - Printed parts (FFF/FDM), `static` and `modal`: `print` makes the bodies printed: `material` (pla, petg, abs, asa,
    pc, pa, pla-cf, petg-cf, pa-cf, tpu, or `{"base", "E", "nu", "kt", "kz", "X", "Y", "Z", "S", "C", "density"}` from
    your own test bars: E along a road; kt, kz its share across a road and between layers; X, Y, Z tensile strengths
    along, across, between layers; S shear; C compressive), `build_direction` [x, y, z] (up from the bed), `layer_height`, `line_width`,
    `walls`, `top_layers`, `bottom_layers`, `infill` %, `pattern` (a slicer's name: grid, rectilinear, triangles,
    honeycomb, cubic, gyroid, lightning, concentric...), `infill_angle`, `flow`; or `profile`: a slicer's file
    (PrusaSlicer .ini, OrcaSlicer/Bambu .json, Cura .cfg, .3mf project, G-code) whose settings the keys given override.
    `print.bodies: {id: {...} | false}` overrides per body (with only `bodies`, only those are printed). Each body is
    split into walls, top/bottom skins and infill, each orthotropic in its own axes. The summary's `print` gives per body
    the regions' volume, stiffness and strength, `printed_mass_g`, and (static) `min_safety_factor` (Tsai-Hill in the layer, quadratic between layers),
    `fails` (along the roads | across the roads | between layers | in compression | shear, and the region), `weakest_at`,
    `weakest_layer`; `render` with `study: {id, field: "failure_index"}` maps it (1 fails). Flat versus standing up is
    the usual question: run both build directions.
  - `thermal` (Netgen + CalculiX heat transfer): the case's thermal loads; `ambient` degC (25), `gravity` [x, y, z] (down,
    for natural convection; default -Z), `mesh_size`, `materials` (`{"all" | body: {"k" W/m.K, "cp" J/kg.K,
    "emissivity"}}`); `duration` s and `frames` make it transient, from the ambient temperature. Returns
    `max_temperature_C` (and where), per body max and mean, `heat_W`, `to_air_W`, `radiated_W`, `natural_convection`
    (h per face) and `fans` (fan, flow m3/h and CFM, pressure Pa, channel speed, Reynolds, h, air rise, the heatsink's
    fins and thermal resistance degC/W). Convection that depends on the temperatures is solved again until they
    settle (`solves`). `render` maps `field: "temperature"` (`t` or `frame` over time). `air: "cfd"` solves the air
    instead (OpenFOAM, `engines.cfd`; steady, one fan or one forced convection, heat in whole bodies; minutes, not
    seconds): `cfd: {cell_size mm, upstream, downstream, padding, flow_iterations, heat_iterations, streamlines}`; the
    summary adds the fan's `flow_m3h`, `inlet_static_Pa`, `outlet_air_C`, `heat_to_air_W`, `cells`, and `render` draws
    the streamlines (`field: "air_speed"` colours them by speed; `streamlines: false` hides them; `hide`/`ghost`: body
    ids left out or see-through). An enclosure (`cfd.enclosure` id, or found: the smallest shown body holding the
    loads' bodies; `false` turns it off) is solved inside with a margin of room, every body in it taking part: its
    vents are its holes, and each `fan` load is a disk with its curve (on a heatsink or heated body: against its
    upstream side, the fan's size; on any other body, e.g. a block standing for the fan: its middle, and that body is
    air); summary `enclosure`, `fans` (flow, pressure_Pa, disk), `vents` (air_in/out_m3h, outlet_air_C, heat_to_air_W).
    There the parts are CalculiX's (heat on faces too) coupled to the air's temperature (`air_passes`, `solve_changes_C`);
    no fans (or `cfd.buoyancy`): warm air rising; `cfd.radiation` (default on: view factors by rays; `"calculix"`: CalculiX's cavity, slow), `radiated_W`;
    `cfd.quality` quick | normal | fine. Boards: `materials: {id: {"pcb": {layers, copper_oz, coverage, thickness}}}` or
    `{"k": along, "k_through": across, "normal": [..]}` (default: its thinnest way).
  - `flow` (OpenFOAM, `engines.flow`; `unavailable.flow` says why not): steady, isothermal air or water through a part
    (a duct fitting, an adapter, a nozzle), k-omega SST with wall functions (laminar below Re 2000). Settings: `inlet`,
    `outlet`: the edges of the closed flat loop round each opening (the disc it bounds is the opening; a flat face's whole
    boundary is the end of a body that is the fluid), or one flat face as older studies give it (a duct's end rim, whose
    hole is the opening, or the end face of a body that is the fluid; both ends the same way). A loop in a wall faces out
    of the fluid away from the other opening; the inlet is where the air goes in. `flow: {value, unit: cfm | m3/h | l/s}` or `fan: {curve: [[q, p], ...] |
    free_flow, shutoff_pressure; unit (of q, m3/h default), pressure_unit (Pa | inH2O | mmH2O), speed %}` (or a fan
    library id) where the fan finds its operating point, `fluid` air | water, `ambient` degC (20), `quality` quick |
    normal | fine, `mesh` auto | axisymmetric | 3d, `extend: {inlet, outlet}` (diameters of straight pipe added before and
    after, 2 and 12 by default; 0 for none), `iterations`, `turbulence` auto | sst | laminar, `streamlines` (seeds across).
    A part round about the line between its openings' centres is solved as a 5-degree wedge (seconds to a minute), steps
    in its wall included (`plan.steps`); otherwise the full part (snappyHexMesh, minutes); `plan.why_3d` says why not
    round. The solve stops once the pressure drop has settled (probes every 10 iterations); a flow that keeps swinging a
    little about one state is averaged over its last 100 iterations (`averaged_iterations`, `pressure_drop_swing_pa`,
    `settled_by`: residuals | pressure drop | average). `run: false` checks the settings and openings and returns `plan`
    (mesh, mode, axis, openings with their `outline`, cells, `seconds_estimate`) without OpenFOAM. Summary: `pressure_drop_pa`
    (total pressure at the inlet face less that far down the outlet stub, the stub's own friction taken out: the
    fitting's loss as a handbook gives it), `pressure_drop_faces_pa`, `static_drop_pa`, `flow_m3s` (`flow_cfm`,
    `flow_m3h`; with a fan its operating point, `fan.operating_point`), `max_speed_ms` (and where), `loss_coefficient`
    (on the faster end's speed), `reynolds`, `recirculation: [{at, size_mm, length_mm, ring}]` (reversed flow touching
    a wall: a ring all round in a wedge), `converged`, `pressure_drop_change_pa`, `warnings`. Series along the flow
    (`t` = mm from the inlet face): Static/Total pressure (Pa), Mean/Max speed (m/s). `probes` give `velocity_ms`,
    `speed_ms`, `pressure_pa` at points in the fluid; `render` with `study: {id, field: speed | pressure}` draws a cut
    through the middle, the walls see-through (`walls: "hide"`), streamlines. `domain: "around"` puts the parts
    (`bodies`, default every shown solid) in a box with `direction` [x, y, z] and `speed` (m/s or {value, unit: m/s |
    km/h | mph}): `drag_n`, `pressure_drag_n`, `drag_coefficient_box` (on the parts' box seen along the stream).
  - `sweep`: another study (`study`: id or name) again over parameter values on copies of the document: `params:
    [{name, values: [numbers in its unit or expressions]} | {name, from, to, steps}]` (several: a grid), `objective:
    {of: summary key (max_temperature_C default), bodies: [ids] (their worst), goal: min | max}`, `refine` (one
    parameter: golden-section points), `screening` (settings merged in for the points, e.g. `{"cfd": {"quality":
    "quick"}}`) and `confirm` (the best again without it). Returns `points`, `best` (`params`, `objective`,
    `confirmed`); apply it with `param`. Make what to vary a parameter first (a box's `x`/`y`/sizes take expressions).
- `load` adds to a case (`case`, default "Load case 1") on faces (`on`: references or rules): `fixed` and `displacement` (`vector` mm), `force`
  (`vector` N, spread by area), `pressure` (`value` MPa into the face; negative pulls), `moment` (`vector` N.mm about the
  faces' centre), `gravity` (`vector` mm/s2) and `bolt_preload` (`on: [bolt body]`, `value` N; the shank is cut at its
  middle and the cut pulled together). Units are mm, N, MPa throughout. Thermal loads, in the same cases (each study
  takes its own kind): `heat` (`value` W into bodies `on: [body]` or through faces), `temperature` (`value` degC on
  faces), `convection` (`h` W/m2K, `"natural"` (from each face's tilt, size and the gap to the face it looks at), or
  `"forced"` with `velocity` m/s along `vector`; `ambient`), `radiation` (`emissivity`, default the material's;
  `ambient`) and `fan` (`on: [heatsink body]`, `fan`: an id (40x10, 40x28-server, 60x15, 80x25, 92x25, 120x25,
  120x25-high, 140x25) or `{"flow" m3/h | "cfm", "pressure" Pa | "mmH2O", "curve": [[m3/h, Pa], ...]}`, `vector` the
  air's way along the fins, `count`, `ambient` inlet degC): its plate fins are found in the geometry, the fan's curve
  meets the fins' pressure drop, and the air warms along them; the air is taken as ducted through the fins. `mechanism` reports which engines this machine has (`engines`; `unavailable` says why a study kind cannot run).
- Typical: ground the frame, joint the parts, `mechanism` to check the degrees of freedom, `joint_set` to try a
  position, a `motion` study for the travel, a `dynamic` study for forces, then `load` + `static` on the most loaded
  part with the reaction forces as its loads.

## Checking the result

- `sketch` results, and results of features that take a `plane`, include `frame`: the origin, x, y and normal the
  plane resolved to.
- Live write results include `changes.bodies`: for each body that command made, changed or moved, its tight
  `bbox` (min, max, size), `volume_mm3` and `valid`, so no `validate` round trip is needed after each step.
- A refused live edit names what failed, applied directly or with `preview: true` alike: a later feature it breaks
  ("A feature fails after this change: fillet 'Fillet 2' (<id>) failed: ..."), or an invalid body with the feature
  that last made it and the kernel's reasons ("Generated body failed solid validation: 'Arm' (<id>), made by fillet
  'Fillet 2' (<op>): self intersecting wire on 1 face"). A `sketch_edit` is refused when a feature downstream of the
  sketch fails this way.

- `validate` checks solids and reports volumes; `context` summarises the document (sections `nodes`, `features`,
  `sketches`, `parameters`, `errors`); `entity_details` and `query_entities` describe faces and edges with their
  reference tokens; `viewport_image` (live) and `render` return pictures.
- Sizes (`bbox` in results, properties, validate, measurements) are tight boxes of the exact geometry (a turned body
  in a union of many: the turned corners of its own tight box).
- Volumes, areas and centres of mass (properties, validate, `changes.bodies`, `entity_details`) are integrated span
  by span of every spline, so a profile made of a long spline reads its true area.
- `measure` is a read: no `expected_revision`, `request_id` or revision spent, unless `pin: true` (then it appends
  a measurement op like any write). `queries: [{kind, refs}, ...]` measures several at once and answers `results`
  in order (a failed one carries `error`). A distance is between the surfaces of what it names (a component: all its
  bodies): a body inside another reports the gap between their surfaces. Bodies 0 mm apart add `contact`:
  `touching`, or `intersecting` with `overlap_volume_mm3` and the `overlaps`.
  `approximate: true` with `tolerance_mm` means the exact search failed and the meshes' distance is given;
  `warnings` names a shape the kernel does not hold as valid when a distance comes out as 0.
- `validate` with `checks: ["interference"]` lists pairs of bodies that overlap (volume, box) and, with
  `clearance_mm`, pairs closer than that (`ignore` lists pairs meant to overlap); `checks: ["print"]` reports, per
  body, faces overhanging more than `overhang_deg` (default 45, from vertical) against `build_direction` ("+z"),
  the build-plate contact area, walls thinner than `min_wall_mm` (0.8) and thin features. Add "solid" for the usual
  validity page. A thin wall names both sides: `face` and `opposite_face` (with `point` and `opposite_point`), and
  `between`, each side's face with `created_by` (the feature or import that made it, as `entity_details` says), so
  `features` lists the features whose surfaces come too close (a shell against its block, a pocket against a rib).
  Sharp edges are not walls: a ray that leaves through a face sharing an edge with its own measures that edge's wedge
  (a pocket coming out of a slanted face), so it is left out (counted in `knife_edges`) unless the two faces are
  within 10 degrees of parallel.
- `clearance` (read-only) between two groups `a` and `b` (bodies or components): `min_distance_mm` and the closest
  pair, then the pairs across that intersect (overlap volume and box), touch, or come closer than `clearance_mm`,
  worst first and paged; `status` intersecting|touching|too_close|clear. An enclosure against a board assembly.
- `deviation` (read-only) checks reverse-engineering and print accuracy without exporting: how far `from` (a mesh or a
  solid, typically the scan) lies from `to` (the CAD rebuilt from it, or the design of a printed part; bodies or
  components on either side), signed per sampled point of `from`: + it lies outside `to` (material added), - inside
  (material missing). `tolerance` (mm, default 0.1) is the band counted in `stats.within_tolerance_pct`; `stats` also
  holds mean, median, rms, std_dev, min, max, max_abs and p90/p95/p99 of |d|; `histogram` (`from`, `to`, `bin_mm`,
  `counts`, `below`, `above`) and `worst` (the places beyond tolerance, worst first, clustered so they are apart:
  `position`, `value`, `nearest` on `to`, `points` in the cluster) say where. A scan's vertices are the samples (thinned
  evenly past `sample`, default 500000), a point cloud's points likewise (`from` only: a cloud has no surface to be `to`), a
  solid's faces are sampled by area; `sampling` says what was taken. Options:
  `both_ways` adds `reverse` (`to` against `from`: what the scan does not cover, filled holes), `max_distance` ignores
  points farther than that (noise, other parts; counted in `ignored`), `region` keeps faces of `from`
  (`"<body>/face/<n>"`) or a world box `{"min", "max"}`, `align: true` fits `from` onto `to` first (ICP,
  point-to-plane) and reports `alignment` (matrix, rms_before, rms_after, turned_deg) without moving anything: pass
  its matrix to `transform` (composed with the body's own placement) to keep it. Where `to` is open (a scan as the
  reference) the sign is undefined at its border: `sign_defined` false, `sign_note`, `sign_undefined` counts. A
  reverse-engineering pass: aim for a median |d| near the scan's noise and a high `within_tolerance_pct`, then fix the
  `worst` spots one by one.
- The `interference` feature keeps such a check in the timeline: `bodies` (all solids so far if none), `clearance`,
  `fail_on` (`nothing`, `interference` or `clearance`). Its result's `check` holds the report (status, pairs, overlap
  volumes, distances) and is computed again whenever those bodies change; with `fail_on`, a finding is the
  feature's error, so the edit that causes it reports it (and a live edit is refused).
- Write tools take `verbosity: "compact"`: `changes` then lists only that command's created, modified and deleted
  ids with counts (not the transaction's cumulative lists), references come without signatures, and model_batch
  drops its batch-wide `operation_ids` (each step receipt has its own). The default stays "full".
- Pictures: `views: ["iso", "front", "top", "right"]` gives one labelled grid (each view fitted; `views` in the result
  lists every cell's camera); `edges: true` (viewport_image) or `edge_lines: true` (render; there `edges` is the
  silhouette outline, on by default) draws the model's edges; `highlight: [refs]` tints faces and edges orange;
  `shading: "smooth"` shades curved surfaces smoothly. All are off by default.
- Point clouds are drawn as points (round splats sized from their spacing, lit by their normals, in their own colours).
  `cloud_color: "height"` colours them by height above a plane, blue low to red high with a legend: `height_plane` (any
  plane input; default each cloud's own dominant plane from `scan_axes`, heights into the material) ; the result's
  `cloud_height` gives `range_mm` (2nd to 98th percentile) and the plane(s). It shows a scan's flat as one colour and
  what stands off it, before and after an Align.

## Point clouds

- A raw scan opens or imports as one body of `representation: "points"`: a PLY without faces (ASCII or binary, with
  colours, normals and a scalar such as `scalar_intensity`), XYZ (x y z, then r g b or nx ny nz, told apart by their
  values), PTS (a count line, then x y z intensity r g b), CSV with a header row naming x, y, z, red..., E57 (every scan,
  placed by its pose, invalid points left out) or LAS (point formats 0-10; LAZ is refused: convert it first). `import`
  takes `scale` (mm per file unit; default E57 and LAS metres, the rest mm) and `up` (`"y"` turns a Y-up file to Z up).
  Far coordinates (survey data) stay exact: the points sit near zero and the body's placement carries the offset.
- A point is a vertex: `"<cloud>/vertex/<i>"` is point i (0-based). Clouds are measured, not modelled on: modelling
  features refuse them.
- `cloud` (a read; world mm): `action: "info"` gives the count, `bounds`, typical `spacing` and `attributes`;
  `"points"` pages points (`offset`, `limit` up to 100000, `next_offset`), optionally of a region; `"region"` takes
  `box: [[x,y,z],[x,y,z]]`, `sphere: {centre, radius}` or `plane` + `band` and returns `reference` (a region
  reference), `count`, `centre`, `bounds` and a `sample`; `"slice"` takes `plane` (`{origin, normal[, x]}` or a plane
  input) + `offset_along` + `band` (mm either side, default 0.25) and returns the points within the band (`uv` in the
  plane's `frame`, `points` in world mm) and, with `profile` (default true), `polylines` chained along the profile
  (`tolerance`, `gap` in mm; `closed` loops).
- A region reference names points by ordinal ranges: `{"body": <cloud>, "kind": "region", "vertices": [[first, last],
  ...]}` (inclusive). Features take it: `cloud_crop` `{region, keep: "inside" | "outside"}`.
- Cloud features (`feature`): `cloud_normals` (`neighbours`), `cloud_outliers` (`neighbours`, `ratio` in standard
  deviations), `cloud_downsample` (`voxel`, one measured point per voxel) and `cloud_crop` change the cloud in place
  (the timeline keeps the points as they were); `cloud_slice` (`bodies` one cloud, `plane`, `offset`, `band`, `count`,
  `spacing`) makes each slice a flat cloud on its plane (result `slices`: their frames). `cloud_sketch` (`body` a slice;
  or any cloud with `plane` and `band`) turns a slice into lines of a new sketch on its plane (`tolerance` mm thins
  them; `sketch_id` and `profile` {polylines, lines, points} come back): fit arcs, constraints and dimensions to them
  with `sketch_edit`, then extrude or revolve as usual.
- `export` writes clouds as `ply` (binary, every attribute), `xyz`, `pts`, `csv` or `e57` (metres), world mm.
- Standing a cloud on the axes: `scan_axes {body}` works on clouds too (their dominant plane by position, X squared to the
  outline); `viewport_image` / `render` draw them as points, `cloud_color: "height"` by height above a plane.

## Drawings

Drawings are file-level: the commands below are in the CLI, Python and the headless MCP server, not in the live tool
list (a live agent saves, and the drawing is made on the file).

- `sheet` adds a drawing sheet: paper `size` (A4 to A0, ANSI-A to ANSI-E; or `width` and `height` in mm),
  `orientation`, `standard` iso|asme, `projection` first|third angle (default by standard), the views' `scale`
  ("1:2") and title block `values`. Paper coordinates are mm from the sheet's bottom-left corner, y up.
- `sheet_view` adds a base view (`orient` front, top, right, iso, ... or `dir`/`up`; `select` nodes, default all;
  `explode` a saved exploded view's op id: its parts drawn apart with trail lines, from its camera unless orient/dir;
  `at` its centre on the paper; `scale` "sheet", "1:5" or "auto") or one projected from `parent` (`side` left, right,
  top, bottom or a corner such as top-right; `gap` mm between the frames, default 20). First angle: the view right of
  the front view shows the left side and the one below it the top; third angle the other way round. Projected views
  stay aligned with their parent and take its scale. The result's `frame` is the view on the paper: `box`, `at`,
  `scale`, and its `x`, `y` and `dir` in world coordinates.
- Views of a `parent` view (`kind`): `section` takes `cut`, the cutting line as points in the parent's view
  coordinates (model mm, the parent frame's `x`/`y`: `frame.centre` is the view's middle); two points a full section,
  more an offset or half section, or an aligned one (`aligned`, set by itself when a segment is inclined to the first:
  each segment revolved onto the first one's line). It is placed on the line's left (`flip: true`: its right) and seen
  from the other side in first angle; cut faces are hatched (ISO 128-50, automatic; `hatch` {pattern general|material|steel|copper|
  aluminium|plastic|insulation|glass, angle, spacing, thin fill|hatch, bodies {node: {...}}} to choose); `whole` lists
  nodes left uncut. The part property `section: false` (part_properties) leaves a body, or everything under a component,
  uncut in every section and broken-out section (shafts, pins, keys, fasteners); a view's `sectioned` lists nodes it
  cuts anyway. `detail` takes `center` and `radius` (view coordinates) and its own `scale`; `auxiliary` an
  `angle` (degrees on the sheet from the parent: it looks along that line, e.g. square to a slanted edge). Letters come
  automatically (A, B, ...; `letter` to choose). Any view takes `crop` [x0, y0, x1, y1] and `breaks` [{axis x|y, from,
  to, gap}] in its view coordinates (sheet_edit adds them later; `style` {break: freehand} draws their break lines as
  waves instead of zigzags). A base, projected or auxiliary view takes `breakouts` [{outline [[u, v], ...], depth}]
  through sheet_edit: broken-out (local) sections, where within the smooth closed curve through the outline's points
  whatever lies nearer the viewer than `depth` (along the frame's `dir`, model mm: `p . dir`) is taken away, the floor
  hatched and the cut's edge drawn as a thin break line.
- `sheet_item` adds a dimension measured in its `view` (`type` horizontal, vertical, aligned, radius, diameter or
  angle; `refs` two vertices or edges, one edge for its length, or one circle or cylinder; `aspects` start, end, mid
  or center per reference) or a note (`text`, `at`). A circle seen at a slant, or an angle between edges not parallel
  to the view, is refused: dimension it in a view along its axis. On a section's outline the cut's edges are no
  edges of the model: reference the faces they lie on (`project` gives them as the curves' `face`): a flat face seen
  edge on measures as its line, a cylinder seen from the side as its diameter. A dimension keeps the value it was made
  with (`result`); `sheet_info` gives the value now (`current`, `changed`), so model edits show as changed dimensions.
- More `sheet_item` kinds, each measured in its `view` from `refs` and kept with its `result`: `centermark` (a circle
  or its cylinder) and `centerline` (a cylinder from the side, two circles or two parallel lines; `extend` mm);
  `hole_callout` (a hole's wall or circle: diameter, depth or THRU, counterbore, countersink, drill point,
  "4×" for equal holes; `holes` lists a body's holes as recognised); `hole_table` (`at`: the view's holes tagged A1,
  A2, ... with their positions from the view's origin); `datum` (`letter` A-Z on an edge or face), `fcf` (feature
  control frame: `characteristic` position, flatness, perpendicularity, ..., `value`, `zone` diameter, `material` M|L|S,
  `datums` up to three letters such as "B(M)"; `place` alone for a frame without a leader) and `surface` (texture:
  `value` such as "Ra 1.6", `process` any|removal|no_removal); `dimension_set` (`type` ordinate|baseline|chain, `refs`
  the origin first then the features, `axis` horizontal|vertical). Dimensions take `precision` and `tolerance` {type
  sym|dev|limits|fit, plus, minus, fit: "H7"}. `sheet_datum_dimensions` dimensions a view's features (default its
  holes) from its datum symbols in one step (`type`, `datums`, `refs`).
- Parts lists and balloons: `sheet_item` `parts_list` (`bom` {mode top|parts, root}, `columns` item, qty, name,
  part_number, description, material, mass, vendor; `at`, `width`) numbers its rows 1, 2, ... and keeps them settled
  in `numbers`, so a row keeps its number while parts come and go (`sheet_edit` `renumber: true` numbers them again);
  `balloon` (`refs` one face, edge or vertex of a part, `list`, `qty`) shows its part's row number; `sheet_balloons`
  balloons the parts a view shows that have none yet in one step (`view`; `all` every row again; `qty`), each beside
  the view on the side whose leader reaches an edge of its part that the view shows across the fewest other
  lines (another part's least of all; in an exploded view the parts where it draws them), inside the frame and off
  the title block, other views, tables and balloons, spread so none overlap,
  creating the parts list when the drawing has none. `revision_table` lists the drawing's issues.
- `sheet_issue` issues the next revision of a sheet's drawing (`rev`, default the next letter, I O Q S X Z skipped;
  `description`, `approved`, `date`): the record keeps every item's value and the views' fingerprints and frames,
  `freeze` (default true) stores the views' linework as body entries, so the revision draws as issued even after the
  model changes (`export` with `issue` writes it as issued); `out` writes its PDF as it then shows (the revision in
  the title block and revision table) and records the file's SHA-256. `tag` only records a tag name: the app's Issue
  revision… commits and tags in git, the command does not. `sheet_info` lists each issue with what changed since.
- In the app, Print… (Ctrl+Alt+P) prints the drawing's sheets at actual size or fitted, in black ink or colour.
- `sheet_edit` changes a sheet, view or item (`set`; null removes a field); moving a base view moves the views
  projected from it. A base view's `explode` (a saved exploded view's op id; null draws it assembled) keeps its side
  and draws the parts apart with trail lines; the views taken from it follow, and an update of that exploded view
  (`explode --view <id> --update`) moves the drawn parts with it. `delete` removes one; a deleted sheet takes its views
  and items with it.
- `part_properties` sets part properties on bodies or components (`part_number`, `description`, `material`, `density`
  g/cm3, `mass` g, `vendor`, `notes`, `bom` include|exclude|purchased, any other field); `properties` reports them as
  `part`, plus the `material` in force (the nearest one set upwards, else the file's), `density` and `mass` (g).
  `materials` lists the library ids; `materials --match <name>` maps a name; `appearance: true` colours as the material.
- `bom` lists parts with quantities (`mode` parts, top or indented; `root` a component), part properties and masses
  (`mass_error` says what is missing); identical parts are one row (same part number, or same solid and material).
  `format` csv gives spreadsheet text (`out` a file).
