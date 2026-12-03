// What each feature kind asks for (the spec table the UI builds its forms from) and how it is computed.
#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BOPAlgo_Alerts.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Defeaturing.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepAlgoAPI_Splitter.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepPrimAPI_MakeHalfSpace.hxx>
#include <BRepBndLib.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeSolid.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepFilletAPI_LocalOperation.hxx>
#include <BRepFilletAPI_MakeChamfer.hxx>
#include <BRepFilletAPI_MakeFillet.hxx>
#include <BRepGProp.hxx>
#include <GeomAPI_ProjectPointOnSurf.hxx>
#include <BRepGProp_Face.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepOffsetAPI_DraftAngle.hxx>
#include <BRepLib.hxx>
#include <BRepOffsetAPI_MakeOffsetShape.hxx>
#include <BRepOffset_MakeOffset.hxx>
#include <Geom2d_Line.hxx>
#include <Geom_BSplineSurface.hxx>
#include <Geom_ConicalSurface.hxx>
#include <Geom_CylindricalSurface.hxx>
#include <Geom_RectangularTrimmedSurface.hxx>
#include <GeomLib.hxx>
#include <BRepOffsetAPI_MakePipeShell.hxx>
#include <BRepOffsetAPI_MakeThickSolid.hxx>
#include <BRepOffsetAPI_ThruSections.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakeCone.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepPrimAPI_MakeRevol.hxx>
#include <BRepPrimAPI_MakeSphere.hxx>
#include <BRepPrimAPI_MakeTorus.hxx>
#include <BRepTools.hxx>
#include <BRepTopAdaptor_FClass2d.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <GCPnts_AbscissaPoint.hxx>
#include <GProp_GProps.hxx>
#include <gp_GTrsf.hxx>
#include <ShapeFix_Shape.hxx>
#include <Standard_Failure.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedDataMapOfShapeListOfShape.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopTools_ListOfShape.hxx>
#include <Geom2d_Curve.hxx>
#include <TopoDS.hxx>
#include <gp_Pnt2d.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Iterator.hxx>
#include <gp_Circ.hxx>
#include <gp_Pln.hxx>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <cstdio>
#include <set>
#include <sstream>
#include <tuple>

#include "engine.hpp"
#include "opad/assets.hpp"
#include "opad/design/sketch_reference.hpp"
#include "opad/checks.hpp"
#include "opad/mesh_edit.hpp"
#include "opad/geometry.hpp"
#include "opad/kernel_guard.hpp"
#include "opad/mesh_solid.hpp"
#include "opad/point_pairs.hpp"
#include "opad/scan_fit.hpp"

namespace opad::design {

// ---------------------------------------------------------------- specs
namespace {

InputSpec in(const char* name, const char* label, const char* type, json def = nullptr, const char* show_if = "", bool optional = false) {
  InputSpec s;
  s.name = name;
  s.label = label;
  s.type = type;
  s.def = std::move(def);
  s.show_if = show_if;
  s.optional = optional;
  if (optional) s.min_count = 0;
  return s;
}

InputSpec choice(const char* name, const char* label, std::vector<std::string> choices, const char* show_if = "") {
  InputSpec s = in(name, label, "choice", choices.front(), show_if);
  s.choices = std::move(choices);
  return s;
}

InputSpec pick(const char* name, const char* label, const char* type, int min_count, int max_count, const char* show_if = "") {
  InputSpec s = in(name, label, type, nullptr, show_if, min_count == 0);
  s.min_count = min_count;
  s.max_count = max_count;
  return s;
}

// Points picked in turn with `other`, one each: pairs by position (Align's point pairs).
InputSpec paired(InputSpec s, const char* other) {
  s.pairs_with = other;
  return s;
}

// A selection whose first pick hands over to the next input, as Fusion's Combine goes from the target to the tools (TODO 11
// P3); more can still be picked after clicking its box again.
InputSpec advancing(InputSpec s) {
  s.advance = true;
  return s;
}

// An edge input that also takes faces: a picked face stands for its sharp edges (fillet and chamfer, as Fusion does).
InputSpec with_faces(InputSpec s) {
  s.faces = true;
  return s;
}

// A face input that also takes an origin or construction plane (offered in the view beside the faces).
InputSpec with_planes(InputSpec s) {
  s.planes = true;
  return s;
}

void with_operation(std::vector<InputSpec>& v, const char* first = "new") {
  std::vector<std::string> ops = {"new", "join", "cut", "intersect"};
  std::rotate(ops.begin(), std::find(ops.begin(), ops.end(), first), ops.end());
  if (std::string(first) == "join") ops = {"join", "new", "cut", "intersect"};
  if (std::string(first) == "cut") ops = {"cut", "join", "new", "intersect"};
  v.push_back(choice("operation", "Operation", ops));
  v.push_back(pick("targets", "Bodies to change", "bodies", 0, 0, "operation=join|cut|intersect"));
}

std::vector<FeatureSpec> build_specs() {
  std::vector<FeatureSpec> v;
  auto add = [&](const char* kind, const char* label, const char* icon, const char* group, const char* hint, std::vector<InputSpec> inputs, const char* operation = nullptr) {
    if (operation) with_operation(inputs, operation);
    v.push_back({kind, label, icon, group, std::move(inputs), hint});
  };
  const json xy = {{"base", "xy"}};
  auto placed = [&](std::vector<InputSpec> rest) {
    std::vector<InputSpec> a = {in("plane", "Plane", "plane", xy), in("x", "Position X", "length", "0 mm"), in("y", "Position Y", "length", "0 mm")};
    a.insert(a.end(), rest.begin(), rest.end());
    return a;
  };
  add("box", "Box", "box", "create", "A box on a plane at the position: length along the plane's X, width along its Y, height along its normal (a negative height grows the other way). Centred in X and Y only.",
      placed({in("length", "Length", "length", "20 mm"), in("width", "Width", "length", "20 mm"), in("height", "Height", "length", "20 mm"), in("centered", "Centred on the position", "bool", true)}), "new");
  add("cylinder", "Cylinder", "cylinder", "create", "A cylinder standing on a plane at the position; its axis is the plane's normal (a negative height grows the other way).",
      placed({in("diameter", "Diameter", "length", "20 mm"), in("height", "Height", "length", "20 mm")}), "new");
  add("sphere", "Sphere", "sphere", "create", "A sphere centred on a plane.", placed({in("diameter", "Diameter", "length", "20 mm")}), "new");
  add("cone", "Cone", "cone", "create", "A cone or a truncated cone standing on a plane at the position; its axis is the plane's normal.",
      placed({in("diameter", "Base diameter", "length", "20 mm"), in("top_diameter", "Top diameter", "length", "0 mm"), in("height", "Height", "length", "20 mm")}), "new");
  add("torus", "Torus", "torus", "create", "A ring centred on a plane: the ring diameter runs through the middle of the tube.",
      placed({in("diameter", "Ring diameter", "length", "40 mm"), in("section", "Section diameter", "length", "10 mm")}), "new");
  // The profiles hand over to the next input still empty (Up to face, Start face), so a face clicked for those is not taken
  // as one more profile; more profiles: the Profiles box again.
  add("extrude", "Extrude", "extrude", "create", "Pull sketch profiles or planar faces along their normal. Symmetric splits the distance in half on each side; a start offset moves the start along the sketch normal.",
      {advancing(pick("profiles", "Profiles", "profiles", 1, 0)),choice("start", "Start from", {"profile", "offset", "face"}),
       in("start_offset", "Start offset", "length", "0 mm", "start=offset"),pick("start_face", "Start face", "faces", 1, 1, "start=face"),
       // A start face that is curved or tilted to the axis: the start follows it, or is flat at its nearest or farthest
       // contact with the extrusion, or the profiles go onto its plane as a derived sketch (Sketch on face).
       choice("start_shape", "Start at", {"follow_face", "nearest_contact", "farthest_contact", "sketch_on_face"}, "start=face"),
       in("face_offset", "Offset from face", "length", "0 mm", "start=face"),
       choice("direction", "Direction", {"one", "symmetric", "two"}), choice("extent", "Extent", {"distance", "all", "to_face", "to_body"}),
       with_planes(pick("extent_face", "Up to face", "faces", 1, 1, "extent=to_face")), pick("extent_body", "Up to body", "bodies", 1, 1, "extent=to_body"),
       in("extend", "Extend the face", "bool", true, "extent=to_face"), in("extent_offset", "End offset", "length", "0 mm", "extent=to_face|to_body"),
       // A target that is curved or tilted to the axis: the end follows it, or is flat where the extrusion first touches it
       // or where all of it has reached it.
       choice("extent_end", "End at", {"follow_face", "nearest_contact", "farthest_contact"}, "extent=to_face|to_body"),
       in("distance", "Distance", "length", "10 mm", "extent=distance"), in("distance2", "Distance, other side", "length", "10 mm", "direction=two"),
       in("taper", "Taper angle", "angle", "0 deg", "extent=distance"), in("flip", "Flip direction", "bool", false)},
      "new");
  // "auto": Fusion's automatic operation, decided from the bodies around (extrude_operation) and written into the op as the
  // operation it was taken as. Not the default of the command (agents and scripts keep "new"); the panel starts with it.
  for (auto& i : v.back().inputs)
    if (i.name == "operation") i.choices.push_back("auto");
  add("revolve", "Revolve", "revolve", "create", "Turn sketch profiles about an axis.",
      {pick("profiles", "Profiles", "profiles", 1, 0), in("axis", "Axis", "axis"), in("angle", "Angle", "angle", "360 deg"), in("symmetric", "Symmetric", "bool", false)}, "new");
  add("sweep", "Sweep", "sweep", "create", "Move a profile along a path.", {pick("profiles", "Profile", "profiles", 1, 1), in("path", "Path", "path")}, "new");
  add("loft", "Loft", "loft", "create", "Blend through two or more profiles, in the order they are picked.",
      {pick("profiles", "Profiles", "profiles", 2, 0), in("ruled", "Straight sides (ruled)", "bool", false)}, "new");
  add("pipe", "Pipe", "pipe", "create", "A round section along a path.",
      {in("path", "Path", "path"), in("diameter", "Diameter", "length", "10 mm"), in("hollow", "Hollow", "bool", false), in("thickness", "Wall thickness", "length", "1 mm", "hollow=true")}, "new");
  add("coil", "Coil", "coil", "create", "A round or square section wound about the plane's normal at the position: springs, threads.",
      placed({in("diameter", "Coil diameter", "length", "20 mm"), in("pitch", "Pitch", "length", "5 mm"), in("turns", "Turns", "number", "5"),
              choice("section", "Section", {"circle", "square"}), in("size", "Section size", "length", "2 mm"), in("left", "Left-handed", "bool", false)}),
      "new");
  add("gear", "Gear", "gear", "create",
      "An involute gear on a plane at the position, its axis the plane's normal: a spur gear (tooth 0 along the plane's X), an internal ring gear "
      "(gap 0 along X, so a pinion meshes inside it) or a rack (teeth along X from the position, pitch line through it). Standard teeth: "
      "addendum one module, dedendum 1.25. Pitch diameter = module x teeth; two gears mesh at the sum (internal: the difference) of their pitch radii.",
      placed({choice("type", "Type", {"spur", "internal", "rack"}), in("module", "Module", "length", "2 mm"), in("teeth", "Teeth", "count", "20"),
              in("pressure_angle", "Pressure angle", "angle", "20 deg"), in("width", "Face width", "length", "10 mm"),
              in("bore", "Bore diameter", "length", "0 mm", "type=spur"), in("rim", "Rim diameter", "length", "0 mm", "type=internal"),
              in("height", "Rack height below the roots", "length", "5 mm", "type=rack"), in("phase", "Phase (turns the teeth)", "angle", "0 deg"),
              in("backlash", "Backlash", "length", "0 mm")}),
      "new");
  add("thicken", "Thicken", "thicken", "create", "Give faces a thickness: a solid skin over the picked faces.",
      {pick("faces", "Faces", "faces", 1, 0), in("thickness", "Thickness", "length", "2 mm"), in("flip", "Other side", "bool", false)}, "new");
  // A mesh body (STL, OBJ, 3MF ...) rebuilt as a solid: fitted planes, cylinders, cones, spheres and tori sewn along their
  // borders (opad/mesh_solid.hpp). Tolerance 0: 1/2000 of the mesh's size. The Mesh to solid command writes this when the mesh
  // is no extrusion or revolution (those become a sketch and that feature instead).
  add("mesh_solid", "Mesh to solid", "mesh", "create",
      "Rebuild mesh bodies as solids: regions of facets become planes, cylinders, cones, spheres and tori; the rest stays flat facets. A tolerance of 0 is automatic.",
      {pick("bodies", "Mesh", "bodies", 1, 0), in("tolerance", "Tolerance", "length", "0 mm"), in("angle", "Facet angle", "angle", "35 deg")},
      "new");
  // Point clouds (opad/point_cloud.hpp, design/cloud_features.cpp): each changes the cloud in place (the timeline keeps
  // the points as they were), except Slice, which makes the slices as new clouds lying on their planes.
  add("cloud_outliers", "Remove outliers", "cloud_outliers", "modify",
      "Drop the points of a cloud that stand apart from the rest: those whose mean distance to their nearest neighbours is over the cloud's mean by more than the ratio of standard deviations.",
      {pick("bodies", "Point clouds", "bodies", 1, 0), in("neighbours", "Neighbours", "count", "16"), in("ratio", "Standard deviations", "number", "2")});
  add("cloud_downsample", "Downsample", "cloud_downsample", "modify",
      "Keep one measured point per voxel (the one nearest the voxel's centre, with its colour and normal): a lighter cloud with the same shape.",
      {pick("bodies", "Point clouds", "bodies", 1, 0), in("voxel", "Voxel size", "length", "0.5 mm")});
  add("cloud_normals", "Estimate normals", "cloud_normals", "modify",
      "Give each point a normal from the plane through its nearest neighbours, turned consistently across the cloud (outward from its middle).",
      {pick("bodies", "Point clouds", "bodies", 1, 0), in("neighbours", "Neighbours", "count", "16")});
  add("cloud_crop", "Crop points", "cloud_crop", "modify",
      "Keep or delete a region of a cloud's points (a lasso, a brush or a box picked on it).",
      {in("region", "Region", "region"), choice("keep", "Keep", {"inside", "outside"})});
  // Edit point cloud (opad/cloud_edit.hpp, the app's mode of that name): points moved by brushes, deleted and added by hand,
  // stored compactly (moved ordinals with their offsets, deleted ranges, the new points) against the cloud as it was.
  add("cloud_edit", "Edit point cloud", "cloud_edit", "modify",
      "Sculpt a scan by hand: points pushed in or pulled out under a brush, smoothed onto their surface, deleted, and new ones added on the surface where the scan left a hole.",
      {pick("bodies", "Point cloud", "bodies", 1, 1), in("edit", "Changes", "cloud_edit", json::object())});
  add("cloud_slice", "Slice points", "cloud_slice", "create",
      "The points within a band either side of a plane, laid onto it as a 2D profile to sketch over or turn into sketch geometry; several slices step along the plane's normal.",
      {pick("bodies", "Point cloud", "bodies", 1, 1), in("plane", "Plane", "plane", xy), in("offset", "Offset", "length", "0 mm"),
       in("band", "Band (each side)", "length", "0.25 mm"), in("count", "Slices", "count", "1"), in("spacing", "Spacing", "length", "5 mm")});
  add("hole", "Hole", "hole", "create",
      "Drill at points: sketch points drill into the material behind the sketch; vertices and points in space into the nearest body's face (its inward normal), or along Direction when given.",
      {pick("points", "Points", "points", 1, 0), choice("type", "Type", {"simple", "counterbore", "countersink"}), in("diameter", "Diameter", "length", "5 mm"),
       choice("extent", "Extent", {"distance", "all"}), in("depth", "Depth", "length", "10 mm", "extent=distance"), choice("tip", "Bottom", {"flat", "angled"}, "extent=distance"),
       in("tip_angle", "Tip angle", "angle", "118 deg", "tip=angled"), in("cb_diameter", "Counterbore diameter", "length", "9 mm", "type=counterbore"),
       in("cb_depth", "Counterbore depth", "length", "3 mm", "type=counterbore"), in("cs_diameter", "Countersink diameter", "length", "10 mm", "type=countersink"),
       in("cs_angle", "Countersink angle", "angle", "90 deg", "type=countersink"), in("direction", "Direction (default: into the material)", "axis", nullptr, "", true),
       in("flip", "Flip direction", "bool", false), pick("targets", "Bodies to drill", "bodies", 0, 0)});
  add("fillet", "Fillet", "fillet", "modify", "Round edges; a picked face rounds all its edges.",
      {with_faces(pick("edges", "Edges", "edges", 1, 0)), in("radius", "Radius", "length", "2 mm")});
  add("chamfer", "Chamfer", "chamfer", "modify", "Bevel edges; a picked face bevels all its edges.",
      {with_faces(pick("edges", "Edges", "edges", 1, 0)), choice("type", "Type", {"equal", "two"}), in("distance", "Distance", "length", "2 mm"), in("distance2", "Second distance", "length", "2 mm", "type=two")});
  add("shell", "Shell", "shell", "modify", "Hollow a body; the picked faces are removed and become openings.",
      {pick("faces", "Faces to remove", "faces", 0, 0), pick("bodies", "Bodies to hollow (no opening)", "bodies", 0, 0), in("thickness", "Thickness", "length", "1 mm"),
       choice("direction", "Direction", {"inside", "outside"})});
  add("draft", "Draft", "draft", "modify", "Tilt faces about a neutral plane, for moulds.",
      {pick("faces", "Faces", "faces", 1, 0), in("plane", "Neutral plane", "plane"), in("angle", "Angle", "angle", "3 deg")});
  add("offset_face", "Press pull", "presspull", "modify", "Push planar faces in or pull them out.", {pick("faces", "Faces", "faces", 1, 0), in("distance", "Distance", "length", "5 mm")});
  // TODO 11 UI-97: deleting a detail of an imported or dumb body is an op in the timeline.
  add("remove_faces", "Remove faces", "removeFaces", "modify",
      "Delete faces and close the gap by extending the faces around them (holes, fillets, chamfers, bosses, imported details).", {pick("faces", "Faces", "faces", 1, 0)});
  // Scale (meshes too, mesh_features.cpp): by one factor, a percentage, a factor per axis, or to a size (the picked bodies'
  // box together; Lock proportions scales all three axes by the first size given). An older op has no mode: a factor
  // ("mode=|factor" holds while mode is missing).
  add("scale", "Scale", "scale", "modify",
      "Resize bodies and meshes: by a factor, a percentage, a factor per axis, or to a size in millimetres (0 keeps an axis as it is). "
      "About the origin, each body's centre, or the middle of its bottom (it stays on the bed).",
      {pick("bodies", "Bodies", "bodies", 1, 0), choice("mode", "Scale by", {"factor", "percent", "axes", "size"}), in("factor", "Factor", "number", "2", "mode=|factor"),
       in("percent", "Percent", "number", "100", "mode=percent"), in("factor_x", "X scale", "number", "1", "mode=axes"),
       in("factor_y", "Y scale", "number", "1", "mode=axes"), in("factor_z", "Z scale", "number", "1", "mode=axes"),
       in("size_x", "X size", "length", "0 mm", "mode=size"), in("size_y", "Y size", "length", "0 mm", "mode=size"),
       in("size_z", "Z size", "length", "0 mm", "mode=size"), in("lock", "Lock proportions", "bool", true, "mode=size"),
       choice("about", "About", {"origin", "centre", "bed"})});
  // Combine takes meshes (mesh_features.cpp): when any body is a mesh the Boolean is a mesh Boolean (Manifold), solids
  // meshed on a copy at the tolerance (0: automatic), and the result is a mesh.
  add("combine", "Combine", "combine", "combine", "Join, cut or intersect bodies; with a mesh among them the result is a mesh (solids are meshed at the tolerance).",
      {advancing(pick("target", "Target bodies", "bodies", 1, 0)), pick("tools", "Tool bodies", "bodies", 1, 0), choice("operation", "Operation", {"join", "cut", "intersect"}), in("keep_tools", "Keep tools", "bool", false),
       in("tolerance", "Mesh tolerance (solids)", "length", "0 mm")});
  add("split", "Split body", "split", "combine", "Cut bodies in two along a plane; a closed mesh's cut faces are capped. Keep both halves or one side.",
      {pick("bodies", "Bodies", "bodies", 1, 0), in("plane", "Splitting plane", "plane"), choice("keep", "Keep", {"both", "above", "below"})});
  add("split_parts", "Split into parts", "splitParts", "combine",
      "Make each separate piece of a body its own body: a mesh's disconnected shells, a body's separate solids.", {pick("bodies", "Bodies", "bodies", 1, 0)});
  // Print prep on meshes (mesh_features.cpp, opad/mesh_edit.hpp). Drop to bed places bodies as they are (Out::placed).
  add("drop_to_bed", "Drop to bed", "dropToBed", "body",
      "Move bodies straight down (or up) until their lowest point is on the bed (Z = 0), each by itself; optionally centred on the bed's origin too.",
      {pick("bodies", "Bodies", "bodies", 1, 0), in("center", "Centre on the bed", "bool", false)});
  add("mesh_repair", "Repair mesh", "meshRepair", "modify",
      "Make meshes printable: weld vertices, drop degenerate and duplicate triangles, turn every triangle outward and close holes. "
      "The result reports what was found before and what is left (open and non-manifold edges, self-intersections).",
      {pick("bodies", "Meshes", "bodies", 1, 0), in("weld", "Weld within", "length", "0 mm"), in("fill_holes", "Close holes", "bool", true),
       in("max_hole_edges", "Largest hole (edges, 0: any)", "count", "0", "fill_holes=true"), in("orient", "Fix orientation", "bool", true),
       in("clean", "Remove degenerate and duplicate triangles", "bool", true)});
  add("mesh_simplify", "Simplify mesh", "meshSimplify", "modify",
      "Fewer triangles with the same shape: to a share of the triangles, to a count, or as far as a tolerance allows (edges collapsed by least error).",
      {pick("bodies", "Meshes", "bodies", 1, 0), choice("mode", "Reduce to", {"ratio", "count", "tolerance"}), in("ratio", "Percent of triangles", "number", "50", "mode=ratio"),
       in("count", "Triangles", "count", "100000", "mode=count"), in("tolerance", "Tolerance", "length", "0.05 mm", "mode=tolerance"),
       in("keep_borders", "Keep open edges", "bool", true)});
  // name_map: words swapped in the copies' names ("R=L, Right=Left", or {"R": "L"} from an agent), and the component a copy
  // goes into, when its source's has a sibling of the swapped name (engine.cpp materialize). Used when the copies are made.
  add("mirror", "Mirror", "mirror", "pattern",
      "Mirrored copies of bodies. Swap in names (e.g. R=L, Right=Left) names each copy after its source with those words swapped, "
      "and puts it in the component whose name swaps so, beside its source's.",
      {pick("bodies", "Bodies", "bodies", 1, 0), in("plane", "Mirror plane", "plane"), in("name_map", "Swap in names", "names", "", "", true)}, "new");
  add("pattern_rect", "Rectangular pattern", "patternRect", "pattern", "Copies of bodies in rows and columns.",
      {pick("bodies", "Bodies", "bodies", 1, 0), in("axis", "Direction", "axis", json{{"base", "x"}}), in("count", "Count", "count", "3"), in("spacing", "Spacing", "length", "20 mm"),
       in("second", "Second direction", "bool", false), in("axis2", "Direction 2", "axis", json{{"base", "y"}}, "second=true"), in("count2", "Count 2", "count", "2", "second=true"),
       in("spacing2", "Spacing 2", "length", "20 mm", "second=true")},
      "new");
  add("pattern_circ", "Circular pattern", "patternCirc", "pattern", "Copies of bodies about an axis.",
      {pick("bodies", "Bodies", "bodies", 1, 0), in("axis", "Axis", "axis", json{{"base", "z"}}), in("count", "Count", "count", "6"), in("angle", "Total angle", "angle", "360 deg")}, "new");
  // mcp-eval 2026-10-06: the same boss at eight points took eight near-identical steps.
  add("pattern_points", "Point pattern", "patternPoints", "pattern",
      "Copies of bodies at points (sketch points, vertices or points in space): the bodies stand at the first point, or at the origin (Bodies stand at: Origin), and a copy goes to every other point.",
      {pick("bodies", "Bodies", "bodies", 1, 0), pick("points", "Points", "points", 1, 0), choice("from", "Bodies stand at", {"first_point", "origin"})}, "new");
  add("move", "Move / copy", "move", "body", "Move bodies by distances and an optional turn; the values can be expressions.",
      {pick("bodies", "Bodies", "bodies", 1, 0), in("dx", "X", "length", "0 mm"), in("dy", "Y", "length", "0 mm"), in("dz", "Z", "length", "0 mm"), in("rotate", "Rotate", "bool", false),
       in("axis", "Axis", "axis", json{{"base", "z"}}, "rotate=true"), in("angle", "Angle", "angle", "90 deg", "rotate=true"), in("copy", "Make a copy", "bool", false)});
  // A point, line or plane of the bodies (From) onto another (To): moved, turned, or both, as one; placed as they are, like a
  // linked file's Move (align_motion). Faces put together face each other; Flip lays them flush. Sketches take the same
  // inputs through align_sketch_plane.
  // Point pairs: points picked on the bodies (a scan) and the matching points on the target (its CAD body, another body, a
  // sketch), in turn; the rigid move that lines them all up best (opad/point_pairs.hpp), one stray pair left out.
  add("align", "Align", "align", "body",
      "Put a point, line or face of bodies or components onto another point, line or plane: a face on a face, an edge along an edge, a hole on an axis. "
      "Point pairs: points on the bodies and the matching points on the target, in turn (three pairs or more); the move that lines them all up best, a stray pair left out. "
      "3-2-1 steps: a primary plane onto a plane, a secondary line or plane that keeps it, a tertiary point or plane that keeps both.",
      {pick("bodies", "Bodies", "bodies", 1, 0), choice("from", "Align", {"plane", "line", "point", "point_pairs", "sequence"}), in("from_plane", "From face or plane", "plane", nullptr, "from=plane"),
       in("from_line", "From edge or axis", "axis", nullptr, "from=line"), pick("from_point", "From point", "points", 1, 1, "from=point"),
       paired(pick("from_points", "Points on the bodies", "points", 1, 0, "from=point_pairs"), "to_points"),
       paired(pick("to_points", "Matching points on the target", "points", 1, 0, "from=point_pairs"), "from_points"),
       in("drop_outlier", "Leave out a stray pair", "bool", true, "from=point_pairs"),
       in("primary_from", "Primary: plane of the bodies", "plane", nullptr, "from=sequence"), in("primary_to", "Primary: onto plane", "plane", nullptr, "from=sequence"),
       choice("secondary", "Secondary", {"line", "plane", "none"}, "from=sequence"),
       in("secondary_from_line", "Secondary: line of the bodies", "axis", nullptr, "secondary=line,from=sequence", true),
       in("secondary_to_line", "Secondary: onto line", "axis", nullptr, "secondary=line,from=sequence", true),
       in("secondary_from_plane", "Secondary: plane of the bodies", "plane", nullptr, "secondary=plane,from=sequence", true),
       in("secondary_to_plane", "Secondary: onto plane", "plane", nullptr, "secondary=plane,from=sequence", true),
       choice("tertiary", "Tertiary", {"point", "plane", "none"}, "from=sequence"),
       pick("tertiary_from_point", "Tertiary: point of the bodies", "points", 0, 1, "tertiary=point,from=sequence"),
       pick("tertiary_to_point", "Tertiary: onto point", "points", 0, 1, "tertiary=point,from=sequence"),
       in("tertiary_from_plane", "Tertiary: plane of the bodies", "plane", nullptr, "tertiary=plane,from=sequence", true),
       in("tertiary_to_plane", "Tertiary: onto plane", "plane", nullptr, "tertiary=plane,from=sequence", true),
       choice("to", "Onto", {"plane", "line", "point"}, "from=plane|line|point"), in("to_plane", "To face or plane", "plane", nullptr, "to=plane,from=plane|line|point"),
       in("to_line", "To edge or axis", "axis", nullptr, "to=line,from=plane|line|point"), pick("to_point", "To point", "points", 1, 1, "to=point,from=plane|line|point"),
       choice("motion", "Motion", {"move_and_rotate", "move", "rotate"}, "from=plane|line|point"), in("flip", "Flip", "bool", false, "from=plane|line|point|sequence"),
       in("offset", "Offset", "length", "0 mm", "to=plane,from=plane|line|point"), in("angle", "Turn about it", "angle", "0 deg", "to=plane|line,from=plane|line|point"),
       in("frame", "Origin and X onto the plane's too", "bool", false, "to=plane,from=plane|line|point")});
  add("remove", "Remove", "delete", "body", "Take bodies out of the design from here on (history is kept).", {pick("bodies", "Bodies", "bodies", 1, 0)});
  add("plane", "Construction plane", "plane", "construct", "A plane to sketch on or to mirror, split and draft about.",
      {choice("mode", "Type", {"offset", "angle", "midplane", "three_points", "point_normal"}), in("plane", "From plane", "plane", xy, "mode=offset|angle|midplane"),
       in("distance", "Distance", "length", "10 mm", "mode=offset"), in("axis", "About axis", "axis", json{{"base", "x"}}, "mode=angle"), in("angle", "Angle", "angle", "45 deg", "mode=angle"),
       in("plane2", "Second plane", "plane", nullptr, "mode=midplane"), pick("points", "Three or more points (best fit)", "points", 3, 0, "mode=three_points"),
       pick("point", "Through point", "points", 1, 1, "mode=point_normal"), in("normal", "Normal along", "axis", nullptr, "mode=point_normal")});
  add("axis", "Construction axis", "axis", "construct", "An axis to revolve or pattern about.",
      {choice("mode", "Type", {"edge", "two_points", "normal", "two_planes"}), in("edge", "Edge or round face", "axis", nullptr, "mode=edge"), pick("points", "Two or more points (best fit)", "points", 2, 0, "mode=two_points"),
       in("plane", "Plane", "plane", xy, "mode=normal|two_planes"), pick("point", "Through point", "points", 1, 1, "mode=normal"),
       in("plane2", "Second plane", "plane", nullptr, "mode=two_planes")});
  // Gap log #10: a check kept in the timeline, run again whenever its bodies change.
  add("interference", "Interference check", "interference", "construct",
      "Bodies that overlap, or come closer than the clearance, stored with the design and checked again whenever they change. With Fail on, a finding is an error.",
      {pick("bodies", "Bodies (all solids if none)", "bodies", 0, 0), in("clearance", "Clearance", "length", "0 mm"), choice("fail_on", "Fail on", {"nothing", "interference", "clearance"})});
  // TODO 11 P1: the primitives are placed in the view by a click and sized by the pointer, as their guides show.
  for (auto& s : v) {
    if (s.kind == "box") s.footprint = "rect";
    if (s.kind == "cylinder" || s.kind == "cone" || s.kind == "sphere" || s.kind == "coil") s.footprint = "round";
    if (s.kind == "torus") s.footprint = "ring";
  }
  return v;
}

}  // namespace

const std::vector<FeatureSpec>& feature_specs() {
  static const std::vector<FeatureSpec> specs = build_specs();
  return specs;
}

const FeatureSpec* feature_spec(const std::string& kind) {
  for (const auto& s : feature_specs())
    if (s.kind == kind) return &s;
  return nullptr;
}

std::string kernel_failure_text(const std::string& kind, const std::string& name) {
  const FeatureSpec* spec = feature_spec(kind);
  const std::string label = spec ? spec->label : kind;
  const std::string title = name.empty() ? label : label + " \"" + name + "\"";
  std::string hint;
  if (kind == "fillet" || kind == "chamfer")
    hint = std::string("the ") + (kind == "fillet" ? "radius" : "distance") + " is too large for these edges or the faces around them; try a smaller one, or " + kind + " the edges in separate features";
  else if (kind == "shell" || kind == "thicken" || kind == "offset_face")
    hint = "the thickness or distance is too large for the body's smallest details, or a face cannot be offset; try a smaller value, other faces, or do it before filleting";
  else if (kind == "draft")
    hint = "a face cannot be tilted about that plane; try a smaller angle or fewer faces";
  else if (kind == "sweep" || kind == "pipe" || kind == "loft" || kind == "coil")
    hint = "the section cannot follow the path or profiles (too large for a bend, or it runs into itself); try a smaller section or a smoother path";
  else if (kind == "remove_faces")
    hint = "the faces around them do not close the gap when extended; pick the whole detail, or fewer faces";
  else if (kind == "plane" || kind == "axis")
    hint = "its references do not define it (parallel or coincident picks); pick other references";
  else
    hint = "the shapes it combines only touch, run along each other or meet at a sliver; overlap them a little more, move them apart, or change the sizes";
  return title + ": the modelling kernel could not compute it with these inputs - " + hint;
}

json feature_specs_json() {
  json out = json::array();
  for (const auto& s : feature_specs()) {
    json inputs = json::array();
    for (const auto& i : s.inputs) {
      json j = {{"name", i.name}, {"label", i.label}, {"type", i.type}};
      if (!i.def.is_null()) j["default"] = i.def;
      if (!i.choices.empty()) j["choices"] = i.choices;
      if (!i.show_if.empty()) j["show_if"] = i.show_if;
      if (!i.pairs_with.empty()) j["pairs_with"] = i.pairs_with;
      if (i.faces) j["faces"] = true;
      if (i.optional) j["optional"] = true;
      if (i.type == "bodies" || i.type == "faces" || i.type == "edges" || i.type == "profiles" || i.type == "points") {
        j["min"] = i.min_count;
        if (i.max_count) j["max"] = i.max_count;
      }
      inputs.push_back(j);
    }
    out.push_back({{"kind", s.kind}, {"label", s.label}, {"group", s.group}, {"hint", s.hint}, {"inputs", inputs}});
  }
  return out;
}

// ---------------------------------------------------------------- geometry helpers
namespace {

gp_Pnt pnt(const Vec3& v) { return gp_Pnt(v[0], v[1], v[2]); }
gp_Vec vec(const Vec3& v) { return gp_Vec(v[0], v[1], v[2]); }

std::vector<TopoDS_Shape> solids_of(const TopoDS_Shape& s) {
  std::vector<TopoDS_Shape> out;
  for (TopExp_Explorer ex(s, TopAbs_SOLID); ex.More(); ex.Next()) out.push_back(ex.Current());
  return out;
}

// A body's shape: its one solid, or a compound of several separate ones (three screws, the letters of a word). A body
// may hold several solids: joining material that does not touch it, or a cut that parts it, keeps them in one body.
TopoDS_Shape bundle(const std::vector<TopoDS_Shape>& solids) {
  if (solids.size() == 1) return solids.front();
  TopoDS_Compound c;
  BRep_Builder b;
  b.MakeCompound(c);
  for (const auto& s : solids) b.Add(c, s);
  return c;
}

double volume_of(const TopoDS_Shape& s) {
  GProp_GProps g;
  BRepGProp::VolumeProperties(s, g);
  return g.Mass();
}

TopoDS_Shape compound_of(const std::vector<TopoDS_Shape>& shapes) {
  if (shapes.size() == 1) return shapes.front();
  TopoDS_Compound c;
  BRep_Builder b;
  b.MakeCompound(c);
  for (const auto& s : shapes) b.Add(c, s);
  return c;
}

TopoDS_Shape healed(const TopoDS_Shape& s) {
  if (s.IsNull()) return s;
  if (BRepCheck_Analyzer(s).IsValid()) return s;
  ShapeFix_Shape fix(s);
  fix.Perform();
  return fix.Shape();
}

// Why an offset join failed, as far as it can be told: the faces that come closer than `gap` to a face they do not touch
// (share no vertex with), closest first, as ": face 12 (plane) and face 4 (bspline) are 1.3 mm apart, ...". Their offsets
// run into each other, which the join cannot always close. Empty when there are none, or too many faces to look (> 400).
std::string close_faces(const TopoDS_Shape& body, double gap) {
  TopTools_IndexedMapOfShape faces;
  TopExp::MapShapes(body, TopAbs_FACE, faces);
  const int n = faces.Extent();
  if (n > 400) return {};
  std::vector<Bnd_Box> boxes(size_t(n) + 1);
  std::vector<std::set<int>> corners(size_t(n) + 1);  // vertex ids per face, to tell faces that touch
  TopTools_IndexedMapOfShape vertices;
  for (int i = 1; i <= n; ++i) {
    BRepBndLib::Add(faces(i), boxes[size_t(i)]);
    for (TopExp_Explorer v(faces(i), TopAbs_VERTEX); v.More(); v.Next()) corners[size_t(i)].insert(vertices.Add(v.Current()));
  }
  auto kind = [&](int i) {
    static const char* const names[] = {"plane", "cylinder", "cone", "sphere", "torus", "bezier", "bspline", "revolution", "extrusion", "offset", "other"};
    const int t = int(BRepAdaptor_Surface(TopoDS::Face(faces(i))).GetType());
    return std::string(t >= 0 && t < 11 ? names[t] : "other");
  };
  std::vector<std::tuple<double, int, int>> close;
  for (int i = 1; i <= n; ++i)
    for (int j = i + 1; j <= n; ++j) {
      if (boxes[size_t(i)].Distance(boxes[size_t(j)]) >= gap) continue;
      const auto& a = corners[size_t(i)];
      if (std::any_of(corners[size_t(j)].begin(), corners[size_t(j)].end(), [&](int v) { return a.count(v) > 0; })) continue;
      BRepExtrema_DistShapeShape d(faces(i), faces(j), Extrema_ExtFlag_MIN);
      if (d.IsDone() && d.Value() < gap - 1e-6) close.push_back({d.Value(), i, j});
    }
  if (close.empty()) return {};
  std::sort(close.begin(), close.end());
  std::string out = ": ";
  for (size_t k = 0; k < close.size() && k < 3; ++k) {
    const auto& [dist, i, j] = close[k];
    char mm[32];
    std::snprintf(mm, sizeof mm, "%.2f", dist);
    out += std::string(k ? ", " : "") + "face " + std::to_string(i - 1) + " (" + kind(i) + ") and face " + std::to_string(j - 1) + " (" + kind(j) + ") are " + mm + " mm apart";
  }
  if (close.size() > 3) out += " (and " + std::to_string(close.size() - 3) + " more pairs)";
  return out + ", closer than the thickness";
}

// A solid with negative volume is inside out (revolving the other way round, mirrored input).
TopoDS_Shape outward(const TopoDS_Shape& s) {
  if (s.ShapeType() == TopAbs_SOLID && volume_of(s) < 0) return s.Reversed();
  return s;
}

enum class BoolOp { Fuse, Cut, Common };

TopoDS_Shape boolean(BoolOp op, const TopoDS_Shape& a, const TopoDS_Shape& b) {
  TopTools_ListOfShape args, tools;
  args.Append(a);
  // A compound's parts go in as separate tools: OCCT merges overlapping tools, but parts that overlap inside one
  // compound argument made the cut a no-op (four counterbores 8.9 mm apart: "the cut does not touch any body").
  if (b.ShapeType() == TopAbs_COMPOUND)
    for (TopoDS_Iterator it(b); it.More(); it.Next()) tools.Append(it.Value());
  if (tools.IsEmpty()) tools.Append(b);
  auto run = [&](BRepAlgoAPI_BooleanOperation& algo, double fuzzy) -> std::optional<TopoDS_Shape> {
    algo.SetArguments(args);
    algo.SetTools(tools);
    algo.SetFuzzyValue(fuzzy);
    algo.SetRunParallel(Standard_True);
    algo.SetNonDestructive(Standard_True);
    algo.Build();
    if (!algo.IsDone() || algo.HasErrors()) return std::nullopt;
    algo.SimplifyResult(Standard_True, Standard_True);  // coplanar faces left by the cut are merged, like any CAD user expects
    return algo.Shape();
  };
  // Shapes that only touch or nearly coincide (a tool flush with a body's face, an extrusion ending on one, a tangent
  // round face) can defeat the kernel at the usual tolerance: tried again with a coarser one before giving up, rather than
  // handing the user the kernel's own message.
  for (const double fuzzy : {1e-6, 1e-5, 1e-4}) {
    try {
      std::optional<TopoDS_Shape> r;
      if (op == BoolOp::Fuse) { BRepAlgoAPI_Fuse f; r = run(f, fuzzy); }
      else if (op == BoolOp::Cut) { BRepAlgoAPI_Cut c; r = run(c, fuzzy); }
      else { BRepAlgoAPI_Common c; r = run(c, fuzzy); }
      if (r && !r->IsNull()) return *r;
    } catch (const Standard_Failure&) {
    }
  }
  throw Error("the boolean operation failed");
}

Bnd_Box box_of(const TopoDS_Shape& s) {
  Bnd_Box b;
  BRepBndLib::Add(s, b, Standard_False);
  return b;
}

// Body references -> distinct node ids, in pick order.
std::vector<std::string> body_ids(const Ctx& ctx, const json& refs) {
  std::vector<std::string> out;
  if (!refs.is_array()) return out;
  for (const auto& r : refs) {
    const std::string id = Ref::from_json(r).body;
    const Node* n = ctx.scene.node(id);
    if (!n) throw Error("a referenced body no longer exists");
    const std::vector<std::string> bodies = n->kind == Node::Kind::Body ? std::vector<std::string>{id} : ctx.scene.bodies_under(id);
    for (const auto& b : bodies)
      if (std::find(out.begin(), out.end(), b) == out.end()) out.push_back(b);
  }
  return out;
}

// Sub-shape references grouped by the body they belong to, keeping first-pick order of the bodies.
std::vector<std::pair<std::string, std::vector<TopoDS_Shape>>> by_body(const Ctx& ctx, const json& refs, TopAbs_ShapeEnum type, const char* what) {
  std::vector<std::pair<std::string, std::vector<TopoDS_Shape>>> out;
  for (const ResolvedRef& r : ctx.resolve_all(refs)) {
    if (r.sub.ShapeType() != type) throw Error(std::string("pick ") + what);
    auto it = std::find_if(out.begin(), out.end(), [&](const auto& p) { return p.first == r.node; });
    if (it == out.end()) { out.push_back({r.node, {}}); it = out.end() - 1; }
    it->second.push_back(r.sub);
  }
  if (out.empty()) throw Error(std::string("pick ") + what);
  return out;
}

// The sub-shape of `body` that is the same TShape as `sub` (references resolve on a located copy).
TopoDS_Shape same_in(const TopoDS_Shape& body, const TopoDS_Shape& sub) {
  for (TopExp_Explorer ex(body, sub.ShapeType()); ex.More(); ex.Next())
    if (ex.Current().IsSame(sub)) return ex.Current();
  // A placed body (a node with a transform) is located anew by every lookup: the same entity then carries an equal
  // location that is another object, which IsSame does not accept. Match the TShape and the placement's value.
  const gp_Trsf want = sub.Location().Transformation();
  auto same_place = [&](const gp_Trsf& t) {
    for (int r = 1; r <= 3; ++r)
      for (int c = 1; c <= 4; ++c)
        if (std::fabs(t.Value(r, c) - want.Value(r, c)) > 1e-12) return false;
    return true;
  };
  for (TopExp_Explorer ex(body, sub.ShapeType()); ex.More(); ex.Next())
    if (ex.Current().IsPartner(sub) && same_place(ex.Current().Location().Transformation())) return ex.Current();
  throw Error("a referenced entity is not part of its body any more");
}

// A face's edges a fillet or chamfer can take (a picked face stands for them): each once, in the body's frame, without a
// seam or degenerate edge, an edge on one face only, or one where its two faces meet tangentially (outward normals within
// a degree of each other at a quarter, the middle and three quarters of it).
std::vector<TopoDS_Edge> sharp_edges_of(const TopoDS_Shape& body, const TopoDS_Face& face) {
  TopTools_IndexedDataMapOfShapeListOfShape faces_of;
  TopExp::MapShapesAndUniqueAncestors(body, TopAbs_EDGE, TopAbs_FACE, faces_of);
  auto normal = [](const TopoDS_Face& f, const TopoDS_Edge& e, double t, gp_Dir& out) {
    double a = 0, b = 0;
    const Handle(Geom2d_Curve) pc = BRep_Tool::CurveOnSurface(e, f, a, b);
    if (pc.IsNull()) return false;
    const gp_Pnt2d uv = pc->Value(a + (b - a) * t);
    gp_Pnt p;
    gp_Vec du, dv;
    BRepAdaptor_Surface(f, Standard_False).D1(uv.X(), uv.Y(), p, du, dv);
    const gp_Vec n = du.Crossed(dv);
    if (n.Magnitude() < 1e-12) return false;
    out = gp_Dir(f.Orientation() == TopAbs_REVERSED ? n.Reversed() : n);
    return true;
  };
  std::vector<TopoDS_Edge> out;
  TopTools_IndexedMapOfShape seen;
  for (TopExp_Explorer ex(face, TopAbs_EDGE); ex.More(); ex.Next()) {
    const TopoDS_Edge e = TopoDS::Edge(ex.Current());
    if (seen.Contains(e) || BRep_Tool::Degenerated(e) || BRep_Tool::IsClosed(e, face)) continue;
    seen.Add(e);
    const int k = faces_of.FindIndex(e);
    if (k == 0 || faces_of(k).Extent() != 2) continue;
    const TopoDS_Face f1 = TopoDS::Face(faces_of(k).First()), f2 = TopoDS::Face(faces_of(k).Last());
    bool sharp = false;
    for (double t : {0.25, 0.5, 0.75}) {
      gp_Dir n1, n2;
      if (!normal(f1, e, t, n1) || !normal(f2, e, t, n2) || n1.Angle(n2) > M_PI / 180) {
        sharp = true;
        break;
      }
    }
    if (sharp) out.push_back(TopoDS::Edge(same_in(body, e)));
  }
  return out;
}

struct Profiles {
  std::vector<TopoDS_Face> faces;
  gp_Dir normal;
};

Profiles resolve_profiles(const Ctx& ctx, const json& refs) {
  Profiles out;
  if (!refs.is_array() || refs.empty()) throw Error("pick at least one profile");
  std::map<std::string, std::pair<Frame, std::vector<Region>>> cache;
  bool first = true;
  for (const auto& r : refs) {
    gp_Dir n;
    if (r.contains("sketch")) {
      const std::string id = r["sketch"].get<std::string>();
      auto it = cache.find(id);
      if (it == cache.end()) {
        Frame frame;
        const Sketch sk = ctx.sketch(id, &frame);
        it = cache.emplace(id, std::make_pair(frame, sketch_regions(sk, frame))).first;
        if (it->second.second.empty()) throw Error("the sketch has no closed profile");
      }
      const Frame& frame = it->second.first;
      const std::vector<Region>& regions = it->second.second;
      n = gp_Dir(vec(frame.normal()));
      if (r.value("all", false) || (!r.contains("at") && !r.contains("boundary"))) {
        for (const auto& g : regions) out.faces.push_back(g.face);
      } else {
        int i=-1;
        if(r.contains("boundary")) {
          // The region whose loops are these signed entity ids, as sketch_details lists them; in any order, and
          // without signs if that still names one region. A boundary alone used to take every region (gap log #8).
          auto boundary=r.at("boundary").get<std::vector<int>>();std::sort(boundary.begin(),boundary.end());
          auto unsigned_ids=[](std::vector<int> ids){for(int& id:ids)id=std::abs(id);std::sort(ids.begin(),ids.end());return ids;};
          for(const bool exact:{true,false}) {
            for(size_t k=0;k<regions.size();++k)if(exact?regions[k].boundary==boundary:unsigned_ids(regions[k].boundary)==unsigned_ids(boundary)) {
              if(i>=0)throw Error("a picked profile has become ambiguous; pick it again");
              i=int(k);
            }
            if(i>=0)break;
          }
          if(i<0 && !r.contains("at")) {  // a pick from the panel (with at) keeps the message below
            std::string listed;for(const auto& g:regions)listed+=(listed.empty()?"":", ")+json(g.boundary).dump();
            throw Error("no region of the sketch has the boundary "+json(boundary).dump()+"; its regions have "+listed);
          }
        } else i=region_at(regions,frame,r["at"][0].get<double>(),r["at"][1].get<double>());
        if (i < 0) throw Error("a picked profile no longer exists in its sketch");
        out.faces.push_back(regions[static_cast<size_t>(i)].face);
      }
    } else {
      const ResolvedRef f = ctx.resolve(r);
      if (f.sub.ShapeType() != TopAbs_FACE) throw Error("a profile must be a sketch region or a planar face");
      BRepAdaptor_Surface surf(TopoDS::Face(f.sub));
      if (surf.GetType() != GeomAbs_Plane) throw Error("only planar faces can be used as profiles");
      n = surf.Plane().Axis().Direction();
      if (!surf.Plane().Position().Direct()) n.Reverse();
      if (f.sub.Orientation() == TopAbs_REVERSED) n.Reverse();
      out.faces.push_back(TopoDS::Face(BRepBuilderAPI_Copy(f.sub).Shape()));
    }
    if (first) out.normal = n;
    first = false;
  }
  return out;
}

struct Points {
  std::vector<gp_Pnt> at;
  gp_Dir normal{0, 0, 1};
  bool from_sketch = false;
  std::vector<std::optional<gp_Dir>> normals;  // per point: its sketch's normal; none for a vertex or a point in space
};

// A point in space written out, in any of the forms references take elsewhere: "point/x,y,z", {"point": [x, y, z]}
// (without a sketch) or [x, y, z].
std::optional<gp_Pnt> free_point(const json& r) {
  auto triple = [](const json& v) -> std::optional<gp_Pnt> {
    if (!v.is_array() || v.size() != 3 || !v[0].is_number() || !v[1].is_number() || !v[2].is_number()) return std::nullopt;
    return gp_Pnt(v[0].get<double>(), v[1].get<double>(), v[2].get<double>());
  };
  if (r.is_string() && r.get<std::string>().rfind("point/", 0) == 0) return pnt(Ref::parse(r.get<std::string>()).point);
  if (r.is_object() && !r.contains("sketch") && !r.contains("body") && r.contains("point")) return triple(r["point"]);
  return triple(r);
}

Points resolve_points(const Ctx& ctx, const json& refs) {
  Points out;
  if (!refs.is_array()) return out;
  for (const auto& r : refs) {
    if (r.contains("sketch")) {
      Frame frame;
      const Sketch sk = ctx.sketch(r["sketch"].get<std::string>(), &frame);
      const SkPoint* p = sk.point(r.value("point", 0));
      if (!p) throw Error("a picked sketch point no longer exists");
      out.at.push_back(pnt(frame.to_world(p->x, p->y)));
      out.normal = gp_Dir(vec(frame.normal()));
      out.from_sketch = true;
      out.normals.push_back(out.normal);
      continue;
    } else if (r.is_object() && r.contains("kind") && r["kind"] == "point") {
      const Ref p = Ref::from_json(r);
      out.at.push_back(pnt(p.point));
    } else if (auto free = free_point(r)) {  // "point/x,y,z", {"point": [x, y, z]} or [x, y, z] (gap log #14)
      out.at.push_back(*free);
    } else if (auto node = mesh_point(ctx, r)) {  // a mesh's vertex (a scan's node)
      out.at.push_back(*node);
    } else {
      const ResolvedRef v = ctx.resolve(r);
      if (v.sub.ShapeType() != TopAbs_VERTEX) throw Error("pick sketch points or vertices");
      out.at.push_back(BRep_Tool::Pnt(TopoDS::Vertex(v.sub)));
    }
    out.normals.push_back(std::nullopt);
  }
  return out;
}

TopoDS_Wire resolve_path(const Ctx& ctx, const json& path) {
  if (path.is_object() && path.contains("sketch")) {
    Frame frame;
    const Sketch sk = ctx.sketch(path["sketch"].get<std::string>(), &frame);
    std::vector<int> ids;
    if (path.contains("entities"))
      for (const auto& e : path["entities"]) ids.push_back(e.get<int>());
    return sketch_wire(sk, frame, ids);
  }
  // Edges of bodies, chained.
  const json& refs = path.is_object() && path.contains("edges") ? path["edges"] : path;
  BRepBuilderAPI_MakeWire mw;
  TopTools_ListOfShape edges;
  for (const ResolvedRef& r : ctx.resolve_all(refs)) {
    if (r.sub.ShapeType() != TopAbs_EDGE) throw Error("the path must be a sketch or edges");
    edges.Append(r.sub);
  }
  if (edges.IsEmpty()) throw Error("pick a path");
  mw.Add(edges);
  if (!mw.IsDone()) throw Error("the path must be one connected chain of edges");
  return mw.Wire();
}

// Bodies an automatic operation or automatic targets may change: solid, not part of a linked file (read-only), not missing,
// not locked (UI-37), and when the feature is made in a component (Ctx::component) only those under it, as Fusion's active
// component; of them those whose box meets `nearby` (void: all).
std::vector<std::string> automatic_bodies(const Ctx& ctx, const Bnd_Box& nearby) {
  std::set<std::string> under;
  if (!ctx.component.empty())
    for (const auto& b : ctx.scene.bodies_under(ctx.component)) under.insert(b);
  std::vector<std::string> out;
  for (const auto& id : ctx.scene.all_bodies()) {
    const Node* n = ctx.scene.node(id);
    if (!n || n->representation != "solid" || n->linked || (n->body_missing && !ctx.fresh.count(n->body_key))) continue;
    if (ctx.scene.effectively_locked(id)) continue;
    if (!ctx.component.empty() && !under.count(id)) continue;
    if (nearby.IsVoid() || !box_of(ctx.node_shape(id)).IsOut(nearby)) out.push_back(id);
  }
  return out;
}

// The bodies an operation's automatic choice looks at: the named targets, else automatic_bodies near the tool.
std::vector<TopoDS_Shape> operation_bodies(const Ctx& ctx, const json& inputs, const TopoDS_Shape& tool) {
  Bnd_Box nearby = box_of(tool);
  nearby.Enlarge(1e-4);
  std::vector<std::string> ids = body_ids(ctx, inputs.value("targets", json::array()));
  if (ids.empty()) ids = automatic_bodies(ctx, nearby);
  std::vector<TopoDS_Shape> out;
  for (const auto& id : ids) out.push_back(ctx.node_shape(id));
  return out;
}

bool touches_any(const std::vector<TopoDS_Shape>& bodies, const TopoDS_Shape& tool) {
  for (const auto& b : bodies) {
    BRepExtrema_DistShapeShape d(b, tool, Extrema_ExtFlag_MIN);
    if (d.IsDone() && d.NbSolution() > 0 && d.Value() < 1e-6) return true;
  }
  return false;
}

// An "auto" operation of a feature that does not decide it itself (extrude_operation): Cut when most of the tool lies in the
// bodies, Join when it overlaps or touches one, else New body.
std::string tool_operation(const Ctx& ctx, const json& inputs, const TopoDS_Shape& tool) {
  const std::vector<TopoDS_Shape> bodies = operation_bodies(ctx, inputs, tool);
  if (bodies.empty()) return "new";
  const double whole = std::fabs(volume_of(tool));
  double inside = 0;
  for (const auto& b : bodies) {
    ctx.check_cancel();
    const TopoDS_Shape common = boolean(BoolOp::Common, b, tool);
    if (!solids_of(common).empty()) inside += std::fabs(volume_of(common));
  }
  if (whole > 0 && inside > 0.55 * whole) return "cut";
  return touches_any(bodies, tool) ? "join" : "new";
}

// The shared ending of every feature that makes material: new body, or join / cut / intersect with others. "auto" takes
// what out.operation says (decided by the feature), else tool_operation decides. Out::tool and Out::operation record it.
void apply_operation(const Ctx& ctx, const json& inputs, const TopoDS_Shape& tool_in, Out& out) {
  const TopoDS_Shape tool = healed(tool_in);
  if (solids_of(tool).empty()) throw Error("the operation produced no solid");
  std::string op = inputs.value("operation", "new");
  if (op == "auto") op = !out.operation.empty() ? out.operation : tool_operation(ctx, inputs, tool);
  if (op != "new" && op != "join" && op != "cut" && op != "intersect") throw Error("unknown operation \"" + op + "\": new, join, cut, intersect or auto");
  out.operation = op;
  out.tool = tool;
  if (op == "new") {
    for (const auto& s : solids_of(tool)) out.bodies.push_back({"", outward(s)});
    return;
  }
  std::vector<std::string> targets = body_ids(ctx, inputs.value("targets", json::array()));
  const bool automatic = targets.empty();
  if (automatic) targets = automatic_bodies(ctx, box_of(tool));
  if (op == "join") {
    TopoDS_Shape acc = tool;
    std::string owner;
    for (const auto& id : targets) {
      ctx.check_cancel();
      const TopoDS_Shape body = ctx.node_shape(id);
      const TopoDS_Shape fused = boolean(BoolOp::Fuse, body, acc);
      // Bodies picked by the automatic search join only where the material touches them; named targets take it
      // anyway and hold the separate pieces as one body of several solids.
      if (automatic && solids_of(fused).size() >= solids_of(body).size() + solids_of(acc).size()) continue;
      acc = fused;
      out.used_targets.push_back(id);
      if (owner.empty()) owner = id;
      else out.removed.push_back(id);  // joined bodies become one
    }
    const auto pieces = solids_of(acc);
    if (owner.empty()) {
      for (const auto& s : pieces) out.bodies.push_back({"", outward(s)});
      return;
    }
    out.bodies.push_back({owner, bundle(pieces)});
    return;
  }
  bool any = false;
  for (const auto& id : targets) {
    ctx.check_cancel();
    const TopoDS_Shape body = ctx.node_shape(id);
    const TopoDS_Shape r = boolean(op == "cut" ? BoolOp::Cut : BoolOp::Common, body, tool);
    const auto pieces = solids_of(r);
    const double before = volume_of(body), after = pieces.empty() ? 0.0 : volume_of(r);
    if (op == "cut" && std::fabs(before - after) <= 1e-9 * std::max(1.0, std::fabs(before))) continue;  // the tool misses this body
    if (op == "intersect" && pieces.empty() && automatic) continue;
    any = true;
    out.used_targets.push_back(id);
    if (pieces.empty()) {
      out.removed.push_back(id);
      continue;
    }
    out.bodies.push_back({id, bundle(pieces)});  // parted by the cut: the pieces stay one body
  }
  if (!any) throw Error(op == "cut" ? "the cut does not touch any body" : "nothing intersects");
}

gp_Trsf placement(const Frame& f, double x, double y) {
  gp_Trsf t;
  t.SetTransformation(gp_Ax3(pnt(f.to_world(x, y)), gp_Dir(vec(f.normal())), gp_Dir(vec(f.x))), gp_Ax3());
  return t;
}

TopoDS_Shape moved(const TopoDS_Shape& s, const gp_Trsf& t) { return BRepBuilderAPI_Transform(s, t, Standard_True).Shape(); }

TopoDS_Face big_plane_face(const Frame& f, double half) {
  return BRepBuilderAPI_MakeFace(frame_plane(f), -half, half, -half, half).Face();
}

// How far an extent may have to run: twice the diagonal of everything in the scene. Meshes and point clouds count (an
// extrude "to all" reaches through a scan too), measured on their nodes: node_shape refuses them, and a mesh face has no
// surface for box_of to bound.
double scene_reach(const Ctx& ctx, const TopoDS_Shape& extra) {
  Bnd_Box box = box_of(extra);
  for (const auto& id : ctx.scene.all_bodies()) {
    const Node* n = ctx.scene.node(id);
    if (!n || (n->body_missing && !ctx.fresh.count(n->body_key))) continue;
    if (n->representation == "points" || ctx.is_mesh(id)) {
      TopoDS_Shape shape = ctx.key_shape(n->body_key);
      const gp_Trsf t = ctx.node_trsf(id);
      if (t.Form() != gp_Identity) shape = shape.Moved(TopLoc_Location(t));
      BRepBndLib::Add(shape, box, Standard_True);
    } else {
      box.Add(box_of(ctx.node_shape(id)));
    }
  }
  if (box.IsVoid()) return 1000.0;
  return std::sqrt(box.SquareExtent()) * 2.0 + 10.0;
}

// ---------------------------------------------------------------- features
double extrusion_start(const Ctx& ctx,const json& in,const gp_Vec& normal,const gp_Pnt& center) {
  const auto mode=in.value("start","profile");
  if(mode=="profile")return 0;
  if(mode=="offset")return ctx.length(in,"start_offset");
  if(mode!="face")throw Error("unknown extrusion start mode");
  const auto& refs=in.at("start_face");if(!refs.is_array()||refs.size()!=1)throw Error("pick one planar start face");
  const auto frame=ctx.plane({{"face",refs.front()}});const gp_Vec other(vec(frame.normal()));
  if(std::abs(std::abs(other.Dot(normal))-1)>1e-7)throw Error("the start face must be perpendicular to the extrusion axis");
  return gp_Vec(center,pnt(frame.origin)).Dot(normal)+(in.contains("face_offset")?ctx.length(in,"face_offset"):0.0);
}

// Points inside a planar face, spread over it (a grid over its parameter box, a finer one for a thin face): where an
// extrusion looks for material ahead and from where it is sure to start inside its own solid (a ring's centre is not).
std::vector<gp_Pnt> face_samples(const TopoDS_Face& face) {
  double u0 = 0, u1 = 0, v0 = 0, v1 = 0;
  BRepTools::UVBounds(face, u0, u1, v0, v1);
  BRepTopAdaptor_FClass2d inside(face, 1e-7);
  BRepAdaptor_Surface surface(face);
  std::vector<gp_Pnt> out;
  for (int grid : {5, 17}) {
    for (int i = 0; i < grid; ++i)
      for (int j = 0; j < grid; ++j) {
        const gp_Pnt2d uv(u0 + (u1 - u0) * (i + 0.5) / grid, v0 + (v1 - v0) * (j + 0.5) / grid);
        if (inside.Perform(uv) == TopAbs_IN) out.push_back(surface.Value(uv.X(), uv.Y()));
      }
    if (!out.empty()) break;
  }
  if (out.empty()) {
    GProp_GProps g;
    BRepGProp::SurfaceProperties(face, g);
    out.push_back(g.CentreOfMass());
  }
  return out;
}

// Classifies points against a set of solids, each loaded once.
struct Inside {
  std::vector<std::unique_ptr<BRepClass3d_SolidClassifier>> solids;
  explicit Inside(const std::vector<TopoDS_Shape>& shapes) {
    for (const auto& s : shapes)
      for (const auto& solid : solids_of(s)) solids.push_back(std::make_unique<BRepClass3d_SolidClassifier>(solid));
  }
  bool operator()(const gp_Pnt& p) const {
    for (const auto& c : solids) {
      c->Perform(p, 1e-7);
      if (c->State() == TopAbs_IN) return true;
    }
    return false;
  }
};

// The operation an extrusion takes by itself (Fusion's automatic operation): Cut when it starts into material (points spread
// over the profiles, just ahead of them on each side the extrusion goes, are mostly inside a body), Join when the extrusion
// overlaps or touches a body, else New body. The bodies are the named targets, else those automatic targets may take (in the
// component the feature is made in). Works the same for every extent and direction: the sides it goes are read off the tool.
std::string extrude_operation(const Ctx& ctx, const json& in, const Profiles& prof, const TopoDS_Shape& tool, const std::vector<double>& starts) {
  const std::vector<TopoDS_Shape> bodies = operation_bodies(ctx, in, tool);
  if (bodies.empty()) return "new";
  const Bnd_Box tb = box_of(tool);
  const double eps = std::clamp(std::sqrt(tb.SquareExtent()) * 1e-3, 1e-5, 0.05);
  gp_Vec n(prof.normal);
  if (in.value("flip", false)) n.Reverse();
  const Inside in_tool({tool}), in_material(bodies);
  int ahead = 0, into = 0;
  for (size_t i = 0; i < prof.faces.size(); ++i) {
    ctx.check_cancel();
    const TopoDS_Face& face = prof.faces[i];
    const double start = i < starts.size() ? starts[i] : 0.0;
    for (const gp_Pnt& on : face_samples(face)) {
      const gp_Pnt p = on.Translated(n * start);
      for (const double side : {1.0, -1.0}) {
        const gp_Pnt q = p.Translated(n * (side * eps));
        if (!in_tool(q)) continue;  // the extrusion does not go this way
        ++ahead;
        if (in_material(q)) ++into;
      }
    }
  }
  if (ahead > 0 && into * 2 > ahead) return "cut";
  return touches_any(bodies, tool) ? "join" : "new";
}

// How far the material inside `path` reaches along `dir` beyond the plane through `from` (normal `dir`): the farthest
// point of the bodies' parts within the path. Negative: no body lies in it.
double material_reach(const Ctx& ctx, const std::vector<TopoDS_Shape>& bodies, const TopoDS_Shape& path, const gp_Pnt& from, const gp_Dir& dir) {
  const Bnd_Box pb = box_of(path);
  gp_Trsf local;
  local.SetTransformation(gp_Ax3(from, dir));  // world -> a frame whose Z is the extrusion's direction
  auto top = [&local](const TopoDS_Shape& s) {
    Bnd_Box box;
    BRepBndLib::AddOptimal(BRepBuilderAPI_Transform(s, local, Standard_True).Shape(), box, Standard_False, Standard_False);
    if (box.IsVoid()) return -1.0;
    double x0, y0, z0, x1, y1, z1;
    box.Get(x0, y0, z0, x1, y1, z1);
    return z1;
  };
  double farthest = -1;
  for (const auto& b : bodies) {
    ctx.check_cancel();
    if (box_of(b).IsOut(pb)) continue;
    try {
      const TopoDS_Shape within = boolean(BoolOp::Common, b, path);
      if (solids_of(within).empty()) continue;
      farthest = std::max(farthest, top(within));
    } catch (const Standard_Failure&) {  // the kernel cannot intersect them (faces that only touch): the whole body counts
      farthest = std::max(farthest, top(b));
    } catch (const Error&) {
      farthest = std::max(farthest, top(b));
    }
  }
  return farthest;
}

// To all (Fusion's All): through every body in the way, ending where the last of them ends along the extrusion, on each side
// when it goes two ways (symmetric: the farther of the two both ways), instead of running on for twice the model's size: a
// cut goes through all of them, a join fills up to the farthest material. The bodies are the named targets of a join, cut or
// intersect, else every body automatic targets may take. Refused when nothing is in the way.
std::pair<double, double> through_all(const Ctx& ctx, const json& in, const Profiles& prof, const gp_Vec& n, double reach, const std::string& direction,
                                      const std::vector<double>& starts) {
  std::vector<std::string> ids;
  if (in.value("operation", "new") != "new") ids = body_ids(ctx, in.value("targets", json::array()));
  if (ids.empty()) ids = automatic_bodies(ctx, Bnd_Box());
  std::vector<TopoDS_Shape> bodies;
  for (const auto& id : ids) bodies.push_back(ctx.node_shape(id));
  const bool both = direction != "one";
  double ahead = -1, behind = -1;
  for (size_t i = 0; i < prof.faces.size(); ++i) {
    ctx.check_cancel();
    const TopoDS_Face& face = prof.faces[i];
    GProp_GProps g;
    BRepGProp::SurfaceProperties(face, g);
    const double start = starts.at(i);
    gp_Trsf to_start;
    to_start.SetTranslation(n * start);
    const TopoDS_Shape base = moved(face, to_start);
    const gp_Pnt from = g.CentreOfMass().Translated(n * start);
    ahead = std::max(ahead, material_reach(ctx, bodies, BRepPrimAPI_MakePrism(base, n * reach, Standard_True).Shape(), from, gp_Dir(n)));
    if (both) behind = std::max(behind, material_reach(ctx, bodies, BRepPrimAPI_MakePrism(base, -n * reach, Standard_True).Shape(), from, gp_Dir(-n)));
  }
  if (ahead <= 1e-7 && behind <= 1e-7)
    throw Error(both ? "nothing lies in the extrusion's way on either side: To all goes through the bodies in the way; extrude to a distance instead"
                     : "nothing lies ahead of the profile: To all goes through the bodies in the way; flip the direction or extrude to a distance");
  ahead = std::max(ahead, 0.0);
  behind = std::max(behind, 0.0);
  if (direction == "symmetric") ahead = behind = std::max(ahead, behind);
  return {ahead, behind};
}

// A face's surface carried on past its edges (Fusion's Extend faces, for To face): round directions all the way round,
// straight ones (a cylinder's length, an extrusion's, a cone's sides away from its apex) `by` beyond the face, a B-spline
// patch lengthened by `by` on each open side. The face itself when its surface cannot be extended.
TopoDS_Face extended_face(const TopoDS_Face& face, double by) {
  Handle(Geom_Surface) surface = BRep_Tool::Surface(face);  // with the face's placement
  if (surface.IsNull()) return face;
  for (Handle(Geom_RectangularTrimmedSurface) t = Handle(Geom_RectangularTrimmedSurface)::DownCast(surface); !t.IsNull();
       t = Handle(Geom_RectangularTrimmedSurface)::DownCast(surface))
    surface = t->BasisSurface();
  double u0 = 0, u1 = 0, v0 = 0, v1 = 0;
  BRepTools::UVBounds(face, u0, u1, v0, v1);
  double U0 = 0, U1 = 0, V0 = 0, V1 = 0;
  try {
    if (Handle(Geom_BSplineSurface) spline = Handle(Geom_BSplineSurface)::DownCast(surface); !spline.IsNull()) {
      Handle(Geom_BoundedSurface) longer = Handle(Geom_BoundedSurface)::DownCast(spline->Copy());
      for (const bool inU : {true, false})
        for (const bool after : {true, false})
          if (!(inU ? longer->IsUPeriodic() : longer->IsVPeriodic())) GeomLib::ExtendSurfByLength(longer, by, 1, inU, after);
      surface = longer;
      surface->Bounds(U0, U1, V0, V1);
    } else {
      surface->Bounds(U0, U1, V0, V1);
      auto range = [by](bool periodic, double period, double lo, double hi, double a, double b) {
        if (periodic) return std::make_pair(a, a + period);
        return std::make_pair(std::max(lo, a - by), std::min(hi, b + by));
      };
      const auto u = range(surface->IsUPeriodic(), surface->IsUPeriodic() ? surface->UPeriod() : 0.0, U0, U1, u0, u1);
      auto v = range(surface->IsVPeriodic(), surface->IsVPeriodic() ? surface->VPeriod() : 0.0, V0, V1, v0, v1);
      if (Handle(Geom_ConicalSurface) cone = Handle(Geom_ConicalSurface)::DownCast(surface); !cone.IsNull()) {
        const double apex = -cone->RefRadius() / std::sin(cone->SemiAngle());  // the cone's sides stop short of its apex
        const double gap = std::max(1e-6, (v1 - v0) * 1e-3);
        if (v0 >= apex) v.first = std::max(v.first, apex + gap);
        else v.second = std::min(v.second, apex - gap);
      }
      U0 = u.first, U1 = u.second, V0 = v.first, V1 = v.second;
    }
    BRepBuilderAPI_MakeFace make(surface, U0, U1, V0, V1, 1e-7);
    if (make.IsDone()) return make.Face();
  } catch (const Standard_Failure&) {
  }
  return face;
}

// What an extrusion goes up to (TODO 10 B8, and what Fusion's To object takes): a plane (an origin or construction plane,
// a planar face's plane when Extend is on, the plane through a vertex or a sketch point parallel to the profile), a face
// (curved, or planar with Extend off) or a body.
struct UpTo {
  std::optional<gp_Pln> plane;
  TopoDS_Shape shape;
  bool body = false;
  bool extended = false;  // `shape` is a face carried on past its edges
  TopoDS_Shape wide;      // a face: its surface carried on (tried when the face itself does not cover the profile)
};

// The targets to try in turn: the face itself, then (when there is one) its surface carried on past its edges.
std::vector<UpTo> tries_of(const UpTo& target) {
  std::vector<UpTo> out;
  out.reserve(2);
  out.push_back(target);
  if (!target.wide.IsNull()) {
    out.push_back(target);
    out.back().shape = target.wide;
    out.back().wide.Nullify();
    out.back().extended = true;
  }
  return out;
}

// Heights along `dir` above the plane through `from` square to it: the lowest and the highest point of a shape.
std::pair<double, double> heights(const TopoDS_Shape& s, const gp_Pnt& from, const gp_Dir& dir) {
  gp_Trsf local;
  local.SetTransformation(gp_Ax3(from, dir));
  Bnd_Box b;
  BRepBndLib::AddOptimal(BRepBuilderAPI_Transform(s, local, Standard_True).Shape(), b, Standard_False, Standard_False);
  if (b.IsVoid()) return {0.0, 0.0};
  double x0, y0, z0, x1, y1, z1;
  b.Get(x0, y0, z0, x1, y1, z1);
  return {z0, z1};
}

// A solid split by a target surface (a plane: a square of it larger than the model) into its pieces; tried at coarser
// tolerances as boolean() is. Empty when the kernel cannot.
std::vector<TopoDS_Shape> split_by(const TopoDS_Shape& solid, const UpTo& surface, double reach) {
  const TopoDS_Shape tool = surface.plane ? TopoDS_Shape(BRepBuilderAPI_MakeFace(*surface.plane, -4 * reach, 4 * reach, -4 * reach, 4 * reach).Face()) : surface.shape;
  for (const double fuzzy : {1e-6, 1e-5, 1e-4}) {
    try {
      BRepAlgoAPI_Splitter split;
      TopTools_ListOfShape arguments, tools;
      arguments.Append(solid);
      tools.Append(tool);
      split.SetArguments(arguments);
      split.SetTools(tools);
      split.SetFuzzyValue(fuzzy);
      split.SetNonDestructive(Standard_True);
      split.Build();
      if (split.IsDone() && !split.HasErrors()) return solids_of(split.Shape());
    } catch (const Standard_Failure&) {
    }
  }
  return {};
}

UpTo up_to_target(const Ctx& ctx, const json& in, const gp_Dir& normal, double reach) {
  UpTo t;
  if (in.value("extent", "") == "to_body") {
    const auto bodies = ctx.resolve_all(in.value("extent_body", json()));
    if (bodies.size() != 1) throw Error("pick the body the extrusion goes up to");
    t.shape = ctx.node_shape(bodies[0].node);
    t.body = true;
    return t;
  }
  const json refs = in.value("extent_face", json());
  const json one = refs.is_array() ? (refs.size() == 1 ? refs[0] : json()) : refs;
  if (one.is_null()) throw Error("pick the face the extrusion goes up to");
  if (one.is_object() && !one.contains("body") && (one.contains("base") || one.contains("feature") || one.contains("face") || one.contains("normal"))) {
    const Frame f = ctx.plane(one);  // an origin plane, a construction plane, a face's plane
    t.plane = gp_Pln(pnt(f.origin), gp_Dir(vec(f.normal())));
    return t;
  }
  if (one.is_object() && one.contains("sketch") && one.contains("point")) {
    t.plane = gp_Pln(resolve_points(ctx, json::array({one})).at.at(0), normal);
    return t;
  }
  if (const auto free = free_point(one)) {
    t.plane = gp_Pln(*free, normal);
    return t;
  }
  const ResolvedRef r = ctx.resolve(one);
  if (r.sub.ShapeType() == TopAbs_VERTEX) {
    t.plane = gp_Pln(BRep_Tool::Pnt(TopoDS::Vertex(r.sub)), normal);
    return t;
  }
  if (r.sub.ShapeType() != TopAbs_FACE) throw Error("the extrusion goes up to a face, a plane, a vertex or a body");
  const TopoDS_Face face = TopoDS::Face(r.sub);
  const bool extend = in.value("extend", true);
  BRepAdaptor_Surface surface(face);
  if (surface.GetType() == GeomAbs_Plane && extend) {
    t.plane = surface.Plane();
    return t;
  }
  t.shape = face;
  if (extend) t.wide = extended_face(face, reach);
  return t;
}

// The extrusion of `base` along `dir` cut back to end at the target moved `offset` along `dir`: the piece that starts at the
// profile, which must stop short of the far end everywhere. Null, with why, when it does not get there this way. A plane
// parallel to the profile ends a plain prism at its distance (no Boolean at all); a tilted plane keeps the half-space on the
// profile's side; a face splits the long prism; a body is cut out of it. What the kernel cannot do (shapes that only touch
// or run along each other) is said in words, never as the kernel's own message.
TopoDS_Shape trim_to(const UpTo& target, const TopoDS_Shape& base, const gp_Dir& dir, double reach, double offset, const std::string& end, std::string& why) {
  const TopoDS_Face base_face = TopoDS::Face(TopExp_Explorer(base, TopAbs_FACE).Current());
  const gp_Pnt inside = face_samples(base_face).front();
  double eps = 1e-3;
  gp_Trsf shift;
  shift.SetTranslation(gp_Vec(dir) * offset);
  try {
    TopoDS_Shape trimmed;
    if (target.plane) {
      const gp_Pln plane = target.plane->Translated(gp_Vec(dir) * offset);
      const gp_Vec normal(plane.Axis().Direction());
      const double along = gp_Vec(dir).Dot(normal);
      if (std::fabs(along) < 1e-9) {
        why = "the extrusion runs parallel to that plane and never reaches it";
        return {};
      }
      // Where the plane is along the extrusion from each corner of the profile: behind it or on it, this way does not get
      // there; ahead of some corners and behind others, it cuts through the profile.
      double nearest = 1e300, farthest = -1e300;
      for (TopExp_Explorer v(base, TopAbs_VERTEX); v.More(); v.Next()) {
        const double at = gp_Vec(BRep_Tool::Pnt(TopoDS::Vertex(v.Current())), plane.Location()).Dot(normal) / along;
        nearest = std::min(nearest, at), farthest = std::max(farthest, at);
      }
      const double at = gp_Vec(inside, plane.Location()).Dot(normal) / along;
      nearest = std::min(nearest, at), farthest = std::max(farthest, at);
      if (farthest <= 1e-7) {
        if (nearest > -1e-7) why = "the profile lies on that plane";
        return {};
      }
      if (nearest < -1e-7) {
        why = "that plane cuts through the profile, so the extrusion would end on both sides of it; extrude to a distance or pick a plane clear of the profile";
        return {};
      }
      if (std::fabs(std::fabs(along) - 1) < 1e-9) return BRepPrimAPI_MakePrism(base, gp_Vec(dir) * at, Standard_True).Shape();  // parallel: a plain prism
      eps = std::min(eps, std::max(at * 0.5, 1e-7));  // the start point stays short of the plane
      const TopoDS_Shape far_prism = BRepPrimAPI_MakePrism(base, gp_Vec(dir) * reach, Standard_True).Shape();
      // The half-space on the profile's side, told by a point behind the profile (never on the plane).
      const gp_Pnt behind = inside.Translated(gp_Vec(dir) * -std::max(1.0, reach * 1e-3));
      BRepPrimAPI_MakeHalfSpace side(BRepBuilderAPI_MakeFace(plane).Face(), behind);
      if (!side.IsDone()) {
        why = "the extrusion cannot be ended on that plane";
        return {};
      }
      trimmed = boolean(BoolOp::Common, far_prism, side.Solid());
    } else if (target.body) {
      const TopoDS_Shape far_prism = BRepPrimAPI_MakePrism(base, gp_Vec(dir) * reach, Standard_True).Shape();
      const TopoDS_Shape body = offset != 0 ? moved(target.shape, shift) : target.shape;
      if (BRepClass3d_SolidClassifier(body, inside.Translated(gp_Vec(dir) * eps), 1e-7).State() == TopAbs_IN) {
        why = "the profile starts inside that body";
        return {};
      }
      trimmed = boolean(BoolOp::Cut, far_prism, body);
    } else {
      const TopoDS_Shape far_prism = BRepPrimAPI_MakePrism(base, gp_Vec(dir) * reach, Standard_True).Shape();
      const TopoDS_Shape face = offset != 0 ? moved(target.shape, shift) : target.shape;
      for (const double fuzzy : {1e-6, 1e-5, 1e-4}) {  // as boolean(): a tangent face can need a coarser tolerance
        BRepAlgoAPI_Splitter split;
        TopTools_ListOfShape arguments, tools;
        arguments.Append(far_prism);
        tools.Append(face);
        split.SetArguments(arguments);
        split.SetTools(tools);
        split.SetFuzzyValue(fuzzy);
        split.SetNonDestructive(Standard_True);
        split.Build();
        if (split.IsDone() && !split.HasErrors()) {
          trimmed = split.Shape();
          break;
        }
      }
      if (trimmed.IsNull()) {
        why = "the extrusion cannot be cut at that face (it only touches the extrusion's path, or runs along it); pick another face or extrude to a distance";
        return {};
      }
    }
    const gp_Pnt start = inside.Translated(gp_Vec(dir) * eps);
    TopoDS_Shape kept;
    for (const auto& piece : solids_of(trimmed))
      if (BRepClass3d_SolidClassifier(piece, start, 1e-7).State() == TopAbs_IN) kept = piece;
    if (kept.IsNull()) return {};
    // Reaching the far end anywhere: part of the profile passes the target.
    gp_Trsf local;
    local.SetTransformation(gp_Ax3(gp_Pnt(0, 0, 0), dir));
    Bnd_Box box;
    BRepBndLib::Add(BRepBuilderAPI_Transform(kept, local, Standard_True).Shape(), box, Standard_False);
    double x0, y0, z0, x1, y1, z1;
    box.Get(x0, y0, z0, x1, y1, z1);
    Bnd_Box from;
    BRepBndLib::Add(BRepBuilderAPI_Transform(base, local, Standard_True).Shape(), from, Standard_False);
    double a0, b0, c0, a1, b1, c1;
    from.Get(a0, b0, c0, a1, b1, c1);
    if (z1 - c0 > reach * 0.999) {
      // The body was not met at all this way: not reached (the other way may); met only in part: it misses.
      if (target.body && std::fabs(volume_of(kept) - volume_of(BRepPrimAPI_MakePrism(base, gp_Vec(dir) * reach, Standard_True).Shape())) < 1e-9 * std::max(1.0, volume_of(kept))) return {};
      why = target.shape.IsNull() || target.body ? "part of the profile misses the target, so the extrusion would not stop; extrude to a distance instead"
            : target.extended ? "part of the profile misses that face even carried on past its edges, so the extrusion would not stop; pick a larger face or extrude to a distance"
                              : "part of the profile misses that face, so the extrusion would not stop: turn on Extend the face, or extrude to a distance";
      return {};
    }
    // End at the nearest or the farthest contact: a flat end square to the axis where the extrusion first touches the target
    // (the lowest of the end faces, those clear of the profile's plane), or where all of it has reached it (the highest point).
    if (end == "nearest_contact" || end == "farthest_contact") {
      const auto [k0, k1] = heights(kept, inside, dir);
      double h = k1;
      if (end == "nearest_contact")
        for (TopExp_Explorer f(kept, TopAbs_FACE); f.More(); f.Next()) {
          const double low = heights(f.Current(), inside, dir).first;
          if (low > 1e-6 * std::max(1.0, k1)) h = std::min(h, low);
        }
      if (h <= 1e-7) {
        why = "the target touches the profile, so the extrusion would have no length there; end at the farthest contact or follow the face";
        return {};
      }
      return BRepPrimAPI_MakePrism(base, gp_Vec(dir) * h, Standard_True).Shape();
    }
    return kept;
  } catch (const Standard_Failure&) {
  } catch (const Error&) {  // boolean(): the kernel gave up at every tolerance
  }
  why = target.body ? "the extrusion cannot be stopped at that body: it only touches the extrusion's path, or runs along it; pick another target or extrude to a distance"
                    : "the extrusion cannot be stopped at that target: it only touches the extrusion's path, or runs along it; pick another target or extrude to a distance";
  return {};
}

// Up to the target (To face, To body), going whichever way reaches it: the extrusion's direction (Flip direction) first,
// then the other, as Fusion's To object goes towards the object. Refused, saying why, when neither way does.
TopoDS_Shape up_to(const Ctx& ctx, const json& in, const TopoDS_Shape& base, const gp_Vec& n, double reach) {
  const UpTo target = up_to_target(ctx, in, gp_Dir(n), reach);
  const double offset = in.contains("extent_offset") ? ctx.length(in, "extent_offset") : 0.0;
  const std::string end = in.value("extent_end", "follow_face");
  const std::vector<UpTo> tries = tries_of(target);  // the face itself, then carried on past its edges
  std::string why;
  for (const gp_Dir dir : {gp_Dir(n), gp_Dir(-n)}) {
    std::string reason;
    for (const UpTo& t : tries) {
      reason.clear();
      const TopoDS_Shape kept = trim_to(t, base, dir, reach, offset, end, reason);
      if (!kept.IsNull()) return kept;
    }
    if (why.empty()) why = reason;
  }
  if (!why.empty()) throw Error(why);
  throw Error(target.body ? "the extrusion does not reach that body from this profile" : "the extrusion does not reach that target from this profile");
}

// A point inside a face and the face's normal there (out of its body): the first of its spread samples.
std::pair<gp_Pnt, gp_Dir> face_tangent(const TopoDS_Face& face) {
  double u0 = 0, u1 = 0, v0 = 0, v1 = 0;
  BRepTools::UVBounds(face, u0, u1, v0, v1);
  BRepTopAdaptor_FClass2d inside(face, 1e-7);
  gp_Pnt2d uv((u0 + u1) / 2, (v0 + v1) / 2);
  if (inside.Perform(uv) != TopAbs_IN)
    for (int i = 0; i < 25; ++i) {
      const gp_Pnt2d q(u0 + (u1 - u0) * (i % 5 + 0.5) / 5, v0 + (v1 - v0) * (i / 5 + 0.5) / 5);
      if (inside.Perform(q) == TopAbs_IN) {
        uv = q;
        break;
      }
    }
  BRepAdaptor_Surface surface(face);
  gp_Pnt p;
  gp_Vec du, dv;
  surface.D1(uv.X(), uv.Y(), p, du, dv);
  gp_Vec n = du.Crossed(dv);
  if (n.Magnitude() < 1e-12) throw Error("the start face has no normal where it is picked");
  if (face.Orientation() == TopAbs_REVERSED) n.Reverse();
  return {p, gp_Dir(n)};
}

TopoDS_Face picked_start_face(const Ctx& ctx, const json& in) {
  const json& refs = in.at("start_face");
  if (!refs.is_array() || refs.size() != 1) throw Error("pick one start face");
  const ResolvedRef r = ctx.resolve(refs.front());
  if (r.sub.ShapeType() != TopAbs_FACE) throw Error("the start must be a face");
  return TopoDS::Face(r.sub);
}

// Start from: Face. A planar face square to the axis is a start distance (extrusion_start); any other face (tilted, curved) is
// a surface the start follows or touches: a plane, or the face and its surface carried on past its edges.
std::optional<UpTo> start_surface(const Ctx& ctx, const json& in, const gp_Vec& n, double reach) {
  if (in.value("start", "profile") != "face") return std::nullopt;
  const TopoDS_Face face = picked_start_face(ctx, in);
  BRepAdaptor_Surface surface(face);
  if (surface.GetType() == GeomAbs_Plane && std::fabs(std::fabs(surface.Plane().Axis().Direction().Dot(gp_Dir(n))) - 1) < 1e-7) return std::nullopt;
  UpTo t;
  if (surface.GetType() == GeomAbs_Plane) {
    if (std::fabs(surface.Plane().Axis().Direction().Dot(gp_Dir(n))) < 1e-7) throw Error("the start face runs along the extrusion, so it is never met");
    t.plane = surface.Plane();
  } else {
    t.shape = face;
    t.wide = extended_face(face, reach);
  }
  return t;
}

// Where a start face meets the profile's extrusion along `dir`, as heights from the profile's plane: the nearest and the
// farthest contact, and the part of a long prism past the face, whose near end follows the face. Coming from far behind the
// profile, the first crossing of the face is the start (a round face may be crossed again further on). The face itself first;
// carried on past its edges when it does not cover the profile.
struct Contact {
  double nearest = 0, farthest = 0;
  TopoDS_Shape beyond;
};

Contact start_contact(const TopoDS_Face& profile, const UpTo& surface, const gp_Dir& dir, double reach) {
  const gp_Pnt on = face_samples(profile).front();
  gp_Trsf back;
  back.SetTranslation(gp_Vec(dir) * -reach);
  const TopoDS_Shape longer = BRepPrimAPI_MakePrism(moved(profile, back), gp_Vec(dir) * (2 * reach), Standard_True).Shape();
  const gp_Pnt behind = on.Translated(gp_Vec(dir) * (-reach * 0.98));
  const std::vector<UpTo> tries = tries_of(surface);
  for (const UpTo& t : tries) {
    TopoDS_Shape before;  // the piece from far behind up to the face
    for (const auto& piece : split_by(longer, t, reach))
      if (BRepClass3d_SolidClassifier(piece, behind, 1e-7).State() == TopAbs_IN) before = piece;
    if (before.IsNull()) continue;
    const auto [low, high] = heights(before, on, dir);
    if (high > reach * 0.97) continue;  // not separated: part of the profile misses the face
    Contact c;
    c.farthest = c.nearest = high;
    for (TopExp_Explorer f(before, TopAbs_FACE); f.More(); f.Next()) {
      const double bottom = heights(f.Current(), on, dir).first;
      if (bottom > -reach * 0.97) c.nearest = std::min(c.nearest, bottom);  // the face's part: the sides run back to the far end
    }
    try {
      c.beyond = boolean(BoolOp::Cut, longer, before);
    } catch (const Error&) {
      continue;
    }
    return c;
  }
  throw Error("part of the profile misses the start face, even carried on past its edges, so the extrusion has no start there; pick a larger face");
}

// Start from: Face, Sketch on face: the profiles moved onto the start face's plane (a curved face's tangent plane at its middle)
// and the face offset along its normal, as a sketch projecting them there draws them (derived_extrude_ops makes that sketch,
// in this frame when `frame` is given); the extrusion goes along that plane's normal, on the side the profiles' own normal
// points to.
Profiles profiles_on_face(const Ctx& ctx, const json& in, const Profiles& prof, const Frame* frame = nullptr) {
  const TopoDS_Face face = picked_start_face(ctx, in);
  auto [at, normal] = face_tangent(face);
  BRepAdaptor_Surface surface(face);
  if (surface.GetType() == GeomAbs_Plane) {
    normal = surface.Plane().Axis().Direction();
    if (!surface.Plane().Position().Direct()) normal.Reverse();
    if (face.Orientation() == TopAbs_REVERSED) normal.Reverse();
  }
  const double along = normal.Dot(prof.normal);
  if (std::fabs(along) < 1e-6) throw Error("the start face is edge-on to the profile, so the profile cannot be sketched on it");
  if (along < 0) normal.Reverse();
  const double offset = in.contains("face_offset") ? ctx.length(in, "face_offset") : 0.0;
  const Frame f = frame ? *frame : plane_through(at.Translated(gp_Vec(normal) * offset), gp_Vec(normal));
  // The sources as a projecting sketch names them: a sketch whole, a body's face.
  std::vector<json> sources;
  for (const auto& r : in.value("profiles", json::array())) {
    const json source = r.is_object() && r.contains("sketch") ? json{{"sketch", r["sketch"]}} : r;
    if (std::find(sources.begin(), sources.end(), source) == sources.end()) sources.push_back(source);
  }
  std::vector<Region> regions;
  for (const auto& source : sources) {
    const Sketch projected = derive_sketch(ctx.doc, ctx.scene, f, source, "project", ctx.fresh);
    for (auto& g : sketch_regions(projected, f)) regions.push_back(std::move(g));
  }
  Profiles out;
  out.normal = normal;
  for (const auto& p : prof.faces) {
    const gp_Pnt sample = face_samples(p).front();
    double u = 0, v = 0;
    f.to_local({sample.X(), sample.Y(), sample.Z()}, u, v);
    const int i = region_at(regions, f, u, v);
    if (i < 0) throw Error("a profile does not come out as a region on the start face's plane (its curves overlap there)");
    out.faces.push_back(regions[static_cast<size_t>(i)].face);
  }
  return out;
}

// The extrusion's solid. `starts` (when given) gets each profile's start, as a height along the extrusion from its plane.
TopoDS_Shape make_extrusion(const Ctx& ctx, const json& in, const Profiles& prof, std::vector<double>* starts_out = nullptr) {
  const std::string direction = in.value("direction", "one");
  const std::string extent = in.value("extent", "distance");
  const bool upto = extent == "to_face" || extent == "to_body";
  if (upto && direction != "one") throw Error("up to a face or a body goes one way: set the direction to one");
  if (extent != "distance" && extent != "all" && !upto) throw Error("unknown extent \"" + extent + "\": distance, all, to_face or to_body");
  gp_Vec n(prof.normal);
  if (in.value("flip", false)) n.Reverse();
  const bool from_face = in.value("start", "profile") == "face";
  const double reach = extent == "distance" && !from_face ? 0.0 : scene_reach(ctx, compound_of(std::vector<TopoDS_Shape>(prof.faces.begin(), prof.faces.end())));
  // Each profile's start: a distance along the axis, or where a curved or tilted start face meets it (a flat start at the
  // nearest or farthest contact, or one that follows the face: carved by the part of space beyond the face).
  const std::optional<UpTo> surface = start_surface(ctx, in, n, reach);
  const std::string start_shape = in.value("start_shape", "follow_face");
  const bool follow = surface && start_shape == "follow_face";
  if (follow && direction != "one") throw Error("a start that follows a face goes one way: set the direction to one, or start at the nearest or farthest contact");
  const double face_offset = surface && in.contains("face_offset") ? ctx.length(in, "face_offset") : 0.0;
  std::vector<double> starts, spans;
  std::vector<TopoDS_Shape> beyonds;
  for (const auto& face : prof.faces) {
    ctx.check_cancel();
    if (surface) {
      const Contact c = start_contact(face, *surface, gp_Dir(n), reach);
      starts.push_back((start_shape == "farthest_contact" ? c.farthest : c.nearest) + face_offset);
      spans.push_back(follow ? c.farthest - c.nearest : 0.0);
      gp_Trsf shift;
      shift.SetTranslation(n * face_offset);
      beyonds.push_back(follow ? moved(c.beyond, shift) : TopoDS_Shape());
    } else {
      GProp_GProps g;
      BRepGProp::SurfaceProperties(face, g);
      starts.push_back(extrusion_start(ctx, in, n, g.CentreOfMass()));
      spans.push_back(0.0);
      beyonds.emplace_back();
    }
  }
  if (starts_out) *starts_out = starts;
  double d1 = 0, d2 = 0;
  if (extent == "distance") {
    d1 = ctx.length(in, "distance");
    d2 = direction == "two" ? ctx.length(in, "distance2") : 0;
    if (direction == "symmetric") d1 = d2 = d1 / 2;
    if (std::fabs(d1 + d2) < 1e-7) throw Error("the extrusion distance is zero");
    if (follow && d1 < 0) throw Error("a start that follows a face needs a positive distance: flip the direction instead");
  } else if (extent == "all") {
    std::tie(d1, d2) = through_all(ctx, in, prof, n, reach, direction, starts);
  }
  const double taper = extent != "distance" ? 0.0 : (in.contains("taper") ? ctx.angle(in, "taper") : 0.0);
  std::vector<TopoDS_Shape> solids;
  for (size_t i = 0; i < prof.faces.size(); ++i) {
    ctx.check_cancel();
    const TopoDS_Face& face = prof.faces[i];
    TopoDS_Shape base = face;
    const double start = starts[i];
    if (std::fabs(start-d2) > 1e-12) {
      gp_Trsf back;
      back.SetTranslation(n * (start-d2));
      base = moved(face, back);
    }
    TopoDS_Shape prism;
    if (upto) {
      prism = up_to(ctx, in, base, n, reach);
    } else {
      // Following the start face, the distance runs from it everywhere: from the nearest contact over the spread, then
      // the part beyond the face moved on by the distance is cut away below.
      prism = BRepPrimAPI_MakePrism(base, n * (d1 + d2 + (extent == "distance" ? spans[i] : 0.0)), Standard_True).Shape();
      if (std::fabs(taper) > 1e-9) {
        // Tilt every side face about the base plane; positive opens up away from the profile.
        const gp_Dir pull(n * ((d1 + d2) < 0 ? -1.0 : 1.0));
        gp_Pnt on;
        {
          GProp_GProps g;
          BRepGProp::SurfaceProperties(base, g);
          on = g.CentreOfMass();
        }
        const gp_Pln neutral(on, pull);
        BRepOffsetAPI_DraftAngle draft(prism);
        for (TopExp_Explorer ex(prism, TopAbs_FACE); ex.More(); ex.Next()) {
          const TopoDS_Face f = TopoDS::Face(ex.Current());
          BRepAdaptor_Surface s(f);
          if (s.GetType() == GeomAbs_Plane && std::fabs(std::fabs(s.Plane().Axis().Direction().Dot(pull)) - 1.0) < 1e-9) continue;  // the caps
          draft.Add(f, pull, -taper, neutral);
          if (!draft.AddDone()) throw Error("that taper angle cannot be applied to this profile");
        }
        draft.Build();
        if (!draft.IsDone()) throw Error("that taper angle cannot be applied to this profile");
        prism = draft.Shape();
      }
    }
    if (!beyonds[i].IsNull()) {
      try {
        prism = boolean(BoolOp::Common, prism, beyonds[i]);
        if (extent == "distance") {
          gp_Trsf on;
          on.SetTranslation(n * d1);
          prism = boolean(BoolOp::Cut, prism, moved(beyonds[i], on));
        }
      } catch (const Error&) {
        throw Error("the start cannot follow that face here (the kernel cannot cut the extrusion along it); start at the nearest or farthest contact instead");
      }
      const auto pieces = solids_of(prism);
      if (pieces.empty()) throw Error("following the start face leaves nothing of the extrusion; check the distance and the direction");
      prism = bundle(pieces);
    }
    for (const auto& s : solids_of(prism)) solids.push_back(outward(s));
  }
  if (solids.empty()) throw Error("the extrusion produced no solid");
  // Profiles that touch become one body.
  TopoDS_Shape acc = solids.front();
  for (size_t i = 1; i < solids.size(); ++i) acc = boolean(BoolOp::Fuse, acc, solids[i]);
  return acc;
}

TopoDS_Shape make_revolution(const Ctx& ctx, const json& in, const Profiles& prof) {
  const gp_Ax1 axis = ctx.axis(in.value("axis", json()));
  double angle = ctx.angle(in, "angle");
  if (std::fabs(angle) < 1e-9) throw Error("the revolve angle is zero");
  const bool full = std::fabs(std::fabs(angle) - 2 * M_PI) < 1e-9 || std::fabs(angle) > 2 * M_PI;
  std::vector<TopoDS_Shape> solids;
  for (const auto& face : prof.faces) {
    ctx.check_cancel();
    TopoDS_Shape base = face;
    if (!full && in.value("symmetric", false)) {
      gp_Trsf back;
      back.SetRotation(axis, -angle / 2);
      base = moved(face, back);
    }
    BRepPrimAPI_MakeRevol revol = full ? BRepPrimAPI_MakeRevol(base, axis, Standard_True) : BRepPrimAPI_MakeRevol(base, axis, angle, Standard_True);
    if (!revol.IsDone()) throw Error("the profile cannot be revolved about that axis (it must not cross it)");
    solids.push_back(outward(revol.Shape()));
  }
  TopoDS_Shape acc = solids.front();
  for (size_t i = 1; i < solids.size(); ++i) acc = boolean(BoolOp::Fuse, acc, solids[i]);
  return acc;
}

TopoDS_Wire outer_wire(const TopoDS_Face& f) { return BRepTools::OuterWire(f); }

// A planar face moved along a path, corners of the path mitred. Holes in the face stay holes.
TopoDS_Shape sweep_face(const TopoDS_Wire& path, const TopoDS_Face& face, const char* failure) {
  auto solid_of = [&](const TopoDS_Wire& section) {
    BRepOffsetAPI_MakePipeShell mk(path);
    mk.SetMode(Standard_False);  // corrected Frenet: no twisting on planar paths
    mk.SetTransitionMode(BRepBuilderAPI_RightCorner);
    mk.Add(section);
    if (!mk.IsReady()) throw Error(failure);
    mk.Build();
    if (!mk.IsDone() || !mk.MakeSolid()) throw Error(failure);
    return outward(mk.Shape());
  };
  const TopoDS_Wire outer = outer_wire(face);
  TopoDS_Shape result = solid_of(outer);
  for (TopExp_Explorer ex(face, TopAbs_WIRE); ex.More(); ex.Next())
    if (!ex.Current().IsSame(outer)) result = boolean(BoolOp::Cut, result, solid_of(TopoDS::Wire(ex.Current())));
  return result;
}

TopoDS_Shape make_hole_tool(const Ctx& ctx, const json& in, const gp_Pnt& at, const gp_Dir& into, double reach) {
  const double d = ctx.length(in, "diameter");
  if (d <= 0) throw Error("the hole diameter must be positive");
  const bool all = in.value("extent", "distance") == "all";
  const double depth = all ? reach : ctx.length(in, "depth");
  if (depth <= 0) throw Error("the hole depth must be positive");
  const gp_Ax2 ax(at, into);
  TopoDS_Shape tool = BRepPrimAPI_MakeCylinder(ax, d / 2, depth).Shape();
  if (!all && in.value("tip", "flat") == "angled") {
    const double tip = ctx.angle(in, "tip_angle");
    if (tip <= 0 || tip >= M_PI) throw Error("the tip angle must be between 0 and 180 degrees");
    const double h = (d / 2) / std::tan(tip / 2);
    const gp_Ax2 tipAx(at.Translated(gp_Vec(into) * depth), into);
    tool = boolean(BoolOp::Fuse, tool, BRepPrimAPI_MakeCone(tipAx, d / 2, 0.0, h).Shape());
  }
  const std::string type = in.value("type", "simple");
  // Start a hair above the surface so the opening is cut clean even on a slightly uneven face.
  const gp_Ax2 above(at.Translated(gp_Vec(into) * -1e-3), into);
  if (type == "counterbore") {
    const double cbd = ctx.length(in, "cb_diameter"), cbh = ctx.length(in, "cb_depth");
    if (cbd <= d) throw Error("the counterbore must be wider than the hole");
    tool = boolean(BoolOp::Fuse, tool, BRepPrimAPI_MakeCylinder(above, cbd / 2, cbh + 1e-3).Shape());
  } else if (type == "countersink") {
    const double csd = ctx.length(in, "cs_diameter"), csa = ctx.angle(in, "cs_angle");
    if (csd <= d) throw Error("the countersink must be wider than the hole");
    if (csa <= 0 || csa >= M_PI) throw Error("the countersink angle must be between 0 and 180 degrees");
    const double h = (csd / 2) / std::tan(csa / 2);
    tool = boolean(BoolOp::Fuse, tool, BRepPrimAPI_MakeCone(gp_Ax2(at, into), csd / 2, 0.0, h).Shape());
  } else {
    tool = boolean(BoolOp::Fuse, tool, BRepPrimAPI_MakeCylinder(above, d / 2, 2e-3).Shape());
  }
  return tool;
}

// "Fillet \"Web edges\"" (the label alone for an unnamed feature): how errors name the feature that failed.
std::string feature_title(const std::string& kind, const std::string& name) {
  const FeatureSpec* spec = feature_spec(kind);
  const std::string label = spec ? spec->label : kind;
  return name.empty() ? label : label + " \"" + name + "\"";
}

// A length as errors write it: 12, 2.5, 0.25 (mm, at most two decimals).
std::string mm_text(double v) {
  std::ostringstream s;
  s.precision(2);
  s << std::fixed << v;
  std::string t = s.str();
  while (!t.empty() && t.back() == '0') t.pop_back();
  if (!t.empty() && t.back() == '.') t.pop_back();
  return t;
}

// Into the material at p (a hole at a point in space or a vertex): the inward normal of the nearest face of these bodies
// where p meets it, or where p projects onto it. Bodies are tried nearest box first. Empty when there is no body.
std::optional<gp_Dir> inward_normal(const Ctx& ctx, const std::vector<std::string>& bodies, const gp_Pnt& p) {
  Bnd_Box at;
  at.Add(p);
  std::vector<std::pair<double, TopoDS_Shape>> order;
  for (const auto& id : bodies) {
    const TopoDS_Shape shape = ctx.node_shape(id);
    if (shape.IsNull() || solids_of(shape).empty()) continue;
    const Bnd_Box b = box_of(shape);
    if (!b.IsVoid()) order.push_back({b.Distance(at), shape});
  }
  std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  const TopoDS_Vertex vertex = BRepBuilderAPI_MakeVertex(p);
  double best = std::numeric_limits<double>::max();
  std::optional<gp_Dir> found;
  // The outward normal of a face at the point of it nearest p, and how far that is.
  auto normal_on = [&](const TopoDS_Face& face) -> std::optional<std::pair<double, gp_Vec>> {
    BRepExtrema_DistShapeShape d(vertex, face, Extrema_ExtFlag_MIN);
    if (!d.IsDone() || d.NbSolution() < 1) return std::nullopt;
    Standard_Real u = 0, v = 0;
    if (d.SupportTypeShape2(1) == BRepExtrema_IsInFace) d.ParOnFaceS2(1, u, v);
    else {
      BRepAdaptor_Surface s(face);
      u = (s.FirstUParameter() + s.LastUParameter()) / 2, v = (s.FirstVParameter() + s.LastVParameter()) / 2;
      GeomAPI_ProjectPointOnSurf project(d.PointOnShape2(1), BRep_Tool::Surface(face));
      if (project.NbPoints() > 0) project.LowerDistanceParameters(u, v);
    }
    gp_Pnt q;
    gp_Vec n;
    BRepGProp_Face(face).Normal(u, v, q, n);
    if (n.Magnitude() < 1e-12) return std::nullopt;
    return std::make_pair(d.Value(), n.Normalized());
  };
  for (const auto& [boxDistance, shape] : order) {
    if (boxDistance > best + 1e-9) break;
    ctx.check_cancel();
    BRepExtrema_DistShapeShape d(vertex, shape, Extrema_ExtFlag_MIN);
    if (!d.IsDone() || d.NbSolution() < 1 || d.Value() > best + 1e-9) continue;
    best = d.Value();
    // The face it lies on, or the faces of the edge or vertex it is nearest: the one facing p most.
    std::vector<TopoDS_Face> faces;
    const TopoDS_Shape support = d.SupportOnShape2(1);
    if (d.SupportTypeShape2(1) == BRepExtrema_IsInFace) faces.push_back(TopoDS::Face(support));
    else {
      TopTools_IndexedDataMapOfShapeListOfShape owners;
      TopExp::MapShapesAndAncestors(shape, support.ShapeType(), TopAbs_FACE, owners);
      if (owners.Contains(support))
        for (TopTools_ListIteratorOfListOfShape it(owners.FindFromKey(support)); it.More(); it.Next()) faces.push_back(TopoDS::Face(it.Value()));
    }
    const gp_Vec away(d.PointOnShape2(1), p);
    double facing = -std::numeric_limits<double>::max();
    for (const auto& face : faces) {
      const auto n = normal_on(face);
      if (!n) continue;
      const double score = away.Magnitude() > 1e-9 ? n->second.Dot(away.Normalized()) : 0.0;
      if (!found || score > facing + 1e-9) {
        facing = score;
        found = gp_Dir(n->second.Reversed());
      }
    }
  }
  return found;
}

// One fillet or chamfer of a body's edges (mcp-eval 2026-10-06). Empty when the kernel cannot: it throws (the
// TopOpeBRepDS_DataStructure::Point a too large concave blend gave), says it is not done, or leaves no solid. `follow`: other
// edges of `body` to carry over into the result (each one's images), for the next blend of a sequence.
struct Blend {
  bool fillet = true;
  bool two = false;  // chamfer with two distances
  double r = 0, r2 = 0;
};

// Where an edge runs and how long it is: to find it again in a result the kernel rebuilt.
struct EdgeMark {
  gp_Pnt mid;
  double length = 0, tolerance = 0;
};
std::optional<EdgeMark> edge_mark(const TopoDS_Edge& e) {
  if (BRep_Tool::Degenerated(e)) return std::nullopt;
  BRepAdaptor_Curve c(e);
  return EdgeMark{c.Value((c.FirstParameter() + c.LastParameter()) / 2), GCPnts_AbscissaPoint::Length(c), BRep_Tool::Tolerance(e)};
}

// A blend's result for each edge of `group` (edges of the blended body): its images. The edges of the blended contours
// (an edge takes its whole tangent chain along) are gone into the blend. One the kernel only rebuilt (a fillet remakes the
// faces around it, and IsDeleted says yes for edges it never touched: one edge of a spline outline at a time used to
// carry 2 of 198 waiting edges over and drop the rest, so the fillet "succeeded" with almost none of them) is found in the
// result by where it runs. False when one is not found: the sequence cannot go on without it.
bool carry_edges(BRepFilletAPI_LocalOperation& local, BRepBuilderAPI_MakeShape& mk, const TopoDS_Shape& result, std::vector<TopoDS_Edge>& group) {
  TopTools_IndexedMapOfShape taken, kept;
  for (int c = 1; c <= local.NbContours(); ++c)
    for (int k = 1; k <= local.NbEdges(c); ++k) taken.Add(local.Edge(c, k));
  TopExp::MapShapes(result, TopAbs_EDGE, kept);
  std::vector<std::pair<TopoDS_Edge, EdgeMark>> marks;  // the result's edges, measured once when first needed
  std::vector<TopoDS_Edge> carried;
  for (const auto& e : group) {
    if (taken.Contains(e)) continue;
    const TopTools_ListOfShape& images = mk.Modified(e);
    if (!images.IsEmpty()) {
      for (TopTools_ListIteratorOfListOfShape it(images); it.More(); it.Next())
        if (it.Value().ShapeType() == TopAbs_EDGE) carried.push_back(TopoDS::Edge(it.Value()));
      continue;
    }
    if (kept.Contains(e)) {
      carried.push_back(e);
      continue;
    }
    const auto mine = edge_mark(e);
    if (!mine) continue;  // a degenerated edge has nothing to blend
    if (marks.empty())
      for (int i = 1; i <= kept.Extent(); ++i)
        if (const auto m = edge_mark(TopoDS::Edge(kept(i)))) marks.push_back({TopoDS::Edge(kept(i)), *m});
    const TopoDS_Edge* same = nullptr;
    for (const auto& [candidate, m] : marks) {
      const double reach = 1e-3 + 2 * std::max(mine->tolerance, m.tolerance);
      if (m.mid.Distance(mine->mid) <= reach && std::abs(m.length - mine->length) <= reach + 1e-4 * mine->length) {
        same = &candidate;
        break;
      }
    }
    if (!same) return false;
    carried.push_back(*same);
  }
  group = std::move(carried);
  return true;
}

// `faulty`: when a fillet is not done, the edges of the contours the kernel could not blend.
std::optional<TopoDS_Shape> blend_edges_unguarded(const TopoDS_Shape& body, const std::vector<TopoDS_Edge>& edges, const Blend& how, double scale,
                                                  std::vector<std::vector<TopoDS_Edge>>* follow, std::vector<TopoDS_Edge>* faulty) {
  try {
    std::unique_ptr<BRepFilletAPI_MakeFillet> fillet;
    std::unique_ptr<BRepFilletAPI_MakeChamfer> chamfer;
    BRepBuilderAPI_MakeShape* mk = nullptr;
    BRepFilletAPI_LocalOperation* local = nullptr;
    if (how.fillet) {
      fillet = std::make_unique<BRepFilletAPI_MakeFillet>(body);
      for (const auto& e : edges) fillet->Add(how.r * scale, e);
      mk = local = fillet.get();
    } else {
      chamfer = std::make_unique<BRepFilletAPI_MakeChamfer>(body);
      TopTools_IndexedDataMapOfShapeListOfShape faces;
      if (how.two) TopExp::MapShapesAndAncestors(body, TopAbs_EDGE, TopAbs_FACE, faces);
      for (const auto& e : edges) {
        if (!how.two) {
          chamfer->Add(how.r * scale, e);
          continue;
        }
        if (!faces.Contains(e) || faces.FindFromKey(e).IsEmpty()) throw Error("an edge to chamfer has no face");
        chamfer->Add(how.r * scale, how.r2 * scale, e, TopoDS::Face(faces.FindFromKey(e).First()));
      }
      mk = local = chamfer.get();
    }
    mk->Build();
    if (!mk->IsDone()) {
      if (faulty && fillet)
        for (int i = 1; i <= fillet->NbFaultyContours(); ++i) {
          const int c = fillet->FaultyContour(i);
          for (int k = 1; k <= fillet->NbEdges(c); ++k) faulty->push_back(fillet->Edge(c, k));
        }
      return std::nullopt;
    }
    const TopoDS_Shape result = mk->Shape();
    if (solids_of(result).empty()) return std::nullopt;
    if (follow)
      for (auto& group : *follow)
        if (!carry_edges(*local, *mk, result, group)) return std::nullopt;
    return result;
  } catch (const Standard_Failure&) {
    return std::nullopt;
  }
}
// The kernel can also fault outright: an access violation in ChFi3d (BRep_Tool::CurveOnSurface from StartSol, on top edges
// of joined extrusions with short spline edges and walls thinner than the blend, 2026-11-26) ended the whole app. Under
// the kernel guard the fault is a Standard_Failure at ChFi3d's own try block (it then reports the contour faulty and the
// fillet not done) or, outside one, an empty result here: either way one more "does not fit", so the caller's refusal and
// its search for a size that fits carry on.
std::optional<TopoDS_Shape> blend_edges(const TopoDS_Shape& body, const std::vector<TopoDS_Edge>& edges, const Blend& how, double scale = 1,
                                        std::vector<std::vector<TopoDS_Edge>>* follow = nullptr, std::vector<TopoDS_Edge>* faulty = nullptr) {
  auto done = kernel_guarded([&] { return blend_edges_unguarded(body, edges, how, scale, follow, faulty); });
  return done ? *done : std::nullopt;
}

// The same edges blended one at a time, each on the result of the last: what a fillet of several edges together cannot
// always do (one blend running into the next). Empty when one of them fails; `failed` then says which (index into edges).
std::optional<TopoDS_Shape> blend_one_by_one(const Ctx& ctx, const TopoDS_Shape& body, const std::vector<TopoDS_Edge>& edges, const Blend& how, size_t* failed = nullptr) {
  TopoDS_Shape current = body;
  std::vector<std::vector<TopoDS_Edge>> pending;
  for (const auto& e : edges) pending.push_back({e});
  for (size_t i = 0; i < pending.size(); ++i) {
    ctx.check_cancel();
    if (pending[i].empty()) continue;  // an earlier blend took it in
    std::vector<std::vector<TopoDS_Edge>> later(pending.begin() + long(i) + 1, pending.end());
    const auto next = blend_edges(current, pending[i], how, 1, &later);
    if (!next) {
      if (failed) *failed = i;
      return std::nullopt;
    }
    std::copy(later.begin(), later.end(), pending.begin() + long(i) + 1);
    current = *next;
  }
  return current;
}

std::vector<TopoDS_Shape> world_bodies(const Ctx& ctx, const json& refs, std::vector<std::string>* ids = nullptr, bool meshes = false) {
  std::vector<TopoDS_Shape> out;
  const std::vector<std::string> nodes = body_ids(ctx, refs);
  if (nodes.empty()) throw Error("pick at least one body");
  for (const auto& id : nodes) out.push_back(meshes ? ctx.any_shape(id) : ctx.node_shape(id));
  if (ids) *ids = nodes;
  return out;
}

// The nodes a move places as they are, each once: the picked bodies and components (one under another picked one goes with
// it), a linked file's part standing for the whole file (its top nodes). Nothing is rebuilt: their geometry and body keys
// stay, so a preview only draws them elsewhere and a commit only relocates them.
std::vector<std::string> placed_nodes(const Ctx& ctx, const json& refs) {
  std::vector<std::string> picked;
  std::set<std::string> files;  // import ops whose tops are taken
  auto take = [&](const std::string& id) {
    if (std::find(picked.begin(), picked.end(), id) == picked.end()) picked.push_back(id);
  };
  if (refs.is_array())
    for (const auto& r : refs) {
      const std::string id = Ref::from_json(r).body;
      const Node* n = ctx.scene.node(id);
      if (!n) throw Error("a referenced body no longer exists");
      if (!n->linked) take(id);
      else if (files.insert(n->source_op).second)
        for (const auto& top : linked_tops(ctx.scene, id)) take(top);
    }
  const std::set<std::string> all(picked.begin(), picked.end());
  std::vector<std::string> out;
  for (const auto& id : picked) {
    bool inside = false;
    for (const Node* n = ctx.scene.node(id); n && !n->parent.empty() && !inside; n = ctx.scene.node(n->parent)) inside = all.count(n->parent) > 0;
    if (!inside) out.push_back(id);
  }
  return out;
}

// ---------------------------------------------------------------- align
// A point, line or plane an Align input names, in world coordinates: where it is and its direction (a plane's normal).
struct AlignGeo {
  enum Kind { Point, Line, Plane } kind = Point;
  gp_Pnt at;
  gp_Dir dir;
  gp_Dir x = gp_Dir(1, 0, 0);  // a plane's x (its frame's), for Align's "frame"
};

AlignGeo align_geo(const Ctx& ctx, const json& in, const std::string& side) {
  const std::string what = in.value(side, std::string("plane"));
  AlignGeo g;
  if (what == "point") {
    const Points p = resolve_points(ctx, in.value(side + "_point", json()));
    if (p.at.empty()) throw Error(side == "from" ? "pick the point to align" : "pick the point to align it to");
    g.at = p.at.front();
  } else if (what == "line") {
    const gp_Ax1 a = ctx.axis(in.value(side + "_line", json()));
    g.kind = AlignGeo::Line;
    g.at = a.Location();
    g.dir = a.Direction();
  } else if (what == "plane") {
    const Frame f = ctx.plane(in.value(side + "_plane", json()));
    g.kind = AlignGeo::Plane;
    g.at = pnt(f.origin);
    g.dir = gp_Dir(vec(f.normal()));
    g.x = gp_Dir(vec(f.x));
  } else {
    throw Error("align: \"" + side + "\" must be point, line or plane");
  }
  return g;
}

gp_Dir square_to(const gp_Dir& d) {  // a direction at right angles to d
  const gp_Vec v = gp_Vec(d).Crossed(std::fabs(d.X()) < 0.9 ? gp_Vec(1, 0, 0) : gp_Vec(0, 1, 0));
  return gp_Dir(v);
}

gp_Dir laid_on(const gp_Dir& d, const gp_Dir& normal) {  // d with its part along the normal taken out (any direction in the plane when none is left)
  const gp_Vec v = gp_Vec(d) - gp_Vec(normal) * gp_Vec(d).Dot(gp_Vec(normal));
  return v.Magnitude() < 1e-9 ? square_to(normal) : gp_Dir(v);
}

// The least turn about `at` taking direction a onto b (half a turn when they are opposite).
gp_Trsf turn(const gp_Pnt& at, const gp_Dir& a, const gp_Dir& b) {
  gp_Trsf t;
  const double dot = std::clamp(a.Dot(b), -1.0, 1.0);
  if (dot > 1 - 1e-12) return t;
  const gp_Vec axis = gp_Vec(a).Crossed(gp_Vec(b));
  t.SetRotation(gp_Ax1(at, axis.Magnitude() < 1e-9 ? square_to(a) : gp_Dir(axis)), std::acos(dot));
  return t;
}

gp_Pnt nearest_on(const gp_Pnt& p, const gp_Pnt& o, const gp_Dir& d) { return o.Translated(gp_Vec(d) * gp_Vec(o, p).Dot(gp_Vec(d))); }

}  // namespace

// Point pairs: from_points[i] onto to_points[i], the least-squares rigid move; what each pair is off by after it into
// `report` (the result's "pairs", "rms", "max_residual", "dropped_pair" 1-based, "note").
static gp_Trsf pair_motion(const Ctx& ctx, const json& in, json* report) {
  const Points from = resolve_points(ctx, in.value("from_points", json()));
  const Points to = resolve_points(ctx, in.value("to_points", json()));
  if (from.at.empty()) throw Error("pick points on the bodies and the matching points on the target, in turn");
  const pairs::PairFit fit = pairs::fit_pairs(from.at, to.at, in.value("drop_outlier", true));
  if (report) {
    json list = json::array();
    for (size_t i = 0; i < from.at.size(); ++i)
      list.push_back({{"pair", i + 1},
                      {"from", {from.at[i].X(), from.at[i].Y(), from.at[i].Z()}},
                      {"to", {to.at[i].X(), to.at[i].Y(), to.at[i].Z()}},
                      {"residual", fit.residuals[i]},
                      {"used", int(i) != fit.dropped}});
    (*report)["pairs"] = list;
    (*report)["rms"] = fit.rms;
    (*report)["max_residual"] = fit.max;
    if (fit.dropped >= 0) {
      (*report)["dropped_pair"] = fit.dropped + 1;
      char text[160];
      std::snprintf(text, sizeof text, "pair %d left out: %.3g mm off, the others %.3g mm rms", fit.dropped + 1, fit.residuals[size_t(fit.dropped)], fit.rms);
      (*report)["note"] = text;
    }
  }
  return fit.motion;
}

json point_positions(const Document& doc, const Scene& scene, const json& refs, const Cancel& cancel) {
  std::vector<ParamDef> defs;
  for (const auto& p : scene.params) defs.push_back({p.id, p.name, p.expr, p.comment});
  const ParamTable params(defs, scene.units);
  const std::map<std::string, TopoDS_Shape> fresh;
  const Ctx ctx{doc, params, scene, fresh, cancel};
  json out = json::array();
  if (!refs.is_array()) return out;
  for (const auto& r : refs) {
    ctx.check_cancel();
    try {
      const Points p = resolve_points(ctx, json::array({r}));
      out.push_back(p.at.empty() ? json() : json::array({p.at[0].X(), p.at[0].Y(), p.at[0].Z()}));
    } catch (const std::exception&) {
      out.push_back(json());
    }
  }
  return out;
}

// 3-2-1 (the reverse-engineering way): Primary, a plane onto a plane (fixes three: it is flush or facing, slides in the plane
// and turns about its normal are free); Secondary, a line along a line or a plane onto a plane, solved with only that turn
// and an in-plane slide (a line leaves the slide along it free; a plane the slide along the two planes' meeting); Tertiary,
// a point onto a point or a plane onto a plane, solved with only the last slide. Each step keeps what the earlier ones fixed.
// A step not given yet is skipped; `report` gets "free" (what is still free: slides and turns with their directions) and
// "steps" (the steps that applied).
static gp_Trsf sequence_motion(const Ctx& ctx, const json& in, bool facing, json* report) {
  auto given = [&](const char* key) {
    const json v = in.value(key, json());
    return !(v.is_null() || (v.is_array() && v.empty()));
  };
  auto flat = [](const gp_Vec& v, const gp_Dir& n) { return v - gp_Vec(n) * v.Dot(gp_Vec(n)); };  // v laid into the plane square to n
  auto signed_angle = [](const gp_Vec& a, const gp_Vec& b, const gp_Dir& about) { return std::atan2(a.Crossed(b).Dot(gp_Vec(about)), a.Dot(b)); };
  if (!given("primary_from") || !given("primary_to")) throw Error("pick the primary planes: a plane of the bodies and the plane it goes onto");
  const Frame pf = ctx.plane(in["primary_from"]), pt = ctx.plane(in["primary_to"]);
  const gp_Dir na(vec(pf.normal())), nb(vec(pt.normal()));
  const bool against = facing != in.value("flip", false);
  gp_Trsf m = turn(pnt(pf.origin), na, against ? nb.Reversed() : nb);
  auto shift = [&](const gp_Vec& v) {
    gp_Trsf t;
    t.SetTranslation(v);
    m = t * m;
  };
  shift(gp_Vec(nb) * gp_Vec(pnt(pf.origin).Transformed(m), pnt(pt.origin)).Dot(gp_Vec(nb)));
  json steps = json::array({"primary"});
  bool turning = true;  // the turn about the primary normal is still free
  std::optional<gp_Dir> slide;  // after the secondary: the one slide left
  const std::string secondary = in.value("secondary", std::string("line"));
  if (secondary == "line" && given("secondary_from_line") && given("secondary_to_line")) {
    const gp_Ax1 from = ctx.axis(in["secondary_from_line"]), to = ctx.axis(in["secondary_to_line"]);
    const gp_Vec d = flat(gp_Vec(from.Direction().Transformed(m)), nb);
    gp_Vec e = flat(gp_Vec(to.Direction()), nb);
    if (d.Magnitude() < 1e-6 || e.Magnitude() < 1e-6)
      throw Error("the secondary line stands square to the primary plane: it cannot fix the turn; pick a line lying along the plane");
    if (d.Dot(e) < 0) e.Reverse();  // a line along a line the nearer way round
    gp_Trsf r;
    r.SetRotation(gp_Ax1(from.Location().Transformed(m), nb), signed_angle(d, e, nb));
    m = r * m;
    const gp_Vec across = gp_Vec(nb).Crossed(e).Normalized();  // in the plane, square to the line
    shift(across * gp_Vec(from.Location().Transformed(m), to.Location()).Dot(across));
    turning = false;
    slide = gp_Dir(e);
    steps.push_back("secondary");
  } else if (secondary == "plane" && given("secondary_from_plane") && given("secondary_to_plane")) {
    const Frame sf = ctx.plane(in["secondary_from_plane"]), st = ctx.plane(in["secondary_to_plane"]);
    const gp_Dir ks(vec(st.normal()));
    const gp_Vec d = flat(gp_Vec(gp_Dir(vec(sf.normal())).Transformed(m)), nb);
    gp_Vec e = flat(gp_Vec(ks), nb);
    if (d.Magnitude() < 1e-6 || e.Magnitude() < 1e-6)
      throw Error("the secondary plane lies along the primary one: it cannot fix the turn; pick a plane across it");
    if (against) e.Reverse();  // faces put together face each other, as the primary's (Flip: flush)
    gp_Trsf r;
    r.SetRotation(gp_Ax1(pnt(sf.origin).Transformed(m), nb), signed_angle(d, e, nb));
    m = r * m;
    const gp_Vec u = e.Normalized();
    const double reach = u.Dot(gp_Vec(ks));
    if (std::fabs(reach) < 1e-6) throw Error("the secondary plane lies along the primary one: it cannot fix the turn; pick a plane across it");
    shift(u * (gp_Vec(pnt(sf.origin).Transformed(m), pnt(st.origin)).Dot(gp_Vec(ks)) / reach));
    turning = false;
    slide = gp_Dir(gp_Vec(nb).Crossed(u));
    steps.push_back("secondary");
  }
  const std::string tertiary = in.value("tertiary", std::string("point"));
  if (slide && tertiary == "point" && given("tertiary_from_point") && given("tertiary_to_point")) {
    const Points a = resolve_points(ctx, in["tertiary_from_point"]), b = resolve_points(ctx, in["tertiary_to_point"]);
    if (a.at.empty() || b.at.empty()) throw Error("pick the tertiary points: one of the bodies and the one it goes onto");
    shift(gp_Vec(*slide) * gp_Vec(a.at.front().Transformed(m), b.at.front()).Dot(gp_Vec(*slide)));
    slide.reset();
    steps.push_back("tertiary");
  } else if (slide && tertiary == "plane" && given("tertiary_from_plane") && given("tertiary_to_plane")) {
    const Frame tf = ctx.plane(in["tertiary_from_plane"]), tt = ctx.plane(in["tertiary_to_plane"]);
    const gp_Vec k(vec(tt.normal()));
    const double reach = gp_Vec(*slide).Dot(k);
    if (std::fabs(reach) < 0.05) throw Error("the tertiary plane runs along the slide that is left: it cannot stop it; pick a plane across it");
    shift(gp_Vec(*slide) * (gp_Vec(pnt(tf.origin).Transformed(m), pnt(tt.origin)).Dot(k) / reach));
    slide.reset();
    steps.push_back("tertiary");
  }
  if (report) {
    json free = json::array();
    auto dir = [](const gp_Dir& d) { return json::array({d.X(), d.Y(), d.Z()}); };
    if (turning) {
      const gp_Dir x = laid_on(gp_Dir(vec(pt.x)), nb), y = gp_Dir(gp_Vec(nb).Crossed(gp_Vec(x)));
      free.push_back({{"slide", dir(x)}});
      free.push_back({{"slide", dir(y)}});
      free.push_back({{"turn", dir(nb)}});
    } else if (slide) {
      free.push_back({{"slide", dir(*slide)}});
    }
    (*report)["free"] = free;
    (*report)["steps"] = steps;
  }
  return m;
}

gp_Trsf align_motion(const Ctx& ctx, const json& in, bool facing, json* report) {
  if (in.value("from", std::string()) == "point_pairs") return pair_motion(ctx, in, report);
  if (in.value("from", std::string()) == "sequence") return sequence_motion(ctx, in, facing, report);
  const AlignGeo from = align_geo(ctx, in, "from"), to = align_geo(ctx, in, "to");
  const std::string motion = in.value("motion", std::string("move_and_rotate"));
  if (motion != "move_and_rotate" && motion != "move" && motion != "rotate") throw Error("align: motion must be move_and_rotate, move or rotate");
  const bool rotating = motion != "move", moving = motion != "rotate", flip = in.value("flip", false);
  // Frame onto frame (a scan's fitted axes onto XY): the From plane's origin onto the To plane's, its normal against it
  // (flush with Flip, or always for a sketch) and its x along the To plane's x; Turn about it and Offset after that.
  if (from.kind == AlignGeo::Plane && to.kind == AlignGeo::Plane && in.value("frame", false) && rotating && moving) {
    const bool against = facing != flip;
    const gp_Dir tn = against ? to.dir.Reversed() : to.dir;
    const gp_Dir tx = laid_on(to.x, tn);
    gp_Trsf placed;  // the From frame's axes onto (tx, tn) with the origin onto the To origin
    placed.SetDisplacement(gp_Ax3(from.at, from.dir, laid_on(from.x, from.dir)), gp_Ax3(to.at, tn, tx));
    gp_Trsf lifted, spun;
    if (in.contains("offset")) lifted.SetTranslation(gp_Vec(to.dir) * ctx.length(in, "offset"));
    if (in.contains("angle"))
      if (const double a = ctx.angle(in, "angle"); std::fabs(a) > 1e-12) spun.SetRotation(gp_Ax1(to.at, to.dir), a);
    return lifted * spun * placed;
  }
  // The turn, about the From point: a line along the line (the nearer way round), a face against the face (facing it; flush
  // with Flip, or always for a sketch), a line into the plane, a plane through the line.
  gp_Trsf turned;
  if (rotating && (from.kind == AlignGeo::Point || to.kind == AlignGeo::Point)) {
    if (!moving) throw Error("a point has no direction to turn by: align a line or a plane, or let it move");
  } else if (rotating) {
    gp_Dir target;
    if (from.kind == to.kind) {
      target = to.dir;
      if (from.kind == AlignGeo::Line ? from.dir.Dot(to.dir) < 0 : facing) target.Reverse();
    } else {
      target = laid_on(from.dir, to.dir);  // a line laid into the plane, or a plane's normal laid square to the line
    }
    if (flip) target.Reverse();
    turned = turn(from.at, from.dir, target);
  }
  const gp_Pnt at = from.at.Transformed(turned);
  const gp_Dir dir = from.kind == AlignGeo::Point ? gp_Dir(0, 0, 1) : from.dir.Transformed(turned);
  // The move that puts it there: onto the point, the line or the plane, square to them.
  gp_Vec shift;
  if (moving) {
    if (to.kind == AlignGeo::Plane) shift = gp_Vec(to.dir) * gp_Vec(at, to.at).Dot(gp_Vec(to.dir));
    else if (from.kind == AlignGeo::Plane) shift = gp_Vec(dir) * gp_Vec(at, to.at).Dot(gp_Vec(dir));  // the plane through it
    else if (to.kind == AlignGeo::Point) shift = gp_Vec(from.kind == AlignGeo::Line ? nearest_on(to.at, at, dir) : at, to.at);
    else shift = gp_Vec(at, nearest_on(at, to.at, to.dir));
    if (to.kind == AlignGeo::Plane && in.contains("offset")) shift += gp_Vec(to.dir) * ctx.length(in, "offset");
  }
  gp_Trsf moved;
  moved.SetTranslation(shift);
  // A turn about the line, or about the plane's normal through where the From point arrived: it stays aligned.
  gp_Trsf spun;
  if (to.kind != AlignGeo::Point && in.contains("angle")) {
    const double a = ctx.angle(in, "angle");
    if (std::fabs(a) > 1e-12) spun.SetRotation(gp_Ax1(to.kind == AlignGeo::Line ? to.at : at.Translated(shift), to.dir), a);
  }
  return spun * moved * turned;
}

TopoDS_Shape make_gear(const std::string& type, int z, double m, double alpha, double width, double bore, double rim, double backlash, double phase,
                       double rack_height);  // gear.cpp

Out compute_cloud_feature(const Ctx& ctx, const std::string& kind, const json& in);  // cloud_features.cpp
std::optional<Out> compute_mesh_feature(const Ctx& ctx, const std::string& kind, const json& in);  // mesh_features.cpp

std::vector<std::string> feature_body_nodes(const Ctx& ctx, const json& refs) { return body_ids(ctx, refs); }
std::vector<std::string> feature_placed_nodes(const Ctx& ctx, const json& refs) { return placed_nodes(ctx, refs); }

Out compute_feature(const Ctx& ctx, const std::string& kind, const json& in) {
  if (kind.rfind("cloud_", 0) == 0) return compute_cloud_feature(ctx, kind, in);
  if (std::optional<Out> mesh = compute_mesh_feature(ctx, kind, in)) return std::move(*mesh);
  const FeatureSpec* spec = feature_spec(kind);
  if (!spec) throw Error("unknown feature kind: " + kind);
  Out out;

  // ---- primitives
  if (kind == "box" || kind == "cylinder" || kind == "sphere" || kind == "cone" || kind == "torus") {
    const Frame frame = ctx.plane(in.value("plane", json{{"base", "xy"}}));
    const gp_Trsf place = placement(frame, in.contains("x") ? ctx.length(in, "x") : 0.0, in.contains("y") ? ctx.length(in, "y") : 0.0);
    TopoDS_Shape s;
    if (kind == "box") {
      const double l = ctx.length(in, "length"), w = ctx.length(in, "width"), h = ctx.length(in, "height");
      if (l <= 0 || w <= 0 || std::fabs(h) < 1e-9) throw Error("the box sizes must be positive");
      const bool c = in.value("centered", true);
      s = BRepPrimAPI_MakeBox(gp_Pnt(c ? -l / 2 : 0, c ? -w / 2 : 0, std::min(0.0, h)), l, w, std::fabs(h)).Shape();
    } else if (kind == "cylinder") {
      const double d = ctx.length(in, "diameter"), h = ctx.length(in, "height");
      if (d <= 0 || std::fabs(h) < 1e-9) throw Error("the cylinder sizes must be positive");
      s = BRepPrimAPI_MakeCylinder(gp_Ax2(gp_Pnt(0, 0, std::min(0.0, h)), gp_Dir(0, 0, 1)), d / 2, std::fabs(h)).Shape();
    } else if (kind == "sphere") {
      const double d = ctx.length(in, "diameter");
      if (d <= 0) throw Error("the sphere diameter must be positive");
      s = BRepPrimAPI_MakeSphere(d / 2).Shape();
    } else if (kind == "cone") {
      const double d1 = ctx.length(in, "diameter"), d2 = ctx.length(in, "top_diameter"), h = ctx.length(in, "height");
      if (d1 < 0 || d2 < 0 || h <= 0 || std::fabs(d1 - d2) < 1e-9) throw Error("a cone needs two different diameters and a positive height");
      s = BRepPrimAPI_MakeCone(d1 / 2, d2 / 2, h).Shape();
    } else {
      const double d = ctx.length(in, "diameter"), sec = ctx.length(in, "section");
      if (d <= 0 || sec <= 0 || sec >= d) throw Error("the section must be thinner than the ring");
      s = BRepPrimAPI_MakeTorus(d / 2, sec / 2).Shape();
    }
    apply_operation(ctx, in, moved(s, place), out);
    return out;
  }

  if (kind == "extrude") {
    Profiles profiles=resolve_profiles(ctx,in.value("profiles",json()));
    // Sketch on face: the profiles on the start face's plane, extruded from there (derived_extrude_ops makes that sketch).
    json use = in;
    if (in.value("start", "profile") == "face" && in.value("start_shape", "follow_face") == "sketch_on_face") {
      profiles = profiles_on_face(ctx, in, profiles);
      use["start"] = "profile";
    }
    std::vector<double> starts;
    const TopoDS_Shape tool = healed(make_extrusion(ctx, use, profiles, &starts));
    if (in.value("operation", "new") == "auto") {
      try {
        out.operation = extrude_operation(ctx, use, profiles, tool, starts);
      } catch (const Standard_Failure&) {  // a point the kernel cannot classify: the tool's overlap decides (apply_operation)
      }
    }
    apply_operation(ctx, in, tool, out);
    GProp_GProps properties;BRepGProp::SurfaceProperties(profiles.faces.front(),properties);
    gp_Vec axis(profiles.normal);if(in.value("flip",false))axis.Reverse();
    const auto origin=properties.CentreOfMass().Translated(axis*starts.at(0));
    if(in.value("direction","one")=="symmetric")axis*=.5;
    if(in.value("extent","distance")=="distance")out.extra["distance_handle"]={{"origin",{origin.X(),origin.Y(),origin.Z()}},{"axis",{axis.X(),axis.Y(),axis.Z()}},{"value",ctx.length(in,"distance")}};
    return out;
  }
  if (kind == "revolve") {
    apply_operation(ctx, in, make_revolution(ctx, in, resolve_profiles(ctx, in.value("profiles", json()))), out);
    return out;
  }
  if (kind == "sweep") {
    const Profiles prof = resolve_profiles(ctx, in.value("profiles", json()));
    const TopoDS_Wire path = resolve_path(ctx, in.value("path", json()));
    std::vector<TopoDS_Shape> solids;
    for (const auto& f : prof.faces) solids.push_back(sweep_face(path, f, "the profile cannot be swept along that path"));
    TopoDS_Shape acc = solids.front();
    for (size_t i = 1; i < solids.size(); ++i) acc = boolean(BoolOp::Fuse, acc, solids[i]);
    apply_operation(ctx, in, acc, out);
    return out;
  }
  if (kind == "loft") {
    const Profiles prof = resolve_profiles(ctx, in.value("profiles", json()));
    if (prof.faces.size() < 2) throw Error("a loft needs at least two profiles");
    BRepOffsetAPI_ThruSections loft(Standard_True, in.value("ruled", false), 1e-6);
    loft.CheckCompatibility(Standard_True);
    for (const auto& f : prof.faces) loft.AddWire(outer_wire(f));
    loft.Build();
    if (!loft.IsDone()) throw Error("these profiles cannot be lofted");
    apply_operation(ctx, in, outward(loft.Shape()), out);
    return out;
  }
  if (kind == "pipe") {
    const TopoDS_Wire path = resolve_path(ctx, in.value("path", json()));
    const double d = ctx.length(in, "diameter");
    if (d <= 0) throw Error("the pipe diameter must be positive");
    // Section at the start of the path, normal to it.
    TopExp_Explorer ex(path, TopAbs_EDGE);
    BRepAdaptor_Curve c(TopoDS::Edge(ex.Current()));
    gp_Pnt p;
    gp_Vec t;
    const bool rev = ex.Current().Orientation() == TopAbs_REVERSED;
    c.D1(rev ? c.LastParameter() : c.FirstParameter(), p, t);
    if (rev) t.Reverse();
    const gp_Ax2 ax(p, gp_Dir(t));
    auto disc = [&](double r) {
      const TopoDS_Wire w = BRepBuilderAPI_MakeWire(BRepBuilderAPI_MakeEdge(gp_Circ(ax, r)).Edge()).Wire();
      return BRepBuilderAPI_MakeFace(w, Standard_True).Face();
    };
    auto swept = [&](double r) { return sweep_face(path, disc(r), "the section cannot follow that path (bends tighter than the pipe?)"); };
    TopoDS_Shape s = swept(d / 2);
    if (in.value("hollow", false)) {
      const double wall = ctx.length(in, "thickness");
      if (wall <= 0 || wall >= d / 2) throw Error("the wall must be thinner than the pipe radius");
      s = boolean(BoolOp::Cut, s, swept(d / 2 - wall));
    }
    apply_operation(ctx, in, s, out);
    return out;
  }
  if (kind == "coil") {
    const Frame frame = ctx.plane(in.value("plane", json{{"base", "xy"}}));
    const gp_Trsf place = placement(frame, in.contains("x") ? ctx.length(in, "x") : 0.0, in.contains("y") ? ctx.length(in, "y") : 0.0);
    const double d = ctx.length(in, "diameter"), pitch = ctx.length(in, "pitch"), turns = ctx.number(in, "turns"), size = ctx.length(in, "size");
    if (d <= 0 || pitch <= 0 || turns <= 0 || size <= 0) throw Error("the coil sizes must be positive");
    if (size >= d / 2) throw Error("the section must be smaller than the coil radius");
    if (turns > 500) throw Error("that is more than 500 turns");
    // A helix is a straight line in the (angle, height) parameter space of a cylinder.
    const double r = d / 2, hand = in.value("left", false) ? -1.0 : 1.0;
    Handle(Geom_CylindricalSurface) cyl = new Geom_CylindricalSurface(gp_Ax3(), r);
    Handle(Geom2d_Line) line = new Geom2d_Line(gp_Pnt2d(0, 0), gp_Dir2d(hand * 2 * M_PI, pitch));
    const double len = turns * std::hypot(2 * M_PI, pitch);
    TopoDS_Edge helix = BRepBuilderAPI_MakeEdge(line, cyl, 0.0, len).Edge();
    BRepLib::BuildCurves3d(helix);
    const TopoDS_Wire spine = BRepBuilderAPI_MakeWire(helix).Wire();
    // Section at the start of the helix, in the plane normal to it.
    const gp_Dir tangent(gp_Vec(0, hand * 2 * M_PI * r, pitch));
    const gp_Ax2 ax(gp_Pnt(r, 0, 0), tangent, gp_Dir(1, 0, 0));
    TopoDS_Wire section;
    if (in.value("section", "circle") == "circle") {
      section = BRepBuilderAPI_MakeWire(BRepBuilderAPI_MakeEdge(gp_Circ(ax, size / 2)).Edge()).Wire();
    } else {
      const gp_Vec u(ax.XDirection()), v(ax.YDirection());
      const gp_Pnt c = ax.Location();
      const gp_Pnt p[4] = {c.Translated(u * (-size / 2) + v * (-size / 2)), c.Translated(u * (size / 2) + v * (-size / 2)), c.Translated(u * (size / 2) + v * (size / 2)), c.Translated(u * (-size / 2) + v * (size / 2))};
      BRepBuilderAPI_MakeWire mw;
      for (int i = 0; i < 4; ++i) mw.Add(BRepBuilderAPI_MakeEdge(p[i], p[(i + 1) % 4]).Edge());
      section = mw.Wire();
    }
    BRepOffsetAPI_MakePipeShell mk(spine);
    mk.SetMode(gp_Dir(0, 0, 1));  // keep the section upright about the coil axis: no twisting along the helix
    mk.Add(section);
    mk.Build();
    if (!mk.IsDone() || !mk.MakeSolid()) throw Error("the coil could not be built (section too large for the pitch?)");
    apply_operation(ctx, in, moved(outward(mk.Shape()), place), out);
    return out;
  }
  if (kind == "gear") {
    const Frame frame = ctx.plane(in.value("plane", json{{"base", "xy"}}));
    const gp_Trsf place = placement(frame, in.contains("x") ? ctx.length(in, "x") : 0.0, in.contains("y") ? ctx.length(in, "y") : 0.0);
    const std::string type = in.value("type", "spur");
    const int z = ctx.count(in, "teeth");
    const double m = ctx.length(in, "module"), alpha = in.contains("pressure_angle") ? ctx.angle(in, "pressure_angle") : 20 * M_PI / 180;
    const double width = ctx.length(in, "width");
    auto opt = [&](const char* k) { return in.contains(k) ? ctx.length(in, k) : 0.0; };
    const double phase = in.contains("phase") ? ctx.angle(in, "phase") : 0.0;
    const TopoDS_Shape s = make_gear(type, z, m, alpha, width, opt("bore"), opt("rim"), opt("backlash"), phase, in.contains("height") ? ctx.length(in, "height") : 5.0);
    out.extra["gear"] = {{"pitch_diameter", m * z}, {"tip_diameter", type == "internal" ? m * z - 2 * m : m * z + 2 * m},
                         {"root_diameter", type == "internal" ? m * z + 2.5 * m : m * z - 2.5 * m}, {"base_diameter", m * z * std::cos(alpha)},
                         {"circular_pitch", M_PI * m}};
    apply_operation(ctx, in, moved(s, place), out);
    return out;
  }
  if (kind == "thicken") {
    const double t = ctx.length(in, "thickness") * (in.value("flip", false) ? -1.0 : 1.0);
    if (std::fabs(t) < 1e-9) throw Error("the thickness is zero");
    std::vector<TopoDS_Shape> skins;
    for (const auto& [node, faces] : by_body(ctx, in.value("faces", json()), TopAbs_FACE, "faces")) {
      ctx.check_cancel();
      TopoDS_Compound comp;
      BRep_Builder bb;
      bb.MakeCompound(comp);
      for (const auto& f : faces) bb.Add(comp, BRepBuilderAPI_Copy(f).Shape());
      BRepOffset_MakeOffset off;
      off.Initialize(comp, t, 1e-5, BRepOffset_Skin, Standard_False, Standard_False, GeomAbs_Intersection, Standard_True /* thickening */);
      off.MakeOffsetShape();
      if (!off.IsDone()) throw Error("these faces cannot be thickened by that much");
      for (const auto& s : solids_of(off.Shape())) skins.push_back(outward(s));
    }
    if (skins.empty()) throw Error("these faces cannot be thickened by that much");
    apply_operation(ctx, in, compound_of(skins), out);
    return out;
  }
  if (kind == "mesh_solid") {
    // The mesh's own triangles, not node_shape (which refuses meshes: they cannot be modelled on, only rebuilt).
    const double tolerance = ctx.length(in, "tolerance");
    const double angle = ctx.angle(in, "angle") * 180 / M_PI;
    std::vector<TopoDS_Shape> solids;
    const json refs = in.value("bodies", json());
    if (!refs.is_array() || refs.empty()) throw Error("pick at least one mesh body");
    for (const auto& r : refs) {
      ctx.check_cancel();
      const std::string id = Ref::from_json(r).body;
      const Node* n = ctx.scene.node(id);
      if (!n || n->kind != Node::Kind::Body) throw Error("a referenced body no longer exists");
      TopoDS_Shape shape = ctx.key_shape(n->body_key);
      if (n->representation != "mesh" && !is_mesh_shape(shape)) throw Error("Mesh to solid takes mesh bodies; " + n->name + " is already a solid");
      const gp_Trsf t = ctx.node_trsf(id);
      if (t.Form() != gp_Identity) shape = shape.Moved(TopLoc_Location(t));
      const MeshBrep rebuilt = mesh_to_brep(mesh_of_shape(shape), {tolerance, angle}, [&] { return ctx.cancel && ctx.cancel(); });
      solids.push_back(rebuilt.shape);
    }
    apply_operation(ctx, in, compound_of(solids), out);
    return out;
  }
  if (kind == "hole") {
    const Points pts = resolve_points(ctx, in.value("points", json()));
    if (pts.at.empty()) throw Error("pick at least one point");
    // The drilling direction: the direction input; else a sketch point's sketch (into the material behind it); else, at a
    // vertex or a point in space, into the material of the nearest face (mcp-eval 2026-10-06: the schema offered points in
    // space, the feature refused them).
    std::optional<gp_Dir> given;
    if (const json& d = in.value("direction", json()); d.is_object() && !d.empty()) given = ctx.axis(d).Direction();
    std::vector<std::string> drilled = body_ids(ctx, in.value("targets", json::array()));
    std::vector<TopoDS_Shape> tools;
    const double reach = scene_reach(ctx, TopoDS_Shape());
    for (size_t i = 0; i < pts.at.size(); ++i) {
      const gp_Pnt& p = pts.at[i];
      gp_Dir into;
      if (given) into = *given;
      else if (pts.normals[i]) into = pts.normals[i]->Reversed();
      else {
        const auto found = inward_normal(ctx, drilled.empty() ? automatic_bodies(ctx, Bnd_Box()) : drilled, p);
        if (!found)
          throw Error("a hole at a point in space or a vertex drills into the nearest body's face, and there is no body to drill near (" + mm_text(p.X()) + ", " + mm_text(p.Y()) + ", " +
                      mm_text(p.Z()) + "): give direction (an axis such as {\"direction\": [0, 0, -1]}) or targets");
        into = *found;
      }
      if (in.value("flip", false)) into.Reverse();
      tools.push_back(make_hole_tool(ctx, in, p, into, reach));
    }
    json cut = in;
    cut["operation"] = "cut";
    apply_operation(ctx, cut, compound_of(tools), out);
    return out;
  }

  // ---- modify
  if (kind == "fillet" || kind == "chamfer") {
    const bool isFillet = kind == "fillet";
    const double r = ctx.length(in, isFillet ? "radius" : "distance");
    if (r <= 0) throw Error(isFillet ? "the radius must be positive" : "the distance must be positive");
    Blend how;
    how.fillet = isFillet;
    how.r = how.r2 = r;
    if (!isFillet && in.value("type", "equal") == "two") {
      how.two = true;
      how.r2 = ctx.length(in, "distance2");
      if (how.r2 <= 0) throw Error("the distance must be positive");
    }
    // The edges per body, in pick order, each with the reference it is now ("<body>/edge/N") for the errors. A picked face
    // stands for its sharp edges (index -1 until an error names it): not a seam, an edge with no second face, or one where
    // the faces meet tangentially (the kernel cannot blend it); an edge picked twice, or on two picked faces, counts once.
    std::vector<std::pair<std::string, std::vector<std::pair<TopoDS_Shape, int>>>> groups;
    for (const ResolvedRef& ref : ctx.resolve_all(in.value("edges", json()))) {
      const TopAbs_ShapeEnum type = ref.sub.ShapeType();
      if (type != TopAbs_EDGE && type != TopAbs_FACE) throw Error("pick edges or faces");
      auto it = std::find_if(groups.begin(), groups.end(), [&](const auto& g) { return g.first == ref.node; });
      if (it == groups.end()) it = groups.insert(groups.end(), {ref.node, {}});
      auto add = [&](const TopoDS_Shape& e, int index) {
        // By the edge itself: the references and the faces' edges carry their placed body's location as separate objects.
        if (std::none_of(it->second.begin(), it->second.end(), [&](const auto& p) { return p.first.TShape() == e.TShape(); })) it->second.push_back({e, index});
      };
      if (type == TopAbs_EDGE) {
        add(ref.sub, ref.index);
        continue;
      }
      const TopoDS_Shape body = ctx.node_shape(ref.node);
      const auto sharp = sharp_edges_of(body, TopoDS::Face(same_in(body, ref.sub)));
      if (sharp.empty()) throw Error("face " + std::to_string(ref.index) + " of body " + ref.node + " has no sharp edge to " + (isFillet ? "fillet" : "chamfer") +
                                     " (its edges meet the faces next to it tangentially)");
      for (const auto& e : sharp) add(e, -1);
    }
    if (groups.empty()) throw Error("pick edges or faces");
    const std::string size = isFillet ? "R" + mm_text(r) : mm_text(r) + " mm" + (how.two ? " x " + mm_text(how.r2) + " mm" : std::string());
    for (const auto& [node, picked] : groups) {
      ctx.check_cancel();
      const TopoDS_Shape body = ctx.node_shape(node);
      std::vector<TopoDS_Edge> edges;
      for (const auto& p : picked) edges.push_back(TopoDS::Edge(same_in(body, p.first)));
      auto name_of = [&](size_t i) { return std::to_string(picked[i].second >= 0 ? picked[i].second : subshape_index(body, edges[i])); };
      std::vector<TopoDS_Edge> faulty;  // the picked edges' contours the kernel could not blend together
      std::optional<TopoDS_Shape> result = blend_edges(body, edges, how, 1, nullptr, &faulty);
      // Together the blends can run into each other where one alone fits: one edge at a time on the last result.
      if (!result && edges.size() > 1) {
        result = blend_one_by_one(ctx, body, edges, how);
        if (result) out.extra["note"] = std::string(isFillet ? "filleted" : "chamfered") + " one edge at a time: the edges together did not blend";
      }
      if (!result) {
        // Say where and what would: the edges that do not take this size alone, and the largest size all of them take.
        std::vector<std::string> misfits;
        if (edges.size() <= 16)
          for (size_t i = 0; i < edges.size(); ++i) {
            ctx.check_cancel();
            if (edges.size() == 1 || !blend_edges(body, {edges[i]}, how)) misfits.push_back(name_of(i));
          }
        else {  // too many to try one by one: the picked edges on the contours the kernel said it could not blend
          TopTools_IndexedMapOfShape bad;
          for (const auto& e : faulty) bad.Add(e);
          for (size_t i = 0; i < edges.size(); ++i)
            if (bad.Contains(edges[i])) misfits.push_back(name_of(i));
        }
        double fits = 0, misses = 1;  // a fraction of the size asked for
        for (int step = 0; step < 6; ++step) {
          ctx.check_cancel();
          const double mid = (fits + misses) / 2;
          (blend_edges(body, edges, how, mid) ? fits : misses) = mid;
        }
        // What the kernel takes is not always monotonic in the size: say a size that was tried and works.
        double largest = std::floor(r * fits * 10) / 10;
        if (largest > 0 && largest < r * fits && !blend_edges(body, edges, how, largest / r)) largest = std::floor(r * fits * 100) / 100;
        const std::string verb = isFillet ? "fillet" : "chamfer";
        std::string where;
        if (misfits.empty() && edges.size() > 16)
          where = "the " + std::to_string(edges.size()) + " edges do not take it together or one after another";
        else if (misfits.empty())
          where = "each of the " + std::to_string(edges.size()) + " edges takes it alone, but not together or one after another";
        else {
          where = std::string("it does not fit at edge") + (misfits.size() == 1 ? " " : "s ");
          for (size_t i = 0; i < misfits.size() && i < 12; ++i) where += (i ? ", " : "") + misfits[i];
          if (misfits.size() > 12) where += " and " + std::to_string(misfits.size() - 12) + " more";
          where += " of body " + node + " (references " + node + "/edge/<N>; the blend would run past the faces next to " + std::string(misfits.size() == 1 ? "it" : "them") + ")";
        }
        std::string hint;
        if (largest > 0)
          hint = "try up to " + (isFillet ? "R" + mm_text(largest) : mm_text(largest) + " mm") +
                 (misfits.empty() ? ", or " + verb + " these edges in separate features"
                  : misfits.size() < edges.size() ? ", or " + verb + " the other edges with " + size + " and these separately with a smaller size" : "");
        else
          hint = std::string("no smaller ") + (isFillet ? "radius" : "distance") + " tried works either: check the edges (an edge between faces that meet tangentially cannot be blended), or " + (isFillet ? "fillet" : "chamfer") + " them in separate features";
        throw Error(feature_title(kind, ctx.name) + ": " + size + " is too large for these edges - " + where + "; " + hint);
      }
      const auto pieces = solids_of(*result);
      if (pieces.empty()) throw Error("the result is not a solid");
      out.bodies.push_back({node, healed(pieces.size() == 1 ? pieces.front() : *result)});
    }
    return out;
  }
  if (kind == "shell") {
    const double t = ctx.length(in, "thickness");
    if (t <= 0) throw Error("the thickness must be positive");
    const double offset = in.value("direction", "inside") == "inside" ? -t : t;
    auto shell = [&](const std::string& node, const std::vector<TopoDS_Shape>& open) {
      ctx.check_cancel();
      const TopoDS_Shape body = ctx.node_shape(node);
      TopTools_ListOfShape remove;
      for (const auto& f : open) remove.Append(same_in(body, f));
      TopoDS_Shape result;
      if (remove.IsEmpty()) {
        // No opening: a closed cavity. The thick-solid builder wants a face to remove, so offset and subtract.
        BRepOffsetAPI_MakeOffsetShape off;
        off.PerformByJoin(body, -std::fabs(t), 1e-4);
        if (!off.IsDone()) throw Error("the body cannot be hollowed by that thickness");
        TopoDS_Shape inner = off.Shape();
        if (inner.ShapeType() != TopAbs_SOLID) {
          BRepBuilderAPI_MakeSolid ms;
          for (TopExp_Explorer ex(inner, TopAbs_SHELL); ex.More(); ex.Next()) ms.Add(TopoDS::Shell(ex.Current()));
          inner = ms.Solid();
        }
        if (offset > 0) throw Error("an outside shell needs a face to remove");
        result = boolean(BoolOp::Cut, body, outward(inner));
      } else {
        // The kernel's join intersects each offset face with its neighbours only. A face that comes within the thickness of
        // one it does not touch (a pocket's wall near a rim fillet: the wall's offset grows into the fillet's) leaves it
        // unable to close the inner skin, so it fails. Asked to intersect every offset face with every other, it closes it:
        // slower, so only after the plain join failed, and kept only as a valid solid.
        BRepOffsetAPI_MakeThickSolid mk;
        mk.MakeThickSolidByJoin(body, remove, offset, 1e-4);
        if (mk.IsDone()) {
          result = mk.Shape();
        } else {
          BRepOffsetAPI_MakeThickSolid all;
          try {
            all.MakeThickSolidByJoin(body, remove, offset, 1e-4, BRepOffset_Skin, Standard_True);
          } catch (const Standard_Failure&) {
          }
          if (!all.IsDone() || !BRepCheck_Analyzer(all.Shape()).IsValid())
            throw Error("the body cannot be shelled by that thickness: the kernel could not join the offset faces" + close_faces(body, std::fabs(t)) +
                        "; try a smaller thickness, or shell before the cut that brings those faces together");
          result = all.Shape();
        }
      }
      const auto pieces = solids_of(result);
      if (pieces.empty()) throw Error("the shell is not a solid");
      // The kernel returns the body unchanged, and says it is done, when a removed face blends smoothly into a kept
      // one (the flat faces either side of a fillet, or the fillet itself): say so rather than record a shell that is not.
      if (std::fabs(volume_of(pieces.front()) - volume_of(body)) <= 1e-9 * std::max(1.0, volume_of(body)))
        throw Error("the modelling kernel could not shell the body with these faces open (a face that blends smoothly into a fillet cannot be removed); open other faces, or shell before filleting");
      out.bodies.push_back({node, healed(pieces.front())});
    };
    bool any = false;
    if (in.contains("faces") && !in["faces"].empty())
      for (const auto& [node, faces] : by_body(ctx, in["faces"], TopAbs_FACE, "faces")) { shell(node, faces); any = true; }
    for (const auto& node : body_ids(ctx, in.value("bodies", json::array()))) { shell(node, {}); any = true; }
    if (!any) throw Error("pick faces to remove, or a body to hollow");
    return out;
  }
  if (kind == "draft") {
    const double a = ctx.angle(in, "angle");
    const Frame neutral = ctx.plane(in.value("plane", json()));
    const gp_Dir pull(vec(neutral.normal()));
    for (const auto& [node, faces] : by_body(ctx, in.value("faces", json()), TopAbs_FACE, "faces")) {
      const TopoDS_Shape body = ctx.node_shape(node);
      BRepOffsetAPI_DraftAngle draft(body);
      for (const auto& f : faces) {
        draft.Add(TopoDS::Face(same_in(body, f)), pull, a, frame_plane(neutral));
        if (!draft.AddDone()) throw Error("a picked face cannot be drafted about that plane");
      }
      draft.Build();
      if (!draft.IsDone()) throw Error("that draft angle cannot be applied");
      out.bodies.push_back({node, healed(draft.Shape())});
    }
    return out;
  }
  if (kind == "offset_face") {
    const double d = ctx.length(in, "distance");
    if (std::fabs(d) < 1e-9) throw Error("the distance is zero");
    for (const auto& [node, faces] : by_body(ctx, in.value("faces", json()), TopAbs_FACE, "faces")) {
      TopoDS_Shape body = ctx.node_shape(node);
      for (const auto& f : faces) {
        BRepAdaptor_Surface surf(TopoDS::Face(f));
        if (surf.GetType() != GeomAbs_Plane) throw Error("press pull works on planar faces (use Shell, Fillet or Draft for the others)");
        gp_Dir n = surf.Plane().Axis().Direction();
        if (!surf.Plane().Position().Direct()) n.Reverse();
        if (f.Orientation() == TopAbs_REVERSED) n.Reverse();
        const TopoDS_Shape prism = BRepPrimAPI_MakePrism(BRepBuilderAPI_Copy(f).Shape(), gp_Vec(n) * d, Standard_True).Shape();
        body = boolean(d > 0 ? BoolOp::Fuse : BoolOp::Cut, body, outward(prism));
      }
      const auto pieces = solids_of(body);
      if (pieces.empty()) throw Error("nothing is left of the body");
      out.bodies.push_back({node, healed(pieces.size() == 1 ? pieces.front() : body)});
    }
    return out;
  }
  if (kind == "remove_faces") {  // the faces go, their neighbours are extended until they close the gap
    for (const auto& [node, faces] : by_body(ctx, in.value("faces", json()), TopAbs_FACE, "faces")) {
      ctx.check_cancel();
      const TopoDS_Shape body = ctx.node_shape(node);
      BRepAlgoAPI_Defeaturing df;
      df.SetShape(body);
      for (const auto& f : faces) df.AddFaceToRemove(same_in(body, f));
      df.SetRunParallel(Standard_True);
      df.SetToFillHistory(Standard_False);
      df.Build();
      // The kernel keeps a feature it cannot remove and only warns: that is a failure here.
      if (!df.IsDone() || df.HasErrors() || df.HasWarning(STANDARD_TYPE(BOPAlgo_AlertUnableToRemoveTheFeature)))
        throw Error("these faces cannot be removed: the faces around them do not meet when extended (a round on a convex corner, or neighbours tangent to each other); pick the whole detail, or fewer faces");
      const auto pieces = solids_of(df.Shape());
      if (pieces.empty()) throw Error("removing these faces leaves no solid");
      if (std::fabs(volume_of(df.Shape()) - volume_of(body)) <= 1e-9 * std::max(1.0, std::fabs(volume_of(body))) && subshape_count(df.Shape(), Ref::Kind::Face) == subshape_count(body, Ref::Kind::Face))
        throw Error("removing these faces changes nothing");
      out.bodies.push_back({node, healed(pieces.size() == 1 ? pieces.front() : bundle(pieces))});
    }
    return out;
  }
  // ---- combine
  if (kind == "combine") {
    const std::vector<std::string> targets = body_ids(ctx, in.value("target", json()));
    std::vector<std::string> tools = body_ids(ctx, in.value("tools", json()));
    if (targets.empty()) throw Error("pick a target body");
    const bool pickedTools = !tools.empty();
    for (const auto& target : targets) tools.erase(std::remove(tools.begin(), tools.end(), target), tools.end());
    if (tools.empty()) throw Error(pickedTools ? "the tool bodies are the target bodies: pick other bodies as tools" : "pick at least one tool body");
    const std::string op = in.value("operation", "join");
    // Several targets (gap log #14): a cut or an intersection works on each; a join makes the first of them one body
    // with the others and the tools.
    const bool join = op == "join";
    std::vector<std::string> taking = tools;
    if (join) taking.insert(taking.begin(), targets.begin() + 1, targets.end());
    for (const auto& target : join ? std::vector<std::string>{targets.front()} : targets) {
      TopoDS_Shape acc = ctx.node_shape(target);
      for (const auto& t : taking) {
        ctx.check_cancel();
        acc = boolean(join ? BoolOp::Fuse : op == "cut" ? BoolOp::Cut : BoolOp::Common, acc, ctx.node_shape(t));
      }
      const auto pieces = solids_of(acc);
      if (pieces.empty()) {
        if (op == "intersect") throw Error("the bodies do not intersect");
        out.removed.push_back(target);
      } else {
        // Joined tools that do not touch the target, or a cut that parts it: the pieces stay one body.
        std::vector<TopoDS_Shape> healedPieces;
        for (const auto& piece : pieces) healedPieces.push_back(healed(piece));
        out.bodies.push_back({target, bundle(healedPieces)});
      }
    }
    if (join)
      for (size_t i = 1; i < targets.size(); ++i) out.removed.push_back(targets[i]);
    if (!in.value("keep_tools", false))
      for (const auto& t : tools) out.removed.push_back(t);
    return out;
  }
  if (kind == "split") {
    const Frame frame = ctx.plane(in.value("plane", json()));
    const std::string keep = in.value("keep", "both");
    if (keep != "both" && keep != "above" && keep != "below") throw Error("split: keep must be both, above or below");
    std::vector<std::string> ids;
    const auto bodies = world_bodies(ctx, in.value("bodies", json()), &ids);
    bool any = false;
    for (size_t i = 0; i < ids.size(); ++i) {
      ctx.check_cancel();
      Bnd_Box box = box_of(bodies[i]);
      box.Add(pnt(frame.origin));
      BRepAlgoAPI_Splitter split;
      TopTools_ListOfShape args, tools;
      args.Append(bodies[i]);
      tools.Append(big_plane_face(frame, std::sqrt(box.SquareExtent()) * 2 + 10));
      split.SetArguments(args);
      split.SetTools(tools);
      split.SetFuzzyValue(1e-6);
      split.SetNonDestructive(Standard_True);
      split.Build();
      if (!split.IsDone() || split.HasErrors()) throw Error("the split failed");
      const auto pieces = solids_of(split.Shape());
      if (pieces.size() < 2) continue;
      // Keep one side: the pieces whose middle lies on it (along the plane's normal), as one body.
      if (keep != "both") {
        const gp_Vec normal = vec(frame.normal());
        std::vector<TopoDS_Shape> side;
        for (const auto& p : pieces) {
          GProp_GProps g;
          BRepGProp::VolumeProperties(p, g);
          if ((gp_Vec(pnt(frame.origin), g.CentreOfMass()).Dot(normal) >= 0) == (keep == "above")) side.push_back(p);
        }
        if (side.empty()) continue;
        any = true;
        out.bodies.push_back({ids[i], bundle(side)});
        continue;
      }
      any = true;
      out.bodies.push_back({ids[i], pieces.front()});
      for (size_t k = 1; k < pieces.size(); ++k) out.bodies.push_back({"", pieces[k], ids[i]});
    }
    if (!any) throw Error("the plane does not cut through the picked bodies");
    return out;
  }

  // ---- copies
  if (kind == "mirror" || kind == "pattern_rect" || kind == "pattern_circ" || kind == "pattern_points") {
    std::vector<std::string> ids;
    const auto bodies = world_bodies(ctx, in.value("bodies", json()), &ids, true);
    std::vector<gp_Trsf> places;
    if (kind == "mirror") {
      const Frame frame = ctx.plane(in.value("plane", json()));
      gp_Trsf t;
      t.SetMirror(gp_Ax2(pnt(frame.origin), gp_Dir(vec(frame.normal()))));
      places.push_back(t);
    } else if (kind == "pattern_rect") {
      const gp_Dir d1 = ctx.axis(in.value("axis", json())).Direction();
      const int n1 = ctx.count(in, "count");
      const double s1 = ctx.length(in, "spacing");
      const bool second = in.value("second", false);
      const gp_Dir d2 = second ? ctx.axis(in.value("axis2", json())).Direction() : d1;
      const int n2 = second ? ctx.count(in, "count2") : 1;
      const double s2 = second ? ctx.length(in, "spacing2") : 0;
      if (n1 < 1 || n2 < 1 || n1 * n2 < 2) throw Error("a pattern needs at least two instances");
      if (n1 * n2 > 2000) throw Error("that is more than 2000 instances");
      for (int i = 0; i < n1; ++i)
        for (int k = 0; k < n2; ++k) {
          if (i == 0 && k == 0) continue;
          gp_Trsf t;
          t.SetTranslation(gp_Vec(d1) * (s1 * i) + gp_Vec(d2) * (s2 * k));
          places.push_back(t);
        }
    } else if (kind == "pattern_points") {
      // Each copy moves the bodies from where they stand (the first point, or the origin) to one of the other points.
      const Points pts = resolve_points(ctx, in.value("points", json()));
      if (pts.at.empty()) throw Error("pick the points to copy to");
      const bool origin = in.value("from", "first_point") == "origin";
      const gp_Pnt base = origin ? gp_Pnt(0, 0, 0) : pts.at.front();
      for (size_t i = origin ? 0 : 1; i < pts.at.size(); ++i) {
        const gp_Vec v(base, pts.at[i]);
        if (v.Magnitude() < 1e-9) continue;
        gp_Trsf t;
        t.SetTranslation(v);
        places.push_back(t);
      }
      if (places.empty()) throw Error(origin ? "the points are all at the origin, where the bodies stand" : "a point pattern needs a point besides the first, where the bodies stand");
      if (places.size() > 2000) throw Error("that is more than 2000 instances");
    } else {
      const gp_Ax1 axis = ctx.axis(in.value("axis", json()));
      const int n = ctx.count(in, "count");
      const double total = ctx.angle(in, "angle");
      if (n < 2) throw Error("a pattern needs at least two instances");
      if (n > 2000) throw Error("that is more than 2000 instances");
      const bool full = std::fabs(std::fabs(total) - 2 * M_PI) < 1e-9;
      const double step = full ? total / n : total / (n - 1);
      for (int i = 1; i < n; ++i) {
        gp_Trsf t;
        t.SetRotation(axis, step * i);
        places.push_back(t);
      }
    }
    // Mirrored solids come out inside out: turn each one outward, keeping a body of several solids as one. A mesh's
    // triangles are mapped (and turned round when mirrored: meshops::transform).
    auto copy = [](const TopoDS_Shape& body, const gp_Trsf& t) {
      if (is_mesh_shape(body)) return meshops::transformed(body, gp_GTrsf(t));
      std::vector<TopoDS_Shape> solids;
      for (const auto& s : solids_of(moved(body, t))) solids.push_back(outward(s));
      return bundle(solids);
    };
    if (in.value("operation", "new") == "new") {
      // One new body per copy of each picked body, named, placed and coloured after it (TODO 10 C2).
      for (const auto& t : places)
        for (size_t i = 0; i < bodies.size(); ++i) {
          ctx.check_cancel();
          out.bodies.push_back({"", copy(bodies[i], t), ids[i]});
        }
      return out;
    }
    for (const auto& b : bodies)
      if (is_mesh_shape(b)) throw Error("Copies of a mesh are new bodies: set Operation to New body, then Combine them");
    std::vector<TopoDS_Shape> copies;
    for (const auto& t : places)
      for (const auto& b : bodies) {
        ctx.check_cancel();
        copies.push_back(copy(b, t));
      }
    apply_operation(ctx, in, compound_of(copies), out);
    return out;
  }
  if (kind == "align") {
    const gp_Trsf t = align_motion(ctx, in, true, &out.extra);
    for (const auto& id : placed_nodes(ctx, in.value("bodies", json()))) out.placed.push_back({id, t});
    if (out.placed.empty()) throw Error("pick the bodies or components to align");
    return out;
  }
  if (kind == "move" && !in.value("copy", false)) {
    // Moved as they are, by their nodes' placement (out.placed): bodies keep their geometry, components their bodies, and a
    // linked file's part moves the whole file as one. Nothing is rebuilt, so a big selection previews and commits at once.
    const std::vector<std::string> nodes = placed_nodes(ctx, in.value("bodies", json()));
    if (nodes.empty()) throw Error("pick at least one body");
    gp_Trsf t;
    t.SetTranslation(gp_Vec(ctx.length(in, "dx"), ctx.length(in, "dy"), ctx.length(in, "dz")));
    if (in.value("rotate", false)) {
      gp_Trsf r;
      r.SetRotation(ctx.axis(in.value("axis", json())), ctx.angle(in, "angle"));
      t = t * r;
    }
    if (t.Form() == gp_Identity) throw Error("the move does nothing");
    for (const auto& id : nodes) out.placed.push_back({id, t});
    return out;
  }
  if (kind == "move") {
    // Copies: new bodies after the picked ones (a linked file cannot be copied: its parts would be stored here).
    const bool copying = in.value("copy", false);
    std::vector<std::string> ids, tops;
    std::set<std::string> files;  // import ops whose tops are taken
    const std::vector<std::string> picked = body_ids(ctx, in.value("bodies", json()));
    if (picked.empty()) throw Error("pick at least one body");
    for (const auto& id : picked) {
      const Node* n = ctx.scene.node(id);
      if (!n || !n->linked) {
        ids.push_back(id);
        continue;
      }
      if (copying)
        throw Error("A linked file cannot be copied: a copy would store its parts in the document. Link the file again for another copy, or embed it first.");
      if (files.insert(n->source_op).second)
        for (const auto& top : linked_tops(ctx.scene, id)) tops.push_back(top);
    }
    std::vector<TopoDS_Shape> bodies;
    for (const auto& id : ids) bodies.push_back(ctx.any_shape(id));  // meshes are copied too
    gp_Trsf t;
    t.SetTranslation(gp_Vec(ctx.length(in, "dx"), ctx.length(in, "dy"), ctx.length(in, "dz")));
    if (in.value("rotate", false)) {
      gp_Trsf r;
      r.SetRotation(ctx.axis(in.value("axis", json())), ctx.angle(in, "angle"));
      t = t * r;
    }
    if (t.Form() == gp_Identity) throw Error("the move does nothing");
    for (size_t i = 0; i < ids.size(); ++i)
      out.bodies.push_back({copying ? std::string() : ids[i], is_mesh_shape(bodies[i]) ? meshops::transformed(bodies[i], gp_GTrsf(t)) : moved(bodies[i], t),
                            copying ? ids[i] : std::string()});
    for (const auto& top : tops) out.placed.push_back({top, t});
    return out;
  }
  if (kind == "remove") {
    out.removed = body_ids(ctx, in.value("bodies", json()));
    if (in.value("bodies", json()).is_array())  // a component goes whole: its node after its bodies, an empty one too
      for (const auto& r : in["bodies"])
        if (const Node* n = ctx.scene.node(Ref::from_json(r).body); n && n->kind == Node::Kind::Component && std::find(out.removed.begin(), out.removed.end(), n->id) == out.removed.end())
          out.removed.push_back(n->id);
    if (out.removed.empty()) throw Error("pick at least one body");
    return out;
  }

  // ---- construction
  if (kind == "plane") {
    const std::string mode = in.value("mode", "offset");
    Frame f;
    if (mode == "three_points") {
      const Points p = resolve_points(ctx, in.value("points", json()));
      if (p.at.size() < 3) throw Error("pick three points or more");
      const gp_Vec a(p.at[0], p.at[1]), b(p.at[0], p.at[2]);
      if (p.at.size() == 3) {
        if (a.Crossed(b).Magnitude() < 1e-9) throw Error("the three points are on one line");
        f = frame_from_ax3(gp_Ax3(p.at[0], gp_Dir(a.Crossed(b)), gp_Dir(a)));
      } else {  // more: the best fit (robust: a stray point is left out), facing as the first three turn
        const scanfit::Plane fit = scanfit::fit_plane(p.at);
        const gp_Vec x = a.Magnitude() > 1e-9 ? a : gp_Vec(fit.x);
        f = plane_through(fit.origin, gp_Vec(fit.normal), &x);
        out.extra["fit"] = fit.q.to_json();
      }
    } else if (mode == "point_normal") {  // through a point, square to an edge, an axis or a face (TODO 10 B5)
      const Points p = resolve_points(ctx, in.value("point", json()));
      if (p.at.size() != 1) throw Error("pick the point the plane goes through");
      f = plane_through(p.at[0], gp_Vec(ctx.axis(in.value("normal", json())).Direction()));
    } else {
      f = ctx.plane(in.value("plane", json()));
      if (mode == "offset") {
        const double d = ctx.length(in, "distance");
        const Vec3 n = f.normal();
        f.origin = {f.origin[0] + n[0] * d, f.origin[1] + n[1] * d, f.origin[2] + n[2] * d};
      } else if (mode == "angle") {
        gp_Trsf t;
        t.SetRotation(ctx.axis(in.value("axis", json())), ctx.angle(in, "angle"));
        f = frame_from_ax3(frame_ax3(f).Transformed(t));
      } else if (mode == "midplane") {
        const Frame g = ctx.plane(in.value("plane2", json()));
        const gp_Vec n1(vec(f.normal())), n2(vec(g.normal()));
        if (n1.Crossed(n2).Magnitude() > 1e-6) throw Error("the two planes must be parallel");
        // Half way along the normal; the first plane's origin keeps its place in the plane.
        const double d = gp_Vec(pnt(f.origin), pnt(g.origin)).Dot(n1);
        f.origin = {f.origin[0] + n1.X() * d / 2, f.origin[1] + n1.Y() * d / 2, f.origin[2] + n1.Z() * d / 2};
      }
    }
    out.extra["plane"] = f.to_json();
    return out;
  }
  if (kind == "interference") {
    // The picked bodies (components stand for theirs), or every solid body so far on the timeline.
    std::vector<std::string> bodies;
    if (in.contains("bodies") && in["bodies"].is_array() && !in["bodies"].empty()) {
      bodies = body_ids(ctx, in["bodies"]);
    } else {
      for (const auto& id : ctx.scene.all_bodies())
        if (const Node* n = ctx.scene.node(id); n && n->representation == "solid" && (!n->body_missing || ctx.fresh.count(n->body_key))) bodies.push_back(id);
    }
    const double clearance = in.contains("clearance") ? ctx.length(in, "clearance") : 0.0;
    json report = interference_of(ctx.scene, bodies, {{"clearance_mm", clearance}, {"limit", 200}}, [&](const std::string& id) { return ctx.node_shape(id); },
                                  [&](const std::string& id) { return box_of(ctx.node_shape(id)); }, [&] { return ctx.cancel && ctx.cancel(); });
    report.erase("offset");
    out.extra["check"] = report;
    const std::string fail = in.value("fail_on", "nothing");
    const size_t overlaps = report.value("interferences", 0), close = report.value("too_close", 0);
    if ((fail == "interference" && overlaps) || (fail == "clearance" && (overlaps || close))) {
      std::string pairs;
      for (const auto& item : report["items"]) {
        if (pairs.size() > 300) break;
        pairs += (pairs.empty() ? "" : "; ") + item.value("a_name", std::string()) + " / " + item.value("b_name", std::string()) +
                 (item["kind"] == "interference" ? " overlap " + json(item.value("volume_mm3", 0.0)).dump() + " mm3" : " " + json(item.value("distance_mm", 0.0)).dump() + " mm apart");
      }
      out.extra["error"] = std::to_string(overlaps) + " interference(s), " + std::to_string(close) + " pair(s) closer than " + json(clearance).dump() + " mm: " + pairs;
    }
    return out;
  }
  if (kind == "axis") {
    const std::string mode = in.value("mode", "edge");
    gp_Ax1 a;
    if (mode == "edge") {
      a = ctx.axis(in.value("edge", json()));
    } else if (mode == "two_points") {
      const Points p = resolve_points(ctx, in.value("points", json()));
      if (p.at.size() < 2) throw Error("pick two points or more");
      if (p.at.size() == 2) {
        if (p.at[0].Distance(p.at[1]) < 1e-9) throw Error("pick two different points");
        a = gp_Ax1(p.at[0], gp_Dir(gp_Vec(p.at[0], p.at[1])));
      } else {  // more: the line that fits them best
        const scanfit::Line fit = scanfit::fit_line(p.at);
        a = gp_Ax1(fit.origin, fit.dir);
        out.extra["fit"] = fit.q.to_json();
      }
    } else if (mode == "two_planes") {  // where two planes meet (fitted ones on a scan: its edge, which the scan blurs)
      auto as_fit = [&](const char* key) {
        const Frame f = ctx.plane(in.value(key, json()));
        scanfit::Plane p;
        p.origin = pnt(f.origin);
        p.normal = gp_Dir(vec(f.normal()));
        p.x = gp_Dir(vec(f.x));
        return p;
      };
      const scanfit::Line l = scanfit::plane_intersection(as_fit("plane"), as_fit("plane2"));
      a = gp_Ax1(l.origin, l.dir);
    } else {
      const Frame f = ctx.plane(in.value("plane", json()));
      const Points p = resolve_points(ctx, in.value("point", json()));
      if (p.at.size() != 1) throw Error("pick the point the axis goes through");
      a = gp_Ax1(p.at[0], gp_Dir(vec(f.normal())));
    }
    out.extra["axis"] = {{"origin", {a.Location().X(), a.Location().Y(), a.Location().Z()}}, {"dir", {a.Direction().X(), a.Direction().Y(), a.Direction().Z()}}};
    return out;
  }
  throw Error("feature kind \"" + kind + "\" is not implemented");
}

// ---------------------------------------------------------------- drag handles (TODO 11 P2)
namespace {

// The normal of `face` pointing out of its body, where `edge` runs along it at curve parameter t.
std::optional<gp_Vec> normal_along(const TopoDS_Face& face, const TopoDS_Edge& edge, double t) {
  double f = 0, l = 0;
  const Handle(Geom2d_Curve) pcurve = BRep_Tool::CurveOnSurface(edge, face, f, l);
  if (pcurve.IsNull()) return std::nullopt;
  const gp_Pnt2d uv = pcurve->Value(t);
  BRepAdaptor_Surface surface(face);
  gp_Pnt p;
  gp_Vec du, dv;
  surface.D1(uv.X(), uv.Y(), p, du, dv);
  gp_Vec n = du.Crossed(dv);
  if (n.Magnitude() < 1e-12) return std::nullopt;
  n.Normalize();
  if (face.Orientation() == TopAbs_REVERSED) n.Reverse();
  return n;
}

// A point inside `face` and its outward normal there: the middle of its parameter box, or when that falls in a hole or
// outside a trimmed face, the middle of its first boundary edge.
std::optional<std::pair<gp_Pnt, gp_Vec>> face_point(const TopoDS_Face& face) {
  double u0 = 0, u1 = 0, v0 = 0, v1 = 0;
  BRepTools::UVBounds(face, u0, u1, v0, v1);
  gp_Pnt2d uv((u0 + u1) / 2, (v0 + v1) / 2);
  if (BRepTopAdaptor_FClass2d(face, 1e-7).Perform(uv) == TopAbs_OUT) {
    TopExp_Explorer edges(face, TopAbs_EDGE);
    if (!edges.More()) return std::nullopt;
    double f = 0, l = 0;
    const Handle(Geom2d_Curve) pcurve = BRep_Tool::CurveOnSurface(TopoDS::Edge(edges.Current()), face, f, l);
    if (pcurve.IsNull()) return std::nullopt;
    uv = pcurve->Value((f + l) / 2);
  }
  BRepAdaptor_Surface surface(face);
  gp_Pnt p;
  gp_Vec du, dv;
  surface.D1(uv.X(), uv.Y(), p, du, dv);
  gp_Vec n = du.Crossed(dv);
  if (n.Magnitude() < 1e-12) return std::nullopt;
  n.Normalize();
  if (face.Orientation() == TopAbs_REVERSED) n.Reverse();
  return std::make_pair(p, n);
}

json handle_json(const std::string& input, const gp_Pnt& origin, const gp_Vec& axis, double value, double scale = 1) {
  const gp_Vec a = axis.Normalized();
  return {{"input", input}, {"origin", {origin.X(), origin.Y(), origin.Z()}}, {"axis", {a.X(), a.Y(), a.Z()}}, {"value", value}, {"scale", scale}};
}

}  // namespace

json feature_handles(const Document& doc, const Scene& scene, const std::string& kind, const json& in) {
  json handles = json::array();
  try {
    std::vector<ParamDef> defs;
    for (const auto& p : scene.params) defs.push_back({p.id, p.name, p.expr, p.comment});
    const ParamTable params(defs);  // as plan_ops evaluates them
    const std::map<std::string, TopoDS_Shape> fresh;
    const Ctx ctx{doc, params, scene, fresh, {}};
    auto first = [&](const char* input) {
      const auto all = ctx.resolve_all(in.value(input, json()));
      if (all.empty()) throw Error("nothing picked");
      return all.front();
    };
    if (kind == "fillet" || kind == "chamfer") {
      // On the first edge, half way along it, pointing out between its two faces: the way a bigger radius or distance eats
      // into them (the guide's arrow).
      const ResolvedRef r = first("edges");
      if (r.sub.ShapeType() != TopAbs_EDGE && r.sub.ShapeType() != TopAbs_FACE) return handles;
      const TopoDS_Shape body = ctx.node_shape(r.node);
      TopoDS_Edge edge;
      if (r.sub.ShapeType() == TopAbs_EDGE) edge = TopoDS::Edge(same_in(body, r.sub));
      else if (const auto sharp = sharp_edges_of(body, TopoDS::Face(same_in(body, r.sub))); !sharp.empty()) edge = sharp.front();  // a face: its first edge taken
      else return handles;
      TopTools_IndexedDataMapOfShapeListOfShape faces;
      TopExp::MapShapesAndAncestors(body, TopAbs_EDGE, TopAbs_FACE, faces);
      if (!faces.Contains(edge)) return handles;
      double f = 0, l = 0;
      BRep_Tool::Range(edge, f, l);
      const double t = (f + l) / 2;
      const gp_Pnt mid = BRepAdaptor_Curve(edge).Value(t);
      gp_Vec sum(0, 0, 0);
      int found = 0;
      for (TopTools_ListIteratorOfListOfShape it(faces.FindFromKey(edge)); it.More() && found < 2; it.Next())
        if (const auto n = normal_along(TopoDS::Face(it.Value()), edge, t)) sum += *n, ++found;
      if (found == 0 || sum.Magnitude() < 1e-9) return handles;
      handles.push_back(handle_json(kind == "fillet" ? "radius" : "distance", mid, sum, ctx.length(in, kind == "fillet" ? "radius" : "distance")));
    } else if (kind == "thicken" || kind == "offset_face") {
      // Off the first face along its outward normal: the skin's outer side (the inner one with Other side), the moved face.
      const ResolvedRef r = first("faces");
      if (r.sub.ShapeType() != TopAbs_FACE) return handles;
      const TopoDS_Face face = TopoDS::Face(same_in(ctx.node_shape(r.node), r.sub));
      if (kind == "thicken") {
        const auto at = face_point(face);
        if (!at) return handles;
        handles.push_back(handle_json("thickness", at->first, in.value("flip", false) ? at->second.Reversed() : at->second, ctx.length(in, "thickness")));
      } else {
        BRepAdaptor_Surface surface(face);
        if (surface.GetType() != GeomAbs_Plane) return handles;
        gp_Dir n = surface.Plane().Axis().Direction();
        if (!surface.Plane().Position().Direct()) n.Reverse();
        if (face.Orientation() == TopAbs_REVERSED) n.Reverse();
        GProp_GProps g;
        BRepGProp::SurfaceProperties(face, g);
        handles.push_back(handle_json("distance", g.CentreOfMass(), gp_Vec(n), ctx.length(in, "distance")));
      }
    } else if (kind == "move" && in.value("rotate", false)) {
      // The axis it turns about (an edge, a face or a construction axis resolved here): the app's ring goes round it.
      const gp_Ax1 a = ctx.axis(in.value("axis", json()));
      json ring = handle_json("angle", a.Location(), gp_Vec(a.Direction()), ctx.angle(in, "angle"));
      ring["ring"] = true;
      handles.push_back(ring);
    } else if (kind == "plane" && in.value("mode", "offset") == "offset") {
      // Off the plane's origin; off a face's middle when it is a face (its frame starts at a corner, for sketches).
      const json from = in.value("plane", json());
      const Frame f = ctx.plane(from);
      gp_Pnt at = pnt(f.origin);
      if (from.is_object() && from.contains("face")) {
        const ResolvedRef r = ctx.resolve(from["face"]);
        GProp_GProps g;
        BRepGProp::SurfaceProperties(r.sub, g);
        at = g.CentreOfMass();
      }
      handles.push_back(handle_json("distance", at, vec(f.normal()), ctx.length(in, "distance")));
    } else if (kind == "box" || kind == "cylinder" || kind == "cone") {
      // At the middle of the footprint, along the plane's normal: the height (negative grows the other way).
      const Frame f = ctx.plane(in.value("plane", json{{"base", "xy"}}));
      double x = in.contains("x") ? ctx.length(in, "x") : 0.0, y = in.contains("y") ? ctx.length(in, "y") : 0.0;
      if (kind == "box" && !in.value("centered", true)) x += ctx.length(in, "length") / 2, y += ctx.length(in, "width") / 2;
      handles.push_back(handle_json("height", pnt(f.to_world(x, y)), vec(f.normal()), ctx.length(in, "height")));
    }
  } catch (const Standard_Failure&) {
    return json::array();
  } catch (const std::exception&) {  // a pick that does not resolve, a value that does not evaluate: no handle
    return json::array();
  }
  return handles;
}

std::vector<json> derived_extrude_ops(const Document& doc, const Scene& scene, const json& inputs, const std::string& name, const std::string& component) {
  std::vector<ParamDef> defs;
  for (const auto& p : scene.params) defs.push_back({p.id, p.name, p.expr, p.comment});
  const ParamTable params(defs);
  const std::map<std::string, TopoDS_Shape> fresh;
  const Ctx ctx{doc, params, scene, fresh, {}};
  if (inputs.value("start", "profile") != "face" || inputs.value("start_shape", "follow_face") != "sketch_on_face") throw Error("the extrusion does not sketch on its start face");
  const Profiles prof = resolve_profiles(ctx, inputs.value("profiles", json()));
  const TopoDS_Face face = picked_start_face(ctx, inputs);
  const json picked = inputs.at("start_face").front();
  const gp_Dir normal = profiles_on_face(ctx, inputs, prof).normal;  // the plane's side, as the extrusion takes it
  const double offset = inputs.contains("face_offset") ? ctx.length(inputs, "face_offset") : 0.0;
  std::vector<json> ops;
  auto place = [&](json op) {
    op["id"] = new_uuid();
    if (!component.empty()) op["component"] = component;
    ops.push_back(op);
    return op["id"].get<std::string>();
  };
  std::string source_name = "Sketch";
  for (const auto& r : inputs.value("profiles", json::array()))
    if (r.is_object() && r.contains("sketch"))
      if (const SketchItem* s = scene.sketch(r["sketch"].get<std::string>())) {
        source_name = s->name;
        break;
      }
  // The sketch's plane, and the frame the sketch will have on it.
  json plane;
  Frame frame;
  BRepAdaptor_Surface surface(face);
  if (surface.GetType() == GeomAbs_Plane) {
    frame = ctx.plane({{"face", picked}});
    const gp_Vec n(vec(frame.normal()));
    const double distance = offset * (n.Dot(gp_Vec(normal)) < 0 ? -1.0 : 1.0);
    if (std::fabs(distance) > 1e-12) {
      std::ostringstream text;
      text.precision(15);
      text << distance << " mm";
      const std::string id = place(make_feature_op("plane", source_name + " plane", {{"mode", "offset"}, {"plane", {{"face", picked}}}, {"distance", text.str()}}));
      frame.origin = {frame.origin[0] + n.X() * distance, frame.origin[1] + n.Y() * distance, frame.origin[2] + n.Z() * distance};
      plane = {{"feature", id}};
    } else {
      plane = {{"face", picked}};
    }
  } else {
    const gp_Pnt o = face_tangent(face).first.Translated(gp_Vec(normal) * offset);
    plane = {{"origin", {o.X(), o.Y(), o.Z()}}, {"normal", {normal.X(), normal.Y(), normal.Z()}}};
    frame = ctx.plane(plane);
  }
  // The projection, linked to its sources as the sketch's Project draws it.
  Sketch derived;
  std::vector<json> sources;
  for (const auto& r : inputs.value("profiles", json::array())) {
    const json source = r.is_object() && r.contains("sketch") ? json{{"sketch", r["sketch"]}} : r;
    if (std::find(sources.begin(), sources.end(), source) != sources.end()) continue;
    sources.push_back(source);
    append_reference(derived, derive_sketch(doc, scene, frame, source, "project"), source, "project", true);
  }
  const std::string sketch = place(make_sketch_op(source_name + " (derived)", plane, derived.to_json()));
  // The extrusion from those regions, along the sketch's normal the way it went.
  const std::vector<Region> regions = sketch_regions(derived, frame);
  json profiles = json::array();
  for (const auto& p : prof.faces) {
    const gp_Pnt sample = face_samples(p).front();
    double u = 0, v = 0;
    frame.to_local({sample.X(), sample.Y(), sample.Z()}, u, v);
    if (region_at(regions, frame, u, v) < 0) throw Error("a profile does not come out as a region on the start face's plane (its curves overlap there)");
    profiles.push_back({{"sketch", sketch}, {"at", {u, v}}});
  }
  json extrude = inputs;
  extrude["profiles"] = profiles;
  extrude["start"] = "profile";
  for (const char* gone : {"start_face", "start_shape", "face_offset", "start_offset"}) extrude.erase(gone);
  const gp_Vec way = gp_Vec(normal) * (inputs.value("flip", false) ? -1.0 : 1.0);
  extrude["flip"] = gp_Vec(vec(frame.normal())).Dot(way) < 0;
  place(make_feature_op("extrude", name, extrude));
  return ops;
}

}  // namespace opad::design
