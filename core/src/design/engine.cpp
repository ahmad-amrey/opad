#include "opad/design/sketch_reference.hpp"
#include "engine.hpp"

#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepGProp.hxx>
#include <BRep_Tool.hxx>
#include <TopExp_Explorer.hxx>
#include <GProp_GProps.hxx>
#include <Standard_Failure.hxx>
#include <TopExp.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopoDS.hxx>
#include <gp_Pln.hxx>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <map>
#include <optional>
#include <set>
#include <unordered_set>

#include "opad/assets.hpp"
#include "opad/geometry.hpp"
#include "opad/mesh_edit.hpp"
#include "opad/point_cloud.hpp"
#include "opad/inspect.hpp"
#include "opad/recognize.hpp"
#include "opad/design/sketch_pattern.hpp"
#include "opad/design/sketch_curve.hpp"
#include "opad/design/dimensions.hpp"

namespace opad::design {

namespace {

TopAbs_ShapeEnum abs_of(Ref::Kind k) { return k == Ref::Kind::Face ? TopAbs_FACE : k == Ref::Kind::Edge ? TopAbs_EDGE : TopAbs_VERTEX; }

// Centre and size of a sub-shape: what is left to recognise it by when ordinals have moved.
void fingerprint(const TopoDS_Shape& sub, gp_Pnt& centre, double& size) {
  GProp_GProps g;
  if (sub.ShapeType() == TopAbs_FACE) BRepGProp::SurfaceProperties(sub, g);
  else if (sub.ShapeType() == TopAbs_EDGE) BRepGProp::LinearProperties(sub, g);
  else {
    centre = BRep_Tool::Pnt(TopoDS::Vertex(sub));
    size = 0;
    return;
  }
  centre = g.CentreOfMass();
  size = std::fabs(g.Mass());
}

void collect_refs(const json& j, std::set<std::string>& nodes, std::set<std::string>& sketches, std::set<std::string>& features) {
  if (j.is_object()) {
    if (j.contains("body") && j["body"].is_string()) nodes.insert(j["body"].get<std::string>());
    if (j.contains("sketch") && j["sketch"].is_string()) sketches.insert(j["sketch"].get<std::string>());
    if (j.contains("feature") && j["feature"].is_string()) features.insert(j["feature"].get<std::string>());
    for (const auto& [k, v] : j.items())
      if (k != "hint") collect_refs(v, nodes, sketches, features);
  } else if (j.is_array()) {
    for (const auto& v : j) collect_refs(v, nodes, sketches, features);
  }
}

// Bodies an input names as plain strings ("uuid", "uuid/edge/3"), which collect_refs (objects only) misses: the items
// of a pick input, and the values of face/edge/body keys inside plane, axis and path inputs. Choices and bases such
// as {"base":"xy"} are not references.
void string_refs(const json& v, bool reference, std::set<std::string>& out) {
  if (v.is_string()) {
    if (reference) {
      const auto& s = v.get_ref<const std::string&>();
      out.insert(s.substr(0, s.find('/')));
    }
  } else if (v.is_array()) {
    for (const auto& c : v) string_refs(c, reference, out);
  } else if (v.is_object()) {
    for (const auto& [k, c] : v.items())
      if (k != "hint") string_refs(c, k == "body" || k == "face" || k == "edge" || k == "edges", out);
  }
}

bool reference_input(const std::string& type) {
  return type == "bodies" || type == "faces" || type == "edges" || type == "points" || type == "profiles" || type == "plane" || type == "axis" || type == "path" ||
         type == "region";
}

// Two results of one feature from equal inputs: the same topology, vertices (to about 1e-6 mm), volume, area and centre.
// A regeneration that produced such a body keeps the stored entry: the kernel's output can differ in bits that are not
// geometry (a Boolean on bodies read back from the store versus the same bodies fresh from the kernel), and a new key
// for an unchanged body is noise in the file and in git.
bool same_geometry(const TopoDS_Shape& a, const TopoDS_Shape& b) {
  for (TopAbs_ShapeEnum type : {TopAbs_SOLID, TopAbs_SHELL, TopAbs_FACE, TopAbs_EDGE, TopAbs_VERTEX}) {
    TopTools_IndexedMapOfShape ma, mb;
    TopExp::MapShapes(a, type, ma);
    TopExp::MapShapes(b, type, mb);
    if (ma.Extent() != mb.Extent()) return false;
  }
  auto vertices = [](const TopoDS_Shape& s) {
    TopTools_IndexedMapOfShape map;
    TopExp::MapShapes(s, TopAbs_VERTEX, map);
    std::vector<std::array<long long, 3>> out;
    for (int i = 1; i <= map.Extent(); ++i) {
      const gp_Pnt p = BRep_Tool::Pnt(TopoDS::Vertex(map(i)));
      out.push_back({std::llround(p.X() * 1e6), std::llround(p.Y() * 1e6), std::llround(p.Z() * 1e6)});
    }
    std::sort(out.begin(), out.end());
    return out;
  };
  const auto va = vertices(a), vb = vertices(b);
  for (size_t i = 0; i < va.size(); ++i)
    for (int k = 0; k < 3; ++k)
      if (std::llabs(va[i][k] - vb[i][k]) > 2) return false;
  auto close = [](double x, double y) { return std::abs(x - y) <= 1e-7 * std::max({1.0, std::abs(x), std::abs(y)}); };
  GProp_GProps volume_a, volume_b, area_a, area_b;
  BRepGProp::VolumeProperties(a, volume_a);
  BRepGProp::VolumeProperties(b, volume_b);
  BRepGProp::SurfaceProperties(a, area_a);
  BRepGProp::SurfaceProperties(b, area_b);
  if (!close(volume_a.Mass(), volume_b.Mass()) || !close(area_a.Mass(), area_b.Mass())) return false;
  const gp_Pnt ca = area_a.CentreOfMass(), cb = area_b.CentreOfMass();
  return close(ca.X(), cb.X()) && close(ca.Y(), cb.Y()) && close(ca.Z(), cb.Z());
}

// One "key=value[|value]" of a show_if.
bool condition_holds(const std::string& cond, const json& inputs) {
  const size_t eq = cond.find('=');
  const std::string key = cond.substr(0, eq);
  std::string have;
  if (inputs.contains(key)) have = inputs[key].is_string() ? inputs[key].get<std::string>() : inputs[key].dump();
  std::string values = eq == std::string::npos ? std::string() : cond.substr(eq + 1);
  size_t start = 0;
  while (start <= values.size()) {
    const size_t bar = values.find('|', start);
    if (values.substr(start, bar == std::string::npos ? std::string::npos : bar - start) == have) return true;
    if (bar == std::string::npos) break;
    start = bar + 1;
  }
  return false;
}

bool input_shown(const InputSpec& in, const json& inputs) {
  if (in.show_if.empty()) return true;
  size_t start = 0;  // "a=x,b=y|z": every condition holds
  while (true) {
    const size_t comma = in.show_if.find(',', start);
    if (!condition_holds(in.show_if.substr(start, comma == std::string::npos ? std::string::npos : comma - start), inputs)) return false;
    if (comma == std::string::npos) return true;
    start = comma + 1;
  }
}

Dim dim_of(const std::string& type) { return type == "length" ? Dim::Length : type == "angle" ? Dim::Angle : Dim::None; }

}  // namespace

bool input_active(const InputSpec& in, const json& inputs) { return input_shown(in, inputs); }

json frame_result(const Frame& frame) {
  json out = frame.to_json();
  out["normal"] = frame.normal();
  return out;
}

// ---------------------------------------------------------------- Ctx
void Ctx::check_cancel() const {
  if (cancel && cancel()) throw Error("cancelled");
}

TopoDS_Shape Ctx::key_shape(const std::string& key) const {
  auto it = fresh.find(key);
  return it != fresh.end() ? it->second : body_shape(doc, key);
}

gp_Trsf Ctx::node_trsf(const std::string& node) const {
  if (node.empty()) return gp_Trsf();
  const Mat4 w = scene.world(node);
  return w.is_identity() ? gp_Trsf() : trsf_from_mat(w);
}

TopoDS_Shape Ctx::node_shape(const std::string& node) const {
  const Node* n = scene.node(node);
  if (!n || n->kind != Node::Kind::Body) throw Error("a referenced body no longer exists");
  if (n->representation == "mesh") throw Error("Mesh objects are view-only; solid modelling requires a CAD body");
  if (n->representation == "points") throw Error("Point clouds are measured, not modelled on: slice the cloud and sketch over the slice, or mesh it");
  TopoDS_Shape proto = key_shape(n->body_key);
  const gp_Trsf t = node_trsf(node);
  return t.Form() == gp_Identity ? proto : proto.Moved(TopLoc_Location(t));
}

bool Ctx::is_mesh(const std::string& node) const {
  const Node* n = scene.node(node);
  if (!n || n->kind != Node::Kind::Body) return false;
  if (n->representation == "mesh") return true;
  if (n->representation == "points" || n->body_missing) return false;
  return is_mesh_shape(key_shape(n->body_key));
}

TopoDS_Shape Ctx::any_shape(const std::string& node) const {
  const Node* n = scene.node(node);
  if (!n || n->kind != Node::Kind::Body) throw Error("a referenced body no longer exists");
  if (n->representation == "points") throw Error("Point clouds are measured, not modelled on: slice the cloud and sketch over the slice, or mesh it");
  TopoDS_Shape proto = key_shape(n->body_key);
  const gp_Trsf t = node_trsf(node);
  return t.Form() == gp_Identity ? proto : proto.Moved(TopLoc_Location(t));
}

json ref_hint(const TopoDS_Shape& body_world, const TopoDS_Shape& sub) {
  gp_Pnt c;
  double size = 0;
  fingerprint(sub, c, size);
  json counts = json::array();
  for (TopAbs_ShapeEnum t : {TopAbs_FACE, TopAbs_EDGE, TopAbs_VERTEX}) {
    TopTools_IndexedMapOfShape map;
    TopExp::MapShapes(body_world, t, map);
    counts.push_back(map.Extent());
  }
  return {{"c", {c.X(), c.Y(), c.Z()}}, {"s", size}, {"n", counts}};
}

namespace {
// A mirror's name_map: {"R": "L", "Right": "Left"} or the text "R=L, Right=Left" (";" separates too).
std::vector<std::pair<std::string, std::string>> name_pairs(const json& v) {
  std::vector<std::pair<std::string, std::string>> out;
  auto trim = [](std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
  };
  const char* form = "name_map takes words to swap in the copies' names: {\"R\": \"L\"} or \"R=L, Right=Left\"";
  if (v.is_null() || (v.is_string() && trim(v.get<std::string>()).empty())) return out;
  if (v.is_object()) {
    for (const auto& [from, to] : v.items()) {
      if (!to.is_string() || trim(from).empty()) throw Error(form);
      out.push_back({trim(from), trim(to.get<std::string>())});
    }
  } else if (v.is_string()) {
    std::string text = v.get<std::string>();
    std::replace(text.begin(), text.end(), ';', ',');
    size_t at = 0;
    while (at <= text.size()) {
      const size_t end = std::min(text.find(',', at), text.size());
      const std::string item = trim(text.substr(at, end - at));
      at = end + 1;
      if (item.empty()) continue;
      const size_t eq = item.find('=');
      if (eq == std::string::npos || trim(item.substr(0, eq)).empty()) throw Error(form);
      out.push_back({trim(item.substr(0, eq)), trim(item.substr(eq + 1))});
    }
  } else {
    throw Error(form);
  }
  return out;
}

// `name` with every whole-word occurrence of a pair's first word swapped for its second, all at once (so R=L, L=R
// swaps both ways); the longest word wins where several start at one place. Letters and digits make words: "R" is
// swapped in "Bracket R" and "Bracket_R", not in "Rim".
std::string swap_words(const std::string& name, const std::vector<std::pair<std::string, std::string>>& pairs) {
  auto word = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || static_cast<unsigned char>(c) >= 0x80; };
  std::string out;
  size_t i = 0;
  while (i < name.size()) {
    const std::pair<std::string, std::string>* best = nullptr;
    for (const auto& p : pairs) {
      const std::string& w = p.first;
      if (name.compare(i, w.size(), w) != 0) continue;
      const size_t end = i + w.size();
      if (word(w.front()) && i > 0 && word(name[i - 1])) continue;
      if (word(w.back()) && end < name.size() && word(name[end])) continue;
      if (!best || w.size() > best->first.size()) best = &p;
    }
    if (best) {
      out += best->second;
      i += best->first.size();
    } else {
      out += name[i++];
    }
  }
  return out;
}

Ref::Kind entity_kind(const json& j) {
  const std::string kind = j.value("kind", "");
  if (kind == "face") return Ref::Kind::Face;
  if (kind == "edge") return Ref::Kind::Edge;
  if (kind == "vertex") return Ref::Kind::Vertex;
  throw Error("a rule selector picks faces, edges or vertices: give kind \"face\", \"edge\" or \"vertex\"");
}
}  // namespace

json evaluate_rule_filters(const ParamTable& params, const json& filters) {
  if (!filters.is_object()) return filters;
  json out = filters;
  auto length = [&](json& v, const std::string& what) {
    if (!v.is_string()) return;
    try {
      v = params.length(v.get<std::string>());
    } catch (const std::exception& e) {
      throw Error("the rule's " + what + ": " + e.what());
    }
  };
  for (const char* key : {"radius_min", "radius_max", "length_min", "length_max"})
    if (out.contains(key)) length(out[key], key);
  for (const char* key : {"area_min", "area_max"})
    if (out.contains(key) && out[key].is_string()) {
      const std::string text = out[key].get<std::string>();
      Quantity q;
      try {
        q = params.eval(text);
      } catch (const std::exception& e) {
        throw Error(std::string("the rule's ") + key + ": " + e.what());
      }
      if (q.angle || (q.len != 0 && q.len != 2)) throw Error(std::string("the rule's ") + key + ": \"" + text + "\" is not an area");
      out[key] = q.value;  // mm² (a plain number is taken as mm²)
    }
  if (out.contains("at_plane") && out["at_plane"].is_object() && out["at_plane"].contains("value")) length(out["at_plane"]["value"], "at_plane value");
  if (out.contains("bounds") && out["bounds"].is_object())
    for (const char* side : {"min", "max"})
      if (out["bounds"].contains(side) && out["bounds"][side].is_array())
        for (auto& v : out["bounds"][side]) length(v, std::string("bounds ") + side);
  if (out.contains("of_face") && out["of_face"].is_object()) out["of_face"] = evaluate_rule_filters(params, out["of_face"]);
  return out;
}

// A rule selector: every face, edge or vertex of the body (as it is just before the feature) that passes the
// query_entities filters in "select". "expect" and "ambiguity": "unique" make a different count fail visibly.
std::vector<ResolvedRef> select_entities(const Ctx& ctx, const json& j) {
  const std::string body = j.at("body").get<std::string>();
  const Ref::Kind kind = entity_kind(j);
  const TopoDS_Shape shape = ctx.node_shape(body);
  TopTools_IndexedMapOfShape map;
  TopExp::MapShapes(shape, abs_of(kind), map);
  if (map.Extent() > 20000) throw Error("a rule selector scans at most 20000 entities; this body has " + std::to_string(map.Extent()));
  const json& filters = j.at("select");
  const double tolerance = j.value("tolerance_mm", 1e-5);
  // TODO 11 UI-97: {"recognized":"hole","diameter":6}: the faces of the matching recognised groups, then the filters.
  const auto [recognition, given] = split_recognized(filters);
  const json rest = evaluate_rule_filters(ctx.params, given);  // expressions follow the parameters
  if (rest.contains("loop") && kind != Ref::Kind::Edge) throw Error("a \"loop\" rule picks edges: give kind \"edge\"");
  if (rest.contains("of_face") && kind != Ref::Kind::Edge) throw Error("an \"of_face\" rule picks edges: give kind \"edge\"");
  const auto describe = entity_describer(shape, rest, tolerance);
  std::vector<int> candidates;
  if (!recognition.is_null()) {
    if (kind != Ref::Kind::Face) throw Error("a \"recognized\" rule picks faces: give kind \"face\"");
    candidates = recognized_faces(shape, recognition, tolerance, ctx.cancel);
  } else {
    for (int i = 0; i < map.Extent(); ++i) candidates.push_back(i);
  }
  std::vector<ResolvedRef> out;
  for (int i : candidates) {
    ctx.check_cancel();
    if (entity_matches(describe(map(i + 1)), rest, tolerance)) out.push_back({body, map(i + 1), i});
  }
  const std::string what = std::string(Ref::kind_name(kind)) + (out.size() == 1 ? "" : "s");
  if (out.empty()) throw Error("the rule " + filters.dump() + " matches no " + Ref::kind_name(kind) + " of the body");
  if (j.contains("expect") && static_cast<long long>(out.size()) != j["expect"].get<long long>())
    throw Error("the rule " + filters.dump() + " matches " + std::to_string(out.size()) + " " + what + ", expected " + std::to_string(j["expect"].get<long long>()));
  if (j.value("ambiguity", "all") == "unique" && out.size() != 1)
    throw Error("the rule " + filters.dump() + " matches " + std::to_string(out.size()) + " " + what + ", expected exactly one");
  if (ctx.notes) {
    json ordinals = json::array(), hints = json::array();
    for (const auto& r : out) {
      ordinals.push_back(r.index);
      if (out.size() <= 50) hints.push_back(ref_hint(shape, r.sub));
    }
    json entry = {{"body", body}, {"kind", Ref::kind_name(kind)}, {"select", filters}, {"ordinals", ordinals}};
    if (!hints.empty()) entry["hints"] = hints;
    (*ctx.notes)["selected"].push_back(entry);
  }
  return out;
}

ResolvedRef Ctx::resolve(const json& j) const {
  if (j.is_object() && j.contains("select")) {  // a rule selector where one entity is wanted
    auto all = select_entities(*this, j);
    if (all.size() != 1) throw Error("the rule matches " + std::to_string(all.size()) + " entities where one is wanted");
    return all.front();
  }
  const Ref r = Ref::from_json(j);
  if (r.kind == Ref::Kind::Point) throw Error("a point is not a valid reference here");
  ResolvedRef out;
  out.node = r.body;
  const TopoDS_Shape body = node_shape(r.body);
  if (r.kind == Ref::Kind::Body) {
    out.sub = body;
    return out;
  }
  TopTools_IndexedMapOfShape map;
  TopExp::MapShapes(body, abs_of(r.kind), map);
  const json hint = j.is_object() ? j.value("hint", json()) : json();
  // Same entity counts as when the reference was made: the topology did not change, the ordinal is good.
  bool same_topology = !hint.is_object();
  if (hint.is_object() && hint.contains("n") && hint["n"].is_array() && hint["n"].size() == 3) {
    same_topology = true;
    int i = 0;
    for (TopAbs_ShapeEnum t : {TopAbs_FACE, TopAbs_EDGE, TopAbs_VERTEX}) {
      TopTools_IndexedMapOfShape m;
      TopExp::MapShapes(body, t, m);
      if (m.Extent() != hint["n"][static_cast<size_t>(i++)].get<int>()) same_topology = false;
    }
  }
  if (same_topology) {
    if (r.index < 0 || r.index >= map.Extent()) throw Error(std::string("a referenced ") + Ref::kind_name(r.kind) + " no longer exists");
    out.sub = map(r.index + 1);
    out.index = r.index;
    return out;
  }
  // The body was rebuilt differently: take the entity that is nearest to where the picked one was, of about
  // its size. A loose match is better than none, and a wrong one shows up in the result.
  const gp_Pnt want(hint["c"][0].get<double>(), hint["c"][1].get<double>(), hint["c"][2].get<double>());
  const double wantSize = hint.value("s", 0.0);
  double best = 1e300;
  for (int i = 1; i <= map.Extent(); ++i) {
    gp_Pnt c;
    double size = 0;
    fingerprint(map(i), c, size);
    const double scale = r.kind == Ref::Kind::Face ? std::sqrt(std::max(wantSize, 1e-12)) : std::max(wantSize, 1e-6);
    const double score = c.Distance(want) + std::fabs((r.kind == Ref::Kind::Face ? std::sqrt(size) : size) - scale);
    if (score < best) {
      best = score;
      out.sub = map(i);
      out.index = i - 1;
    }
  }
  if (out.sub.IsNull()) throw Error(std::string("a referenced ") + Ref::kind_name(r.kind) + " no longer exists");
  // Worth a look: the timeline marks features that took a reference this way (TODO 10 B7).
  if (notes) (*notes)["rehinted"].push_back({{"body", r.body}, {"kind", Ref::kind_name(r.kind)}, {"was", r.index}, {"now", out.index}});
  return out;
}

std::vector<ResolvedRef> Ctx::resolve_all(const json& refs) const {
  std::vector<ResolvedRef> out;
  auto add = [&](const json& r) {
    if (r.is_object() && r.contains("select"))
      for (auto& hit : select_entities(*this, r)) out.push_back(std::move(hit));
    else
      out.push_back(resolve(r));
  };
  if (refs.is_array())
    for (const auto& r : refs) add(r);
  else if (!refs.is_null())
    add(refs);
  return out;
}

double Ctx::length(const json& inputs, const char* name) const {
  if (!inputs.contains(name)) throw Error(std::string("missing input \"") + name + "\"");
  return eval_input(params, inputs[name], Dim::Length);
}
double Ctx::angle(const json& inputs, const char* name) const {
  if (!inputs.contains(name)) throw Error(std::string("missing input \"") + name + "\"");
  return eval_input(params, inputs[name], Dim::Angle);
}
double Ctx::number(const json& inputs, const char* name) const {
  if (!inputs.contains(name)) throw Error(std::string("missing input \"") + name + "\"");
  return eval_input(params, inputs[name], Dim::None);
}
int Ctx::count(const json& inputs, const char* name) const {
  const double v = number(inputs, name);
  if (std::fabs(v - std::round(v)) > 1e-9) throw Error(std::string("\"") + name + "\" must be a whole number");
  return static_cast<int>(std::lround(v));
}

Sketch Ctx::sketch(const std::string& id, Frame* frame) const {
  const SketchItem* s = scene.sketch(id);
  if (!s) throw Error("a referenced sketch no longer exists");
  if (frame) *frame = s->frame;
  return Sketch::from_json(s->geometry);
}

Frame plane_through(const gp_Pnt& origin, const gp_Vec& normal, const gp_Vec* x) {
  if (normal.Magnitude() < 1e-12) throw Error("the plane's normal must not be zero");
  const gp_Dir n(normal);
  auto across = [&](const gp_Vec& v) { return v - gp_Vec(n) * v.Dot(gp_Vec(n)); };  // v with its part along n removed
  gp_Vec xv;
  if (x) {
    xv = across(*x);
    if (xv.Magnitude() < 1e-9) throw Error("the plane's x must not be parallel to its normal");
  } else {
    // World X laid onto the plane, or world Y when X is the normal: the same frame every time.
    xv = across(gp_Vec(1, 0, 0));
    if (xv.Magnitude() < 1e-9) xv = across(gp_Vec(0, 1, 0));
  }
  return frame_from_ax3(gp_Ax3(origin, n, gp_Dir(xv)));
}

Frame Ctx::plane(const json& in) const {
  if (!in.is_object()) throw Error("no plane was chosen");
  if (in.contains("fit")) return fitted_plane(*this, in);  // estimated from a mesh or points (fit_refs.cpp)
  if (in.contains("normal")) {  // {"origin", "normal", "x"?} (TODO 10 B5)
    auto vec3 = [&](const char* key, gp_Vec fallback) {
      if (!in.contains(key)) return fallback;
      const json& v = in[key];
      if (!v.is_array() || v.size() != 3 || !v[0].is_number() || !v[1].is_number() || !v[2].is_number())
        throw Error(std::string("the plane's ") + key + " must be [x, y, z]");
      return gp_Vec(v[0].get<double>(), v[1].get<double>(), v[2].get<double>());
    };
    const gp_Vec o = vec3("origin", gp_Vec(0, 0, 0));
    const gp_Vec x = vec3("x", gp_Vec());
    return plane_through(gp_Pnt(o.XYZ()), vec3("normal", gp_Vec()), in.contains("x") ? &x : nullptr);
  }
  if (in.contains("support")) {
    Frame f=plane(in.at("support"));
    const auto& origin=in.at("origin");
    double u=0,v=0;
    if(origin.contains("uv")) {
      u=origin.at("uv").at(0).get<double>();v=origin.at("uv").at(1).get<double>();
    } else {
      Vec3 world={0,0,0};
      if(origin.contains("world"))world=origin.at("world").get<Vec3>();
      else if(origin.contains("ref")) {
        const auto r=resolve(origin.at("ref"));gp_Pnt p;
        if(r.sub.ShapeType()==TopAbs_VERTEX)p=BRep_Tool::Pnt(TopoDS::Vertex(r.sub));
        else if(r.sub.ShapeType()==TopAbs_EDGE){BRepAdaptor_Curve curve(TopoDS::Edge(r.sub));if(curve.GetType()!=GeomAbs_Circle)throw Error("choose a circular edge for the origin center");p=curve.Circle().Location();}
        else throw Error("choose a vertex or circular edge for the origin");
        world={p.X(),p.Y(),p.Z()};
      } else throw Error("no sketch origin was chosen");
      f.to_local(world,u,v);
    }
    if(!std::isfinite(u)||!std::isfinite(v))throw Error("invalid sketch origin coordinates");
    f.origin=f.to_world(u,v);
    // Align (sketches): turned on the support ("x": {"world": dir}, laid onto it), facing the other way ("flip"), lifted off
    // it along its normal ("offset", an expression): still on that face or plane as it changes.
    if (!in.contains("x") && !in.contains("flip") && !in.contains("offset")) return f;
    const Vec3 fn = f.normal();
    gp_Dir n(fn[0], fn[1], fn[2]);
    gp_Vec x(f.x[0], f.x[1], f.x[2]);
    if (const json& xs = in.value("x", json()); xs.is_object() && xs.contains("world")) {
      const Vec3 w = xs.at("world").get<Vec3>();
      const gp_Vec laid = gp_Vec(w[0], w[1], w[2]) - gp_Vec(n) * gp_Vec(w[0], w[1], w[2]).Dot(gp_Vec(n));
      if (laid.Magnitude() > 1e-9) x = laid;
    }
    gp_Pnt o(f.origin[0], f.origin[1], f.origin[2]);
    if (in.contains("offset")) o.Translate(gp_Vec(n) * length(in, "offset"));
    if (in.value("flip", false)) n.Reverse();
    return frame_from_ax3(gp_Ax3(o, n, gp_Dir(x)));
  }
  if(in.size()==1 && in.contains("frame"))return Frame::from_json(in.at("frame"));
  if (in.contains("base")) return base_frame(in["base"].get<std::string>());
  if (in.contains("feature")) {
    const Feature* f = scene.feature(in["feature"].get<std::string>());
    if (!f || !f->result.contains("plane")) throw Error("the construction plane no longer exists");
    return Frame::from_json(f->result["plane"]);
  }
  if (in.contains("sketch")) {
    const SketchItem* s = scene.sketch(in["sketch"].get<std::string>());
    if (!s) throw Error("a referenced sketch no longer exists");
    return s->frame;
  }
  if (in.contains("face")) {
    const ResolvedRef r = resolve(in["face"]);
    if (r.sub.IsNull() || r.sub.ShapeType() != TopAbs_FACE) throw Error("the plane must be a planar face");
    // New face sketches and placed primitives start at the lower-left real vertex in the plane axes (face_frame: what the
    // primitive placer's grid steps from while the pointer is over the face). Existing sketches retain their persisted frame.
    if (!in.contains("frame")) return face_frame(TopoDS::Face(r.sub));
    BRepAdaptor_Surface surf(TopoDS::Face(r.sub));
    if (surf.GetType() != GeomAbs_Plane) throw Error("that face is not planar");
    gp_Ax3 ax = surf.Plane().Position();
    gp_Dir n = ax.Direction();
    if (!ax.Direct()) n.Reverse();
    if (r.sub.Orientation() == TopAbs_REVERSED) n.Reverse();  // outward from the body
    // Use the face centre to establish its axes before choosing the lower-left corner.
    GProp_GProps g;
    BRepGProp::SurfaceProperties(r.sub, g);
    gp_Dir xd = ax.XDirection();
    // Prefer a world-aligned x so sketches on box faces are not rotated arbitrarily.
    for (const gp_Dir& cand : {gp_Dir(1, 0, 0), gp_Dir(0, 1, 0), gp_Dir(0, 0, 1)})
      if (std::fabs(cand.Dot(n)) < 1e-6) { xd = cand; break; }
    Frame f = frame_from_ax3(gp_Ax3(g.CentreOfMass(), n, xd));
    {  // keep the sketch where it was on the face: project the old origin and x
      const Frame old = Frame::from_json(in["frame"]);
      const gp_Pln pl(g.CentreOfMass(), n);
      const gp_Pnt o(old.origin[0], old.origin[1], old.origin[2]);
      const double d = gp_Vec(pl.Location(), o).Dot(gp_Vec(n));
      const gp_Pnt po = o.Translated(gp_Vec(n) * -d);
      gp_Vec ox(old.x[0], old.x[1], old.x[2]);
      ox -= gp_Vec(n) * ox.Dot(gp_Vec(n));
      if (ox.Magnitude() > 1e-6) f = frame_from_ax3(gp_Ax3(po, n, gp_Dir(ox)));
    }
    return f;
  }
  throw Error("no plane was chosen");
}

gp_Ax1 Ctx::axis(const json& in) const {
  if (!in.is_object()) throw Error("no axis was chosen");
  if (in.contains("fit")) return fitted_axis(*this, in);
  if (in.contains("direction")) {  // written out: {"direction": [x, y, z], "origin": [x, y, z]} (mcp-eval 2026-10-06, a hole's direction)
    const json& d = in["direction"];
    const json o = in.value("origin", json::array({0, 0, 0}));
    if (!d.is_array() || d.size() != 3 || !o.is_array() || o.size() != 3) throw Error("an axis direction is [x, y, z] (origin too)");
    const gp_Vec v(d[0].get<double>(), d[1].get<double>(), d[2].get<double>());
    if (v.Magnitude() < 1e-12) throw Error("the axis direction must not be zero");
    return gp_Ax1(gp_Pnt(o[0].get<double>(), o[1].get<double>(), o[2].get<double>()), gp_Dir(v));
  }
  if (in.contains("base")) {
    const std::string b = in["base"].get<std::string>();
    return gp_Ax1(gp_Pnt(0, 0, 0), b == "x" ? gp_Dir(1, 0, 0) : b == "y" ? gp_Dir(0, 1, 0) : gp_Dir(0, 0, 1));
  }
  if (in.contains("feature")) {
    const Feature* f = scene.feature(in["feature"].get<std::string>());
    if (!f || !f->result.contains("axis")) throw Error("the construction axis no longer exists");
    const json& a = f->result["axis"];
    return gp_Ax1(gp_Pnt(a["origin"][0], a["origin"][1], a["origin"][2]), gp_Dir(a["dir"][0], a["dir"][1], a["dir"][2]));
  }
  if (in.contains("sketch")) {
    Frame frame;
    const Sketch sk = sketch(in["sketch"].get<std::string>(), &frame);
    const SkEntity* e = sk.entity(in.value("entity", 0));
    if (!e || e->type != SkEntity::Type::Line) throw Error("the axis must be a sketch line");
    const SkPoint *a = sk.point(e->p[0]), *b = sk.point(e->p[1]);
    const Vec3 pa = frame.to_world(a->x, a->y), pb = frame.to_world(b->x, b->y);
    const gp_Vec d(pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2]);
    if (d.Magnitude() < 1e-9) throw Error("the axis line has no length");
    return gp_Ax1(gp_Pnt(pa[0], pa[1], pa[2]), gp_Dir(d));
  }
  const json* ref = in.contains("edge") ? &in["edge"] : in.contains("face") ? &in["face"] : nullptr;
  if (!ref) throw Error("no axis was chosen");
  const ResolvedRef r = resolve(*ref);
  if (r.sub.ShapeType() == TopAbs_EDGE) {
    BRepAdaptor_Curve c(TopoDS::Edge(r.sub));
    if (c.GetType() == GeomAbs_Line) return c.Line().Position();
    if (c.GetType() == GeomAbs_Circle) return c.Circle().Axis();
    throw Error("the axis must be a straight or circular edge");
  }
  if (r.sub.ShapeType() == TopAbs_FACE) {
    BRepAdaptor_Surface s(TopoDS::Face(r.sub));
    if (s.GetType() == GeomAbs_Cylinder) return s.Cylinder().Axis();
    if (s.GetType() == GeomAbs_Cone) return s.Cone().Axis();
    if (s.GetType() == GeomAbs_Torus) return s.Torus().Axis();
    if (s.GetType() == GeomAbs_Plane) return s.Plane().Axis();
    throw Error("that face has no axis");
  }
  throw Error("no axis was chosen");
}

// ---------------------------------------------------------------- the walk
namespace {

struct Walk {
  const Document& doc;
  std::vector<json>& new_ops;
  bool force;
  Cancel cancel;
  Plan plan;
  std::map<std::string, TopoDS_Shape> fresh;
  std::map<std::string, size_t> new_index;  // op id -> index in new_ops
  json regen = json::object();
  std::vector<std::string> regenerated;
  const std::vector<EffectiveOp>* timeline = nullptr;  // the whole history being walked
  std::optional<std::set<std::string>> history_names;
  std::unordered_set<std::string> removed = {};  // ops walked as if gone from the log (plan_removal)

  bool is_new(const std::string& id) const { return new_index.count(id) > 0; }

  // The new op that carries this op's inputs: the op itself when new, or a new edit of it that sets them.
  json* patchable_inputs(const std::string& id) {
    if (auto it = new_index.find(id); it != new_index.end()) return &new_ops[it->second]["inputs"];
    for (auto it = new_ops.rbegin(); it != new_ops.rend(); ++it)
      if (it->value("op", "") == "edit" && it->value("target", "") == id && (*it)["set"].contains("inputs")) return &(*it)["set"]["inputs"];
    return nullptr;
  }

  std::string node_state(const Scene& scene, const std::string& id) const {
    const Node* n = scene.node(id);
    if (!n) return id + ":gone;";
    return id + ":" + n->body_key + ":" + scene.world(id).to_json().dump() + ";";
  }

  // The nodes, sketches and features a feature's inputs depend on.
  void feature_refs(const Scene& scene, const std::string& kind, const json& inputs, std::set<std::string>& nodes, std::set<std::string>& sketches,
                    std::set<std::string>& features) const {
    collect_refs(inputs, nodes, sketches, features);
    // Plain-string references count too (agents and the CLI write "uuid" and "uuid/edge/3"): without them a fillet
    // or a pattern did not regenerate when its body changed. A component stands for the bodies under it, as
    // body_ids resolves it. Features that name no such strings keep exactly the fingerprint they always had.
    bool automatic_targets = false;
    if (const FeatureSpec* spec = feature_spec(kind))
      for (const auto& in : spec->inputs) {
        automatic_targets |= in.name == "targets";
        if (inputs.contains(in.name) && reference_input(in.type))
          string_refs(inputs[in.name], in.type != "plane" && in.type != "axis" && in.type != "path", nodes);
      }
    for (const auto& id : std::set<std::string>(nodes))
      if (const Node* n = scene.node(id); n && n->kind == Node::Kind::Component)
        for (const auto& b : scene.bodies_under(id)) nodes.insert(b);
    // A move of a linked file's part places the whole file by its top nodes: where each one is counts (a STEP's other root
    // placed since). Only a move of a linked part names them, so no other feature's fingerprint changes.
    if (kind == "move" || kind == "align") {
      std::set<std::string> files;
      for (const auto& id : std::set<std::string>(nodes))
        if (const Node* n = scene.node(id); n && n->linked && files.insert(n->source_op).second)
          for (const auto& top : linked_tops(scene, id)) nodes.insert(top);
    }
    // Automatic targets (join/cut/intersect with none named) depend on every body. Only features with a targets input
    // have them: combine's own operation names its target and tools, so it depends on those alone.
    const std::string op = inputs.value("operation", "new");
    const bool automatic = automatic_targets && inputs.contains("operation") && op != "new" && (!inputs.contains("targets") || inputs["targets"].empty());
    // An interference check over "every solid" depends on every body too (gap log #10).
    const bool every = kind == "interference" && (!inputs.contains("bodies") || inputs["bodies"].empty());
    if (automatic || every)
      for (const auto& b : scene.all_bodies()) nodes.insert(b);
  }

  // Whether a feature depends on a linked file's part that is not loaded (missing, not trusted yet).
  bool unloaded_inputs(const Scene& scene, const std::string& kind, const json& inputs) const {
    std::set<std::string> nodes, sketches, features;
    feature_refs(scene, kind, inputs, nodes, sketches, features);
    return std::any_of(nodes.begin(), nodes.end(), [&](const std::string& id) { const Node* n = scene.node(id); return n && n->linked && n->body_missing; });
  }

  bool edited(const std::string& id) const {  // a new op of the plan edits it (the user's change of it)
    return std::any_of(new_ops.begin(), new_ops.end(), [&](const json& op) { return op.value("op", "") == "edit" && op.value("target", "") == id; });
  }

  std::string feature_fingerprint(const Scene& scene, const ParamTable& params, const std::string& kind, const json& inputs) const {
    std::string s = "feature|" + kind + "|" + inputs.dump() + "|";
    if (const FeatureSpec* spec = feature_spec(kind))
      for (const auto& in : spec->inputs) {
        if (!inputs.contains(in.name) || !input_shown(in, inputs)) continue;
        if (in.type != "length" && in.type != "angle" && in.type != "number" && in.type != "count") continue;
        try {
          s += in.name + "=" + json(eval_input(params, inputs[in.name], dim_of(in.type))).dump() + ";";
        } catch (const std::exception& e) {
          s += in.name + "!" + e.what() + ";";
        }
      }
    // Rule selectors whose values are expressions (at_plane "height", bounds ["w / 2", ...]): what they come to, so a
    // parameter change matches again. Rules with plain numbers add nothing, keeping the fingerprints they had.
    std::function<void(const json&)> rules = [&](const json& v) {
      if (v.is_array())
        for (const auto& x : v) rules(x);
      else if (v.is_object() && v.contains("select") && v["select"].is_object()) {
        const json given = split_recognized(v["select"]).second;
        try {
          if (const json value = evaluate_rule_filters(params, given); value != given) s += "rule=" + value.dump() + ";";
        } catch (const std::exception& e) {
          s += std::string("rule!") + e.what() + ";";
        }
      }
    };
    for (const auto& [name, value] : inputs.items()) rules(value);
    std::set<std::string> nodes, sketches, features;
    feature_refs(scene, kind, inputs, nodes, sketches, features);
    for (const auto& n : nodes) s += node_state(scene, n);
    for (const auto& id : sketches)
      if (const SketchItem* sk = scene.sketch(id)) s += id + ":" + fingerprint_text(sk->geometry) + sk->frame.to_json().dump() + ";";
      else s += id + ":gone;";
    for (const auto& id : features)
      if (const Feature* f = scene.feature(id)) s += id + ":" + f->result.value("plane", json()).dump() + f->result.value("axis", json()).dump() + ";";
      else s += id + ":gone;";
    return sha256_hex(s).substr(0, 24);
  }

  std::string next_body_name(const Scene& scene, const json& pending, const std::string& prefix) const {
    std::set<std::string> used;
    for (const auto& [id, n] : scene.nodes) used.insert(n.name);
    for (const auto& b : pending) used.insert(b.value("name", ""));
    for (int i = 1;; ++i) {
      std::string name = prefix + " " + std::to_string(i);
      if (!used.count(name)) return name;
    }
  }

  // A copy or a piece is named after its source with the next number no body has: "Screw" -> "Screw 2",
  // "Screw 7" -> "Screw 8".
  std::string copy_name(const Scene& scene, const json& pending, const std::string& source) {
    const Node* s = scene.node(source);
    return numbered_copy(scene, pending, s ? s->name : "Body", false);
  }

  // `base` itself when no body has that name and `free` is set, else `base` (its own number dropped) with the next number
  // no body has.
  std::string numbered_copy(const Scene& scene, const json& pending, std::string base, bool free) {
    const std::string whole = base;
    int from = 1;
    const size_t space = base.find_last_of(' ');
    if (space != std::string::npos && space + 1 < base.size() && base.size() - space <= 7 &&
        std::all_of(base.begin() + space + 1, base.end(), [](unsigned char c) { return std::isdigit(c); })) {
      from = std::stoi(base.substr(space + 1));
      base.erase(space);
    }
    // Names given anywhere in the history count too: a copy a regenerated pattern adds must not take the name of a
    // copy made later in the timeline.
    if (!history_names && timeline) {
      history_names.emplace();
      for (const auto& e : *timeline) {
        const json& d = e.data();
        if (e.op->type == "rename" && d.contains("name") && d["name"].is_string()) history_names->insert(d["name"].get<std::string>());
        if (e.op->type == "feature" && d.contains("result"))
          for (const char* list : {"bodies", "held"})  // held: a failing feature's bodies, which come back under their names
            if (d["result"].contains(list))
              for (const auto& b : d["result"][list])
                if (b.contains("name") && b["name"].is_string()) history_names->insert(b["name"].get<std::string>());
      }
    }
    std::set<std::string> used = history_names ? *history_names : std::set<std::string>();
    for (const auto& [id, n] : scene.nodes) used.insert(n.name);
    for (const auto& b : pending) used.insert(b.value("name", ""));
    if (free && !used.count(whole)) return whole;
    for (int i = from + 1;; ++i) {
      std::string name = base + " " + std::to_string(i);
      if (!used.count(name)) return name;
    }
  }

  // Whether a body a feature made in `component` is in it at the end of the history (no later reparent took it
  // elsewhere), or the stored result has none there.
  bool left_in(const json& stored, const std::string& component) const {
    std::map<std::string, std::string> last;  // body made there -> the parent its last reparent gave it
    if (const auto bodies = stored.find("bodies"); bodies != stored.end())
      for (const auto& b : *bodies)
        if (b.value("new", false) && b.value("parent", "") == component) last[b.value("id", "")] = component;
    if (last.empty() || !timeline) return true;
    for (const auto& e : *timeline)
      if (e.op->type == "reparent")
        if (const auto it = last.find(e.data().value("target", "")); it != last.end())
          it->second = e.data().value("parent", json()).is_string() ? e.data()["parent"].get<std::string>() : "";
    return std::any_of(last.begin(), last.end(), [&](const auto& kv) { return kv.second == component; });
  }

  // New bodies are named, placed and coloured when they are first made, and the entry keeps it: a regeneration never
  // renames or moves them, and replay only reads what is stored (TODO 10 B14, C2). A body made from scratch takes
  // the feature's name (numbered when the feature makes several) and goes into the feature's component (UI-33); a copy
  // or a piece takes its source's name, the component its source is in and its source's colour.
  // A linked file's parts (assets.hpp) are read-only, references and tools only: changing or copying one would store the file's
  // geometry in the document, so the file is embedded first (Move moves the whole file instead, by placing its top nodes:
  // Out::placed). A combine does not consume one either (the board an enclosure was cut with would leave the design); Remove
  // takes one out explicitly.
  static void check_read_only(const Ctx& ctx, const std::string& kind, const Out& out) {
    auto refuse = [&](const std::string& node, const std::string& what) {
      if (const Node* n = ctx.scene.node(node); n && n->linked) throw Error("'" + n->name + "' is part of a linked file and cannot be " + what);
    };
    for (const auto& b : out.bodies) refuse(b.node.empty() ? b.source : b.node, b.node.empty() ? "copied: embed the file first" : "changed: embed the file first");
    if (kind != "remove")
      for (const auto& r : out.removed) refuse(r, "consumed: keep it as a tool, or embed the file first");
  }

  // A step that failed keeps who the bodies it made were (`held`: id, name, component, colour; no shape), from its last
  // result that made them: when it works again (the profile picked again after a sketch change broke it) they come back as
  // the same bodies, so a rename, a colour, a hide and later features' references to them still hold. A new body id each
  // time lost them all.
  static json held_bodies(const json& stored) {
    json held = json::array();
    for (const auto& b : stored.value("bodies", json::array()))
      if (b.value("new", false) && b.contains("id")) {
        json h = {{"id", b["id"]}, {"new", true}};
        for (const char* k : {"name", "parent", "color"})
          if (b.contains(k)) h[k] = b[k];
        held.push_back(std::move(h));
      }
    if (held.empty() && stored.contains("held") && stored["held"].is_array()) held = stored["held"];
    return held;
  }

  json materialize(const Ctx& ctx, const Out& out, const json& previous, const std::string& op_id, const std::string& feature_name,
                   const std::string& component, const json& name_map = json()) {
    // A mirror's name_map: its copies take their source's name with the words swapped ("Bracket R" -> "Bracket L", numbered
    // only when that name is taken), and go into the source's sibling component whose name swaps so ("Right side" ->
    // "Left side") when there is exactly one.
    const auto swaps = name_pairs(name_map);
    auto mapped_parent = [&](const Node& source) -> std::string {
      const Node* in = source.parent.empty() ? nullptr : ctx.scene.node(source.parent);
      if (!in || swaps.empty()) return source.parent;
      const std::string want = swap_words(in->name, swaps);
      if (want == in->name) return source.parent;
      std::string found;
      int count = 0;
      for (const auto& [id, n] : ctx.scene.nodes)
        if (n.kind == Node::Kind::Component && n.parent == in->parent && n.name == want) found = id, ++count;
      return count == 1 ? found : source.parent;
    };
    json result = json::object();
    json bodies = json::array();
    std::vector<json> prev_new;
    for (const auto& b : previous.value("bodies", json::array()))
      if (b.value("new", false)) prev_new.push_back(b);
    if (prev_new.empty())  // back from a failure: the bodies it made before it (held_bodies)
      for (const auto& b : previous.value("held", json::array())) prev_new.push_back(b);
    size_t next_new = 0, made = 0, made_count = 0;
    for (const auto& b : out.bodies) made_count += b.node.empty() && b.source.empty();
    for (const auto& b : out.bodies) {
      if (b.shape.IsNull()) throw Error("the operation produced no geometry");
      json entry;
      gp_Trsf to_local;
      if (!b.node.empty()) {
        to_local = ctx.node_trsf(b.node).Inverted();
        entry["id"] = b.node;
      } else {
        const json* prev = next_new < prev_new.size() ? &prev_new[next_new] : nullptr;
        ++next_new;
        entry["id"] = prev ? (*prev)["id"] : json(new_uuid());
        if (prev && prev->contains("name")) entry["name"] = (*prev)["name"];
        else if (const Node* s = b.source.empty() || swaps.empty() ? nullptr : ctx.scene.node(b.source); s && swap_words(s->name, swaps) != s->name)
          entry["name"] = numbered_copy(ctx.scene, bodies, swap_words(s->name, swaps), true);
        else if (!b.source.empty()) entry["name"] = copy_name(ctx.scene, bodies, b.source);
        else if (!feature_name.empty()) entry["name"] = numbered_name(feature_name, made + 1, made_count);
        else entry["name"] = next_body_name(ctx.scene, bodies, "Body");
        made += b.source.empty();
        if (prev) {
          for (const char* k : {"parent", "color"})
            if (prev->contains(k)) entry[k] = (*prev)[k];
          if (!prev->contains("parent") && b.source.empty() && !component.empty()) entry["parent"] = component;  // back in it
        } else if (const Node* s = b.source.empty() ? nullptr : ctx.scene.node(b.source)) {
          if (const std::string parent = mapped_parent(*s); !parent.empty()) entry["parent"] = parent;
          if (s->has_color) entry["color"] = s->color;
        } else if (b.source.empty() && !component.empty()) {
          entry["parent"] = component;
        }
        // The body is kept in its component's frame, as replay places it there.
        const std::string parent = entry.value("parent", "");
        if (!parent.empty() && ctx.scene.node(parent)) to_local = ctx.node_trsf(parent).Inverted();
        else entry.erase("parent");
        entry["new"] = true;
      }
      const bool points = cloud::is_cloud(b.shape);
      const bool mesh = !points && is_mesh_shape(b.shape);
      TopoDS_Shape local = b.shape;
      std::string brep, key;
      if (points) {
        // A point cloud keeps its points in its own frame (far scans stay exact in floats): a new one takes its placement as
        // the entry's transform, a changed one is handed back in its node's frame (cloud_features.cpp).
        const gp_Trsf total = to_local.Multiplied(b.shape.Location().Transformation());
        local = b.shape.Located(TopLoc_Location());
        const Mat4 m = mat_from_trsf(total);
        if (!m.is_identity(1e-9)) {
          if (b.node.empty()) entry["transform"] = m.to_json();
          else {
            cloud::Points p = cloud::from_shape(local);
            p.transform(m);
            local = cloud::to_shape(p);
          }
        }
        brep = cloud::to_brep(local);
        key = sha256_hex(brep);
        entry["representation"] = "points";
      } else if (mesh) {
        // A mesh: its triangles are the geometry, mapped into the entry's frame by hand (BRepBuilderAPI_Transform copies a
        // face without a surface badly) and stored with the triangulation, as import stores one.
        if (to_local.Form() != gp_Identity || !b.shape.Location().IsIdentity()) {
          meshops::Mesh m = meshops::from_shape(b.shape);
          if (to_local.Form() != gp_Identity) meshops::transform(m, gp_GTrsf(to_local));
          local = meshops::to_shape(m);
        }
        brep = meshops::to_brep(local);
        key = sha256_hex(brep);
        entry["representation"] = "mesh";
      } else {
        if (to_local.Form() != gp_Identity) local = BRepBuilderAPI_Transform(b.shape, to_local, Standard_True).Shape();
        // Locations are baked in so the entry is the same text whichever way the body was moved about.
        if (!local.Location().IsIdentity()) {
          const gp_Trsf where = local.Location().Transformation();
          local = BRepBuilderAPI_Transform(local.Located(TopLoc_Location()), where, Standard_True).Shape();
        }
        key = body_key_for(local, &brep);
      }
      // What later features of this walk (and the shape cache) get is the body as read back from its entry, the same
      // shape every later regeneration and a reopened file start from; the kernel's in-memory result made the first
      // computation of a feature differ from its recomputations (new keys for unchanged bodies).
      TopoDS_Shape stored;
      std::string was;
      for (const auto& p : previous.value("bodies", json::array()))
        if (p.value("id", "") == entry["id"].get<std::string>()) was = p.value("key", "");
      if (!points && !mesh && !was.empty() && was != key && doc.has_body(was)) {
        const TopoDS_Shape old = body_shape(doc, was);
        if (same_geometry(local, old)) {
          key = was;
          stored = old;
        }
      }
      entry["key"] = key;
      if (stored.IsNull() && !doc.has_body(key) && !fresh.count(key)) {
        stored = points ? local : shape_from_brep(brep);  // a mesh too: the text keeps 15 digits, so later features see what a reopened file has
        NewBody nb;
        nb.key = key;
        nb.brep = std::move(brep);
        nb.meta = {{"name", entry.value("name", std::string("Body"))}, {"units", "mm"}, {"source", "design"}};
        if (points) nb.meta.update(cloud::meta_of_shape(local));
        if (mesh) nb.meta["representation"] = "mesh";
        nb.shape = std::make_shared<TopoDS_Shape>(stored);
        plan.bodies.push_back(std::move(nb));
      }
      if (stored.IsNull()) stored = fresh.count(key) ? fresh[key] : body_shape(doc, key);
      fresh[key] = stored;
      bodies.push_back(entry);
      plan.changed.push_back({op_id, entry["id"].get<std::string>(), std::make_shared<TopoDS_Shape>(b.shape), false});
    }
    if (!bodies.empty()) result["bodies"] = bodies;
    // Nodes placed as they are (a linked file Move moved as one): their new local placement, which replay puts on them, in
    // their parent's frame as it is now.
    if (!out.placed.empty()) {
      json placements = json::array();
      for (const auto& [id, motion] : out.placed) {
        const Node* n = ctx.scene.node(id);
        if (!n) throw Error("a moved component no longer exists");
        const Mat4 world = mat_from_trsf(motion);
        const Mat4 parent = n->parent.empty() ? Mat4() : ctx.scene.world(n->parent);
        const Mat4 local = parent.inverse() * world * parent * n->local;
        placements.push_back({{"id", id}, {"transform", local.to_json()}});
        plan.moved.push_back({op_id, id, world, local});
      }
      result["placements"] = placements;
    }
    if (!out.removed.empty()) {
      result["removed"] = out.removed;
      for (const auto& r : out.removed) plan.changed.push_back({op_id, r, nullptr, true});
    }
    for (const auto& [k, v] : out.extra.items()) result[k] = v;
    if (!out.tool.IsNull()) plan.tools.push_back({op_id, out.operation, std::make_shared<TopoDS_Shape>(out.tool)});
    return result;
  }

  // The curves a reference gave the sketch when it was last computed (`last`: its solved geometry, else as given), as
  // derive_sketch hands them: by slot, each point once in the order the sketch has them.
  static Sketch last_projection(const json& last, const json& ref, const std::string& mode, const std::string& why) {
    const Sketch was = Sketch::from_json(last);
    std::vector<const SkEntity*> mine;
    for (const auto& e : was.entities)
      if (!e.source.is_null() && e.source.at("ref") == ref && e.source.value("mode", "project") == mode) mine.push_back(&e);
    if (mine.empty()) throw Error(why);
    std::sort(mine.begin(), mine.end(), [](const SkEntity* a, const SkEntity* b) { return a->source.value("slot", 0) < b->source.value("slot", 0); });
    std::set<int> used;
    for (const auto* e : mine) used.insert(e->p.begin(), e->p.end());
    Sketch out;
    std::map<int, int> points;
    for (const auto& p : was.points)
      if (used.count(p.id)) points[p.id] = out.add_point(p.x, p.y, true);
    for (const auto* e : mine) {
      SkEntity c = *e;
      c.id = out.next_id();
      c.source = nullptr;
      for (int& p : c.p) p = points.at(p);
      out.entities.push_back(std::move(c));
    }
    return out;
  }

  json compute_sketch(const Ctx& ctx, const json& data, std::string& fp) {
    const json& geometry = data.at("geometry");
    const json& plane = data.at("plane");
    Sketch sk = Sketch::from_json(geometry);
    std::string s = "sketch|" + fingerprint_text(geometry) + "|" + plane.dump() + "|";
    std::string error;
    const json stored = data.value("result", json::object());
    try {
      refresh_references(sk,[&](const json& ref,const std::string& mode){
        try {
          return derive_sketch(ctx.doc,ctx.scene,ctx.plane(plane),ref,mode,ctx.fresh);
        } catch (const std::exception& e) {
          // A linked file not loaded here (missing, not trusted yet): its projection as last computed stays, so an unrelated
          // edit neither saves an error into the sketch nor drops what a sync projected.
          if (!unloaded_link(ctx.scene, ref)) throw;
          return last_projection(stored.contains("geometry") ? stored["geometry"] : geometry, ref, mode, e.what());
        }
      });
      s+=fingerprint_text(sk.to_json());
      evaluate_patterns(sk,ctx.params);
      s += sk.patterns.dump();
      evaluate_dimensions(sk, ctx.params);
      for (const auto& c : sk.constraints) if (c.is_dimension() && !c.reference) {
        s += std::to_string(c.id) + "=" + json(c.value).dump() + ";";
      }
      if (has_equation_curves(sk)) s += "|curves|" + equation_inputs(sk, ctx.params);  // sampled below, when needed
    } catch (const std::exception& e) {
      error = e.what();
      s += "!" + error;
    }
    Frame frame = Frame::from_json(plane.value("frame", json()));
    bool frame_moved = false;
    if (plane.contains("face") || plane.contains("feature") || plane.contains("support")) {
      std::set<std::string> nodes, sketches, features;
      collect_refs(plane, nodes, sketches, features);
      string_refs(plane, false, nodes);  // {"face": "uuid/face/3"} too: else the sketch never followed that face
      for (const auto& n : nodes) s += node_state(ctx.scene, n);
      for (const auto& id : features)
        if (const Feature* f = ctx.scene.feature(id)) s += id + ":" + f->result.value("plane", json()).dump() + ";";
    }
    fp = sha256_hex(s).substr(0, 24);
    if (!force && stored.value("in", "") == fp) return stored;

    json result = json::object();
    result["in"] = fp;
    if (plane.contains("face") || plane.contains("feature") || plane.contains("support")) {
      try {
        const Frame now = ctx.plane(plane);
        if (now.to_json() != frame.to_json()) { frame = now; frame_moved = true; }
      } catch (const std::exception& e) {
        error = e.what();
      }
    }
    if (error.empty() && has_equation_curves(sk)) {
      try {
        evaluate_curves(sk, ctx.params);
      } catch (const std::exception& e) {
        error = e.what();
      }
    }
    SolveResult solved = solve(sk);
    if (!solved.converged && error.empty()) error = "the sketch constraints cannot all be satisfied";
    result["dof"] = solved.dof;
    // Whether the solved sketch differs from what was given is asked only here, when it is recomputed (gap log #3: a
    // parse and two serialisations per sketch per walk, 1 MB each for the arm's discs).
    if (solved.converged && sk.to_json() != Sketch::from_json(geometry).to_json()) {
      result["geometry"] = sk.to_json();
      result["geometry"].erase("images");  // as given (solved_geometry): a picture is never stored again per regeneration
    }
    if (frame_moved) result["frame"] = frame.to_json();
    if (!error.empty()) result["error"] = error;
    return result;
  }

  Plan run(bool strict) {
    const bool refuse = strict && !DeferErrors::active();  // a failing new op or a broken parameter throws
    for (auto& op : new_ops)
      if (!op.contains("id")) op["id"] = new_uuid();
    settle_dimension_numbers(doc, new_ops);  // every dimension that reaches the document has a number of its own
    std::vector<Op> temp;
    temp.reserve(new_ops.size());
    for (size_t i = 0; i < new_ops.size(); ++i) {
      json& op = new_ops[i];
      if (!op.contains("id")) op["id"] = new_uuid();
      Document::validate_op(op);
      const std::string type = op["op"].get<std::string>();
      if ((type == "delete" || type == "edit") && !doc.find_op(op["target"].get<std::string>()) && !new_index.count(op["target"].get<std::string>()))
        throw Error(type + ": target op not found");
      new_index[op["id"].get<std::string>()] = i;
    }
    for (const auto& op : new_ops) temp.push_back(Op{op["id"].get<std::string>(), op["op"].get<std::string>(), op, {}});
    std::vector<const Op*> all;
    all.reserve(doc.ops.size() + temp.size());
    for (const auto& o : doc.ops)
      if (!removed.count(o.id)) all.push_back(&o);
    for (const auto& o : temp) all.push_back(&o);
    const std::vector<EffectiveOp> ops = effective_ops(all);
    timeline = &ops;

    std::vector<ParamDef> defs;
    for (const auto& e : ops)
      if (e.op->type == "param") defs.push_back({e.op->id, e.data().value("name", ""), e.data().value("expr", ""), e.data().value("comment", "")});
    ParamTable params(defs);
    if (refuse) check_param_names(ops);
    // Sketch dimensions the walk's expressions name (feature values, parameters, other sketches' dimensions): each refuses
    // its name, saying why, until the walk has computed its sketch, which then defines its value (define_dimensions).
    std::set<int> referenced;
    for (const auto& e : ops) expression_numbers(e.op->type, e.data(), referenced);
    std::vector<ParamDef> dimension_defs;  // what the walk defined, for the parameter check of the stored document
    if (!referenced.empty()) refuse_dimensions(params, ops, referenced);
    // What is locked now stays as it is (TODO 11 UI-37); the replay to compare with only when something is locked.
    std::optional<Scene> locked_before;
    if (strict && has_locks(doc)) locked_before = resolve(doc);

    json errors = json::array();
    SceneBuilder builder(doc);
    for (const auto& e : ops) {
      if (cancel && cancel()) throw Error("cancelled");
      const std::string& id = e.op->id;
      const std::string& type = e.op->type;
      if (type != "sketch" && type != "feature") {
        try {
          builder.apply(id, type, e.data());
        } catch (const std::exception&) {  // resolve() reports it; the walk only needs the state
        }
        continue;
      }
      json data = e.data();
      const json stored = data.value("result", json::object());
      json result;
      if (type == "feature" && data.value("suppressed", false)) {
        builder.apply(id, type, data);
        continue;
      }
      // suppress_if (gap log #9): an expression over the parameters, true (nonzero) = suppressed. Its value is kept
      // in the result, so replay reads it without evaluating anything and a change of it is a regeneration.
      bool conditional = false, off = false;
      std::string condition_error;
      if (type == "feature" && data.contains("suppress_if") && data["suppress_if"].is_string()) {
        conditional = true;
        try {
          off = params.as(Dim::None, data["suppress_if"].get<std::string>()) != 0;
        } catch (const std::exception& ex) {
          condition_error = std::string("suppress_if: ") + ex.what();
        }
      }
      json notes = json::object();
      const Ctx ctx{doc, params, builder.scene(), fresh, cancel, &notes};
      if (conditional && (off || !condition_error.empty())) {
        result = stored;  // what it last made stays stored for when it comes back
        result["suppressed"] = off;
        if (!condition_error.empty()) result["error"] = condition_error;
        else result.erase("error");
      } else if (type == "sketch") {
        std::string fp;
        try {
          result = compute_sketch(ctx, data, fp);
        } catch (const std::exception& ex) {
          result = {{"in", fp}, {"error", ex.what()}};
        }
      } else {
        const std::string kind = data.value("kind", "");
        json inputs = data.value("inputs", json::object());
        // Made in a component (UI-33): whether it is there counts too, so a body made from scratch is put back in world
        // coordinates when the component goes and into it again when it comes back. Not when every body it made has
        // been moved out of it since: a move that kept its place (reparent keep_place) is a transform counting on the
        // frame the body was made in. Others keep their fingerprints.
        const std::string named = data.contains("component") && data["component"].is_string() ? data["component"].get<std::string>() : "";
        const Node* in_component = named.empty() ? nullptr : builder.scene().node(named);
        const std::string component = in_component && in_component->kind == Node::Kind::Component ? named : "";
        const bool gone = !named.empty() && component.empty() && left_in(stored, named);
        auto fingerprint = [&] {
          const std::string f = feature_fingerprint(builder.scene(), params, kind, inputs);
          return named.empty() ? f : sha256_hex(f + "|component:" + (gone ? "gone" : named)).substr(0, 24);
        };
        std::string fp = fingerprint();
        // Not a result kept from a failure whose error a suppression took away (held, no error, no bodies): turned back on
        // unchanged, it is computed again and says why it fails instead of passing for one that made nothing.
        const bool failedQuietly = stored.contains("held") && !stored.contains("error") && !stored.contains("bodies");
        if (!force && stored.value("in", "") == fp && !failedQuietly) {
          result = stored;
          note_fresh(result);
        } else {
          try {
            Ctx made_in = ctx;
            made_in.component = component;
            made_in.name = data.value("name", "");
            // Fitted references keep what they fitted to (a new op, or the edit making the change), so a replay or an
            // unrelated regeneration never fits a scan again (fit_refs.cpp).
            if (json* patch = patchable_inputs(id)) {
              const json before = inputs;
              if (complete_feature_fits(made_in, kind, inputs)) {
                for (auto& [k, v] : inputs.items())
                  if (!before.contains(k) || before[k] != v) (*patch)[k] = v;
                data["inputs"] = inputs;
                fp = fingerprint();
              }
            }
            Out out = compute_feature(made_in, kind, inputs);
            check_read_only(ctx, kind, out);
            for (auto& [k, v] : notes.items()) out.extra[k] = v;
            // What the feature decided by itself goes into the op that asked (a new op, or the edit making the change): the
            // bodies automatic targets took, and the operation an "auto" one was taken as, so the document keeps the
            // choice as Fusion does instead of deciding again at every regeneration.
            if (json* patch = patchable_inputs(id)) {
              bool patched = false;
              if (!out.used_targets.empty()) {
                json targets = json::array();
                for (const auto& t : out.used_targets) targets.push_back({{"body", t}, {"kind", "body"}});
                inputs["targets"] = targets;
                (*patch)["targets"] = targets;
                patched = true;
              }
              if (inputs.value("operation", "") == "auto" && !out.operation.empty()) {
                inputs["operation"] = out.operation;
                (*patch)["operation"] = out.operation;
                patched = true;
              }
              if (patched) {
                data["inputs"] = inputs;
                fp = fingerprint();
              }
            }
            result = materialize(ctx, out, stored, id, data.value("name", ""), component, kind == "mirror" ? inputs.value("name_map", json()) : json());
          } catch (const Standard_Failure&) {  // worded per kind: the kernel's own text helps nobody (mcp-eval 2026-10-06)
            result = {{"error", kernel_failure_text(kind, data.value("name", ""))}};
          } catch (const std::exception& ex) {
            if (std::string(ex.what()) == "cancelled") throw;
            result = {{"error", ex.what()}};
          }
          if (result.contains("error"))
            if (json held = held_bodies(stored); !held.empty()) result["held"] = std::move(held);
          // Recomputed only because something upstream changed, but it needs a linked file that is not loaded: what it last
          // made stays, under its old fingerprint, so it is computed again once the file is back (no error saved meanwhile).
          if (result.contains("error") && stored.contains("in") && !is_new(id) && !edited(id) && unloaded_inputs(builder.scene(), kind, inputs)) result = stored;
          else result["in"] = fp;
        }
        if (conditional) result["suppressed"] = false;
      }
      if (result.contains("error")) errors.push_back({{"op", id}, {"name", data.value("name", "")}, {"error", result["error"]}});
      if (is_new(id)) {
        new_ops[new_index[id]] = [&] {
          json op = new_ops[new_index[id]];
          op["result"] = result;
          return op;
        }();
      } else if (result != stored) {
        regen[id] = result;
        regenerated.push_back(id);
      }
      data["result"] = result;
      if (type == "sketch" && !referenced.empty()) define_dimensions(params, id, data, referenced, dimension_defs);
      try {
        builder.apply(id, type, data);
      } catch (const std::exception&) {
      }
    }
    if (refuse) check_params(params, ops);
    // Parameters this change stops from evaluating (a check such as sqrt(margin / 1 mm) on a negative margin),
    // each with its expression and reason (a live edit used to be refused as "unresolved operations" only).
    // Refused when strict, like a failing feature.
    if (touches_params()) {
      std::vector<const Op*> stored;
      for (const auto& o : doc.ops) stored.push_back(&o);
      std::vector<ParamDef> before_defs;
      for (const auto& e : effective_ops(stored))
        if (e.op->type == "param") before_defs.push_back({e.op->id, e.data().value("name", ""), e.data().value("expr", ""), ""});
      ParamTable before(before_defs);
      for (const auto& d : dimension_defs) before.define(d);  // the dimensions as this walk found them
      std::string broken;
      for (const auto& d : defs) {
        std::string now;
        try {
          params.value_of(d.name);
        } catch (const std::exception& ex) {
          now = ex.what();
          if (now.rfind(d.name + ":", 0) != 0) now = d.name + ": " + now;
        }
        if (now.empty()) continue;
        bool was_fine = false;
        try {
          if (before.find(d.name)) {
            before.value_of(d.name);
            was_fine = true;
          }
        } catch (const std::exception&) {
        }
        if (!was_fine && before.find(d.name)) continue;  // already failing: not this change
        errors.push_back({{"op", d.id}, {"name", d.name}, {"expr", d.expr}, {"error", now}});
        broken += (broken.empty() ? "" : "; ") + now;
      }
      if (refuse && !broken.empty()) throw Error("the change makes a parameter fail: " + broken);
    }

    if (strict) {
      // The ops being added (and the ops they edit) must work; trouble further down the timeline is
      // reported and shown there instead, as it would be after any upstream change.
      std::set<std::string> direct;
      for (const auto& op : new_ops) {
        direct.insert(op["id"].get<std::string>());
        if (op.value("op", "") == "edit") direct.insert(op.value("target", ""));
      }
      if (refuse)
        for (const auto& err : errors)
          if (direct.count(err["op"].get<std::string>())) throw Error(err["error"].get<std::string>());
      if (locked_before)
        if (const auto why = locked_change(*locked_before, builder.scene())) throw *why;
    }

    plan.ops = new_ops;
    if (!regen.empty()) plan.ops.push_back({{"op", "regen"}, {"results", regen}});
    json ids = json::array();
    for (const auto& op : new_ops) ids.push_back(op["id"]);
    plan.report = {{"ids", ids}, {"regenerated", regenerated}, {"errors", errors}};
    return std::move(plan);
  }

  // A reused result may point at bodies an earlier step of this plan has not put in the document yet; nothing
  // to do for stored ones (they are in the store), this only keeps the bookkeeping in one place.
  void note_fresh(const json&) {}

  // Whether the new ops add, edit or delete a parameter.
  bool touches_params() const {
    for (const auto& op : new_ops) {
      const std::string type = op.value("op", "");
      if (type == "param") return true;
      if (type == "edit" || type == "delete")
        if (const Op* target = doc.find_op(op.value("target", "")); target && target->type == "param") return true;
    }
    return false;
  }

  std::set<std::string> touched_params() const {
    std::set<std::string> touched;
    for (const auto& op : new_ops) {
      if (op.value("op", "") == "param") touched.insert(op["id"].get<std::string>());
      if (op.value("op", "") == "edit") touched.insert(op.value("target", ""));
    }
    return touched;
  }

  void check_param_names(const std::vector<EffectiveOp>& ops) const {
    const std::set<std::string> touched = touched_params();
    std::map<std::string, int> names;
    for (const auto& e : ops)
      if (e.op->type == "param") names[e.data().value("name", "")]++;
    for (const auto& e : ops) {
      if (e.op->type != "param" || !touched.count(e.op->id)) continue;
      const std::string name = e.data().value("name", "");
      if (!valid_param_name(name)) throw Error("\"" + name + "\" is not a valid parameter name (letters, digits and _, not a unit or function name)");
      if (dimension_number(name)) throw Error("\"" + name + "\" is a sketch dimension's name (d and a number): choose another parameter name");
      if (names[name] > 1) throw Error("a parameter called \"" + name + "\" already exists");
    }
  }

  // After the walk: a parameter may name a sketch dimension, whose value only the walk gives.
  void check_params(const ParamTable& params, const std::vector<EffectiveOp>& ops) const {
    const std::set<std::string> touched = touched_params();
    for (const auto& e : ops)
      if (e.op->type == "param" && touched.count(e.op->id)) params.value_of(e.data().value("name", ""));  // throws with the reason
  }

  // Each dimension `referenced` names refuses its name until its sketch is computed: a later one says so, a deleted one
  // says which sketch it was in. A parameter of that name keeps it.
  void refuse_dimensions(ParamTable& params, const std::vector<EffectiveOp>& ops, const std::set<int>& referenced) const {
    auto own = [&](int num) {
      const ParamDef* d = params.find(dimension_name(num));
      return d && d->id.rfind("dim:", 0) != 0;
    };
    std::set<int> live;
    std::set<std::string> sketches;
    for (const auto& e : ops) {
      if (e.op->type != "sketch") continue;
      sketches.insert(e.op->id);
      const std::string name = e.data().value("name", "");
      each_numbered_dimension(solved_geometry(e.data()), [&](int num, const json&) {
        if (!referenced.count(num) || own(num)) return;
        live.insert(num);
        params.define(refused_dimension_def(num, e.op->id, dimension_name(num) + " is a dimension of \"" + name + "\", which comes later in the timeline"));
      });
    }
    std::set<int> gone;
    for (const int num : referenced)
      if (!live.count(num) && !own(num)) gone.insert(num);
    for (const auto& [num, sketch] : dimension_owners(doc, gone)) {
      std::string name;
      for (const auto& e : ops)
        if (e.op->id == sketch) name = e.data().value("name", "");
      if (name.empty())
        if (const Op* op = doc.find_op(sketch)) name = op->data.value("name", "");
      params.define(refused_dimension_def(num, sketch, dimension_name(num) + " was deleted " + (sketches.count(sketch) ? "from" : "with") + " \"" + name + "\""));
    }
  }

  // A sketch just computed: its dimensions that `referenced` names are values from here on (refused while it fails).
  void define_dimensions(ParamTable& params, const std::string& id, const json& data, const std::set<int>& referenced, std::vector<ParamDef>& defined) const {
    const json& result = data.value("result", json::object());
    const std::string error = result.is_object() && result.contains("error") && result["error"].is_string() ? result["error"].get<std::string>() : "";
    const std::string name = data.value("name", "");
    each_numbered_dimension(solved_geometry(data), [&](int num, const json& rec) {
      if (!referenced.count(num)) return;
      if (const ParamDef* d = params.find(dimension_name(num)); d && d->id.rfind("dim:", 0) != 0) return;  // a parameter's name
      ParamDef def = error.empty() ? dimension_def(rec, id)
                                   : refused_dimension_def(num, id, dimension_name(num) + " cannot be used: its sketch \"" + name + "\" fails (" + error + ")");
      params.define(def);
      defined.push_back(std::move(def));
    });
  }
};

}  // namespace

namespace {
thread_local int deferring = 0;
}
DeferErrors::DeferErrors() { ++deferring; }
DeferErrors::~DeferErrors() { --deferring; }
bool DeferErrors::active() { return deferring > 0; }

bool same_shapes(const TopoDS_Shape& a, const TopoDS_Shape& b) { return same_geometry(a, b); }

Plan plan_ops(const Document& doc, std::vector<json> new_ops, bool strict, const Cancel& cancel) {
  Walk w{doc, new_ops, false, cancel, {}, {}, {}, json::object(), {}};
  return w.run(strict);
}

Plan plan_regenerate(const Document& doc, bool force, const Cancel& cancel) {
  std::vector<json> none;
  Walk w{doc, none, force, cancel, {}, {}, {}, json::object(), {}};
  return w.run(false);
}

Removal plan_removal(const Document& doc, const std::vector<std::string>& ids, const Cancel& cancel, std::vector<json> add) {
  Removal r;
  r.plan.report = json::object();  // nothing to regenerate: no errors either
  r.ids = doc.removal_closure(ids);
  if (r.ids.empty() && add.empty()) return r;
  Walk w{doc, add, false, cancel, {}, {}, {}, json::object(), {}};
  w.removed.insert(r.ids.begin(), r.ids.end());
  bool design = !add.empty();  // a log without sketches or features has nothing to regenerate
  for (const auto& o : doc.ops)
    if (!w.removed.count(o.id) && (o.type == "sketch" || o.type == "feature")) design = true;
  if (design) r.plan = w.run(!add.empty());
  return r;
}

std::vector<RemovedOp> commit_removal(Document& doc, Removal&& removal, const std::string& author) {
  std::vector<RemovedOp> gone = doc.remove_ops(removal.ids);
  try {
    commit(doc, std::move(removal.plan), author);
  } catch (...) {
    doc.reinsert_ops(std::move(gone));
    throw;
  }
  return gone;
}

json commit(Document& doc, Plan&& plan, const std::string& author) {
  for (auto& b : plan.bodies) {
    if (b.brep.empty()) doc.add_external_body(b.key, b.meta);  // a linked asset's body (asset sync)
    else doc.add_body(b.key, std::move(b.brep), std::move(b.meta));  // its key is its text's hash, made by the planner
    if (b.shape) cache_shape(doc, b.key, *b.shape);
  }
  for (auto& op : plan.ops) doc.append(std::move(op), author);  // not copied: a converted drawing's curves are big
  return plan.report;
}

json apply_ops(Document& doc, std::vector<json> new_ops, const std::string& author) { return commit(doc, plan_ops(doc, std::move(new_ops)), author); }

bool has_locks(const Document& doc) {
  auto locks = [](const std::string& t) { return t.find("\"locked\":true") != std::string::npos || t.find("\"locked\": true") != std::string::npos; };
  for (const auto& o : doc.ops)
    if (o.raw.empty() ? locks(o.data.dump()) : locks(o.raw)) return true;
  return false;
}

std::optional<LockedError> locked_change(const Scene& before, const Scene& after) {
  std::optional<LockedError> first;
  size_t count = 0;
  std::function<void(const std::string&)> visit = [&](const std::string& id) {  // in tree order: the outermost is named
    const Node* n = before.node(id);
    if (!n) return;
    const Node* now = after.node(id);
    const char* what = nullptr;
    if (!before.effectively_locked(id)) {
    } else if (!now) {
      // Only the outermost node that goes is weighed: with an unlocked component above it, it may go.
      const Node* parent = n->parent.empty() ? nullptr : before.node(n->parent);
      if (!parent || after.node(parent->id)) what = "removing";
    } else if (now->body_key != n->body_key) {
      what = "changing";
    } else if (now->local.m != n->local.m) {
      what = "moving";
    }
    if (what && ++count == 1) first.emplace(n->name, before.lock_holder(id)->name, what);
    for (const auto& c : n->children) visit(c);
  };
  for (const auto& r : before.roots) visit(r);
  if (count > 1) {
    const LockedError one = *first;
    first.emplace(one.node, one.holder, one.change, count - 1);
  }
  return first;
}

// ---------------------------------------------------------------- helpers
json make_param_op(const std::string& name, const std::string& expr, const std::string& comment) {
  json op = {{"op", "param"}, {"name", name}, {"expr", expr}};
  if (!comment.empty()) op["comment"] = comment;
  return op;
}

json make_sketch_op(const std::string& name, const json& plane, const json& geometry) {
  return {{"op", "sketch"}, {"name", name}, {"plane", plane}, {"geometry", geometry}};
}

json make_feature_op(const std::string& kind, const std::string& name, const json& inputs) {
  return {{"op", "feature"}, {"kind", kind}, {"name", name}, {"inputs", inputs}};
}

json make_edit_op(const std::string& target, const json& set) { return {{"op", "edit"}, {"target", target}, {"set", set}}; }

std::string numbered_name(const std::string& name, size_t n, size_t count) {
  const std::string number = std::to_string(n);
  if (name.find("{n}") == std::string::npos) return count > 1 ? name + " " + number : name;
  std::string out = name;
  for (size_t at = 0; (at = out.find("{n}", at)) != std::string::npos; at += number.size()) out.replace(at, 3, number);
  return out;
}

size_t style_new_bodies(Plan& plan, const std::string& feature_op, const json& style) {
  std::vector<std::string> ids;
  for (const auto& op : plan.ops)
    if (op.value("id", "") == feature_op)
      for (const auto& b : op.value("result", json::object()).value("bodies", json::array()))
        if (b.value("new", false)) ids.push_back(b.value("id", ""));
  const std::string name = style.contains("body_name") && style["body_name"].is_string() ? style["body_name"].get<std::string>() : "";
  const bool colour = style.contains("color") && !style["color"].is_null();
  const bool parent = style.contains("parent");
  if (colour && !(style["color"].is_array() && style["color"].size() == 3)) throw Error("color must be [r,g,b] in 0..1");
  for (size_t i = 0; i < ids.size(); ++i) {
    if (!name.empty()) plan.ops.push_back({{"op", "rename"}, {"target", ids[i]}, {"name", numbered_name(name, i + 1, ids.size())}});
    if (colour) plan.ops.push_back({{"op", "appearance"}, {"target", ids[i]}, {"color", style["color"]}});
    if (parent) {
      const json& p = style["parent"];
      plan.ops.push_back({{"op", "reparent"}, {"target", ids[i]}, {"parent", p.is_string() && !p.get<std::string>().empty() ? p : json(nullptr)}});
    }
  }
  return ids.size();
}

std::string name_prefix(const FeatureSpec& spec) {
  auto first = [](const std::string& label) { return label.substr(0, label.find(' ')); };
  const std::string word = first(spec.label);
  const auto& specs = feature_specs();
  const bool shared = std::any_of(specs.begin(), specs.end(), [&](const FeatureSpec& o) { return o.kind != spec.kind && first(o.label) == word; });
  std::string out;
  bool upper = true;
  for (const char c : shared ? spec.label : word) {
    if (!std::isalnum(static_cast<unsigned char>(c))) {
      upper = true;
      continue;
    }
    out += upper ? static_cast<char>(std::toupper(static_cast<unsigned char>(c))) : c;
    upper = false;
  }
  return out;
}

std::string next_name(const Scene& scene, const std::string& prefix) {
  std::set<std::string> used;
  for (const auto& f : scene.features) used.insert(f.name);
  for (const auto& s : scene.sketches) used.insert(s.name);
  for (const auto& [id, n] : scene.nodes) used.insert(n.name);
  for (int i = 1;; ++i) {
    std::string name = prefix + std::to_string(i);
    if (!used.count(name)) return name;
  }
}

namespace {
// Applies fn to every expression string of an op: parameter expressions, numeric feature inputs, sketch
// dimension expressions. fn returns the replacement (or the same text).
json map_expressions(const std::string& type, const json& data, const std::function<std::string(const std::string&)>& fn) {
  json set = json::object();
  if (type == "param") {
    const std::string e = data.value("expr", "");
    if (fn(e) != e) set["expr"] = fn(e);
  } else if (type == "feature") {
    json inputs = data.value("inputs", json::object());
    bool changed = false;
    if (const FeatureSpec* spec = feature_spec(data.value("kind", "")))
      for (const auto& in : spec->inputs)
        if ((in.type == "length" || in.type == "angle" || in.type == "number" || in.type == "count") && inputs.contains(in.name) && inputs[in.name].is_string()) {
          const std::string e = inputs[in.name].get<std::string>();
          if (fn(e) != e) { inputs[in.name] = fn(e); changed = true; }
        }
    if (changed) set["inputs"] = inputs;
  } else if (type == "sketch") {
    const json original = solved_geometry(data);
    json geometry = original;
    bool changed = false;
    auto text = [&](json& value) {
      if (!value.is_string()) return;
      const std::string e = value.get<std::string>();
      if (fn(e) != e) { value = fn(e); changed = true; }
    };
    // Dimensions (the offset relationship's among the joins kept apart for older builds) and equation curves' x, y, t0, t1.
    for (const char* key : {"constraints", "more_constraints"})
      if (geometry.contains(key) && geometry[key].is_array())
        for (auto& c : geometry[key])
          if (c.contains("expr")) text(c["expr"]);
    if (geometry.contains("entities") && geometry["entities"].is_array())
      for (auto& e : geometry["entities"])
        if (e.contains("equation") && e["equation"].is_object())
          for (const char* key : {"x", "y", "t0", "t1"})
            if (e["equation"].contains(key)) text(e["equation"][key]);
    if(geometry.contains("patterns"))for(auto& pattern:geometry["patterns"])for(auto& value:pattern["inputs"])
      if(value.is_string()){const std::string e=value.get<std::string>();if(fn(e)!=e){value=fn(e);changed=true;}}
    if (changed) set["geometry_delta"] = sketch_delta(original,geometry);
  }
  return set;
}
}  // namespace

std::vector<json> rename_param_ops(const Document& doc, const std::string& from, const std::string& to) {
  std::vector<json> out;
  for (const auto& e : effective_ops(doc)) {
    json set = map_expressions(e.op->type, e.data(), [&](const std::string& x) { return expr_rename(x, from, to); });
    if (e.op->type == "param" && e.data().value("name", "") == from) set["name"] = to;
    if (!set.empty()) out.push_back(make_edit_op(e.op->id, set));
  }
  return out;
}

std::vector<std::string> param_users(const Document& doc, const std::string& name) {
  std::vector<std::string> out;
  for (const auto& e : effective_ops(doc)) {
    bool uses = false;
    map_expressions(e.op->type, e.data(), [&](const std::string& x) {
      const auto ids = expr_identifiers(x);
      if (std::find(ids.begin(), ids.end(), name) != ids.end()) uses = true;
      return x;
    });
    if (uses) out.push_back(e.data().value("name", e.op->type));
  }
  return out;
}

Frame resolve_plane(const Document& doc, const Scene& scene, const json& plane) {
  const ParamTable params;
  const std::map<std::string, TopoDS_Shape> fresh;
  const Ctx ctx{doc, params, scene, fresh, {}};
  return ctx.plane(plane);
}

json align_sketch_plane(const Document& doc, const Scene& scene, const std::string& id, const json& inputs, Frame* world) {
  const SketchItem* sk = scene.sketch(id);
  if (!sk) throw Error("pick the sketch to align");
  const ParamTable params = scene_parameters(scene, {}, "mm");
  const std::map<std::string, TopoDS_Shape> fresh;
  const Ctx ctx{doc, params, scene, fresh, {}};
  const Frame now = sk->frame.transformed(mat_from_trsf(align_motion(ctx, inputs, false)));
  if (world) *world = now;
  const Vec3 n = now.normal();
  auto on = [&](const json& support, bool* flipped) {  // `now` lies on that plane (facing either way)
    try {
      const Frame f = ctx.plane(support);
      const Vec3 m = f.normal();
      const double dot = n[0] * m[0] + n[1] * m[1] + n[2] * m[2];
      const double off = (now.origin[0] - f.origin[0]) * m[0] + (now.origin[1] - f.origin[1]) * m[1] + (now.origin[2] - f.origin[2]) * m[2];
      if (std::fabs(std::fabs(dot) - 1) > 1e-9) return std::optional<double>();
      if (flipped) *flipped = dot < 0;
      return std::optional<double>(off);
    } catch (const std::exception&) {
      return std::optional<double>();
    }
  };
  // Where it can stay linked: on the plane or face it was aligned to (with the offset asked for), or on its own support
  // still (a move or turn within it). Else fixed in the world.
  json plane;
  json own = sk->plane.contains("support") ? sk->plane["support"] : sk->plane;
  if (own.is_object()) own.erase("frame");
  if (own.is_object() && own.contains("face")) own["frame"] = sk->frame.to_json();  // a face support keeps following it from here
  bool flipped = false;
  const bool toPlane = inputs.value("to", std::string("plane")) == "plane" && inputs.contains("to_plane");
  if (const auto off = toPlane ? on(inputs["to_plane"], &flipped) : std::nullopt; off) {
    plane = {{"support", inputs["to_plane"]}};
    const double asked = inputs.contains("offset") ? ctx.length(inputs, "offset") : 0.0;
    if (std::fabs(*off - asked) < 1e-6 && std::fabs(asked) > 1e-12) plane["offset"] = inputs["offset"];
    else if (std::fabs(*off) > 1e-6) plane["offset"] = *off;
  } else if (const auto own_off = own.is_object() && !own.empty() ? on(own, &flipped) : std::nullopt; own_off && std::fabs(*own_off) < 1e-6) {
    plane = {{"support", own}};
  } else {
    plane = {{"origin", now.origin}, {"normal", n}, {"x", now.x}};
  }
  if (plane.contains("support")) {
    plane["origin"] = {{"world", now.origin}};
    plane["x"] = {{"world", now.x}};
    if (flipped) plane["flip"] = true;
  }
  plane["frame"] = ctx.plane(plane).to_json();
  return plane_as_made(*sk, std::move(plane));
}

json plane_as_made(const SketchItem& sketch, json plane) {
  if (sketch.moved.is_identity(1e-12) || !plane.is_object()) return plane;
  const Mat4 back = sketch.moved.inverse();
  auto point = [&](json& p) { if (p.is_array() && p.size() == 3) p = back.apply(p.get<Vec3>()); };
  auto dir = [&](json& d) { if (d.is_array() && d.size() == 3) d = back.apply_dir(d.get<Vec3>()); };
  std::function<void(json&)> place = [&](json& p) {
    if (!p.is_object()) return;
    if (p.contains("frame")) p["frame"] = Frame::from_json(p["frame"]).transformed(back).to_json();
    if (p.contains("normal")) {
      dir(p["normal"]);
      if (p.contains("origin")) point(p["origin"]);
      if (p.contains("x")) dir(p["x"]);
    }
    if (p.contains("origin") && p["origin"].is_object() && p["origin"].contains("world")) point(p["origin"]["world"]);
    if (p.contains("x") && p["x"].is_object() && p["x"].contains("world")) dir(p["x"]["world"]);
    if (!p.contains("support")) return;
    json& support = p["support"];  // resolved again where the sketch is made: a world plane goes in as the frame picked
    if (support.is_object() && support.contains("base") && support["base"].is_string())
      support = {{"frame", base_frame(support["base"].get<std::string>()).transformed(back).to_json()}};
    else
      place(support);
  };
  place(plane);
  return plane;
}

json make_ref(const Document& doc, const Scene& scene, const Ref& ref) {
  json j = ref.to_json();
  if (ref.kind == Ref::Kind::Body || ref.kind == Ref::Kind::Point) return j;
  const TopoDS_Shape body = node_world_shape(doc, scene, ref.body);
  j["hint"] = ref_hint(body, subshape(body, ref.kind, ref.index));
  return j;
}

json hint_refs(const Document& doc, const Scene& scene, json inputs) {
  std::function<void(json&)> walk = [&](json& j) {
    if (j.is_array()) {
      for (auto& v : j) walk(v);
    } else if (j.is_object()) {
      if (j.contains("fit")) return;  // a fitted reference: its points are kept as given (fit_refs.cpp digests them)
      if (j.contains("body") && j.contains("kind") && j["kind"].is_string() && !j.contains("hint") && !j.contains("select")) {
        try {
          const Ref r = Ref::from_json(j);
          if (r.kind == Ref::Kind::Face || r.kind == Ref::Kind::Edge || r.kind == Ref::Kind::Vertex) j = make_ref(doc, scene, r);
        } catch (const std::exception&) {  // a stale reference: the feature reports it
        }
        return;
      }
      for (auto& [k, v] : j.items()) walk(v);
    }
  };
  walk(inputs);
  return inputs;
}

}  // namespace opad::design
