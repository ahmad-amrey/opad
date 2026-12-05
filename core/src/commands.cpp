#include "opad/commands.hpp"

#include <OSD_Parallel.hxx>
#include <Standard_Failure.hxx>

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <set>

#include "opad/assets.hpp"
#include "opad/cache.hpp"
#include "opad/canvas.hpp"
#include "opad/diff.hpp"
#include "opad/doc_size.hpp"
#include "opad/explode.hpp"
#include "opad/inspect.hpp"
#include "opad/mesh.hpp"
#include "opad/render.hpp"
#include "opad/scene.hpp"
#include "opad/design/feature.hpp"
#include "opad/design/dimensions.hpp"
#include "opad/checks.hpp"
#include "opad/step_io.hpp"
#include "opad/drawing_io.hpp"
#include "opad/drawing/display.hpp"
#include "opad/drawing/projection.hpp"
#include "opad/drawing/sheet.hpp"
#include "opad/kicad_pcb.hpp"
#include "opad/point_cloud.hpp"
#include "opad/sim/picture.hpp"

namespace opad::commands {

void register_design_commands(const std::function<void(const CommandInfo&, Handler)>& add);  // design/commands_design.cpp
void register_agent_commands(const std::function<void(const CommandInfo&, Handler)>& add);
void register_sheet_commands(const std::function<void(const CommandInfo&, Handler)>& add);  // drawing/sheet_commands.cpp
void register_sim_commands(const std::function<void(const CommandInfo&, Handler)>& add);    // sim/commands_sim.cpp
}  // namespace opad::commands
namespace opad::cloud {
void register_cloud_commands(const std::function<void(const commands::CommandInfo&, commands::Handler)>& add);  // cloud/commands_cloud.cpp
}  // namespace opad::cloud
namespace opad::commands {

namespace {

// A kernel exception that reached a command, in words (mcp-eval 2026-10-06): what failed and what to try, not the kernel's
// own text ("TopOpeBRepDS_DataStructure::Point").
std::string kernel_text(const std::string& what) {
  return what + ": the modelling kernel could not compute this for these references or values (shapes that only touch, run along "
                "each other, or a size too large for the geometry); check the references are current and try other picks or sizes";
}

struct Registry {
  std::vector<CommandInfo> infos;
  std::map<std::string, Handler> handlers;
  std::map<std::string, ExportFn> exporters;
  std::recursive_mutex mu;
};

Registry& raw_registry() {
  static Registry r;
  return r;
}

void register_builtins();

Registry& registry() {
  static std::once_flag once;
  std::call_once(once, register_builtins);
  return raw_registry();
}

std::vector<std::string> str_list(const json& v) {
  std::vector<std::string> out;
  if (v.is_null()) return out;
  if (v.is_string()) {
    std::string s = v.get<std::string>();
    size_t start = 0;
    while (start <= s.size()) {
      size_t comma = s.find(',', start);
      std::string item = s.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
      while (!item.empty() && item.front() == ' ') item.erase(item.begin());
      while (!item.empty() && item.back() == ' ') item.pop_back();
      if (!item.empty()) out.push_back(item);
      if (comma == std::string::npos) break;
      start = comma + 1;
    }
    return out;
  }
  if (v.is_array())
    for (const auto& e : v) out.push_back(e.get<std::string>());
  return out;
}

Document& need(Document* d) {
  if (!d) throw Error("this command needs a document: pass \"doc\"");
  return *d;
}

// A file OPAD reads but does not write as a document (STEP, STL, DXF, ...): commands see it read-only.
bool is_foreign_path(const std::filesystem::path& p) {
  std::string e = p.extension().string();
  std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return std::tolower(c); });
  const auto& known = importable_extensions();
  return std::find(known.begin(), known.end(), e) != known.end();
}

}  // namespace

json page_list(json items, const json& a) {
  if (!a.contains("offset") && !a.contains("limit")) return items;
  const size_t total = items.size();
  const size_t offset = std::min(total, size_t(std::max(0, a.value("offset", 0))));
  const size_t limit = a.contains("limit") ? size_t(std::max(1, a["limit"].get<int>())) : total;
  const size_t end = std::min(total, offset + limit);
  json page = json::array();
  for (size_t i = offset; i < end; ++i) page.push_back(std::move(items[i]));
  return {{"items", std::move(page)}, {"total", total}, {"offset", offset}, {"next_offset", end < total ? json(end) : json(nullptr)}};
}

// The screenshot options render and viewport_image share (TODO 10 B9), all off unless asked for.
void apply_picture_options(RenderOptions& o, const json& a) {
  o.edge_lines = a.value("edge_lines", false);
  const std::string shading = a.value("shading", "flat");
  if (shading != "flat" && shading != "smooth") throw Error("shading is flat or smooth");
  o.smooth = shading == "smooth";
  for (const auto& r : a.value("highlight", json::array())) {
    const Ref ref = Ref::from_json(r);
    if (ref.kind != Ref::Kind::Face && ref.kind != Ref::Kind::Edge && ref.kind != Ref::Kind::Center) throw Error("highlight takes faces and edges");
    o.highlight.push_back(ref);
  }
  static const std::set<std::string> presets = {"iso", "top", "bottom", "front", "back", "left", "right", "iso-back"};
  for (const auto& v : str_list(a.value("views", json()))) {
    if (!presets.count(v)) throw Error("views are iso, top, bottom, front, back, left, right or iso-back, not " + v);
    o.views.push_back(v);
  }
  if (o.views.size() > 9) throw Error("at most 9 views in one image");
  o.cloud_color = a.value("cloud_color", std::string());
  if (o.cloud_color == "own") o.cloud_color.clear();
  if (!o.cloud_color.empty() && o.cloud_color != "height") throw Error("cloud_color is own or height");
  if (a.contains("height_plane") && !a["height_plane"].is_null()) {
    if (o.cloud_color.empty()) o.cloud_color = "height";
    o.height_plane = a["height_plane"];
  }
}

namespace {

RenderOptions render_options(const json& a) {
  RenderOptions o;
  o.width = a.value("width", 1280);
  o.height = a.value("height", 720);
  if (a.contains("size") && a["size"].is_string()) {
    int w = 0, h = 0;
    if (std::sscanf(a["size"].get<std::string>().c_str(), "%dx%d", &w, &h) == 2 && w > 0 && h > 0) { o.width = w; o.height = h; }
  }
  if (a.contains("view") && a["view"].is_string()) o.camera = Camera::preset(a["view"].get<std::string>());
  if (a.contains("camera") && a["camera"].is_object()) {
    o.camera = Camera::from_json(a["camera"]);
    o.fit = a.value("fit", !(o.camera.absolute || o.camera.scale > 0));
  }
  o.edges = a.value("edges", true);
  o.tolerance = a.value("tolerance", 0.2);
  o.select = str_list(a.value("select", json()));
  o.ignore_visibility = a.value("ignore_visibility", false);
  if (a.contains("background") && a["background"].is_array() && a["background"].size() == 3)
    o.background = {a["background"][0].get<float>(), a["background"][1].get<float>(), a["background"][2].get<float>()};
  o.supersample = a.value("supersample", 2);
  apply_picture_options(o, a);
  return o;
}

json op_with_target(const std::string& type, const json& a) {
  json op;
  op["op"] = type;
  op["target"] = a.at("target");
  return op;
}

// `target`, or a `targets` array (TODO 10 B15). Several targets are several ops of the same kind, so the op format,
// replay and merges stay as they are.
std::vector<json> targets_of(const std::string& command, const json& a) {
  if (!a.contains("targets")) return {a.at("target")};
  if (a.contains("target")) throw Error(command + ": give target or targets, not both");
  const json& t = a["targets"];
  if (!t.is_array() || t.empty()) throw Error(command + ": targets must be a non-empty array of node ids");
  std::vector<json> out;
  for (const auto& id : t) {
    if (!id.is_string()) throw Error(command + ": targets must be node id strings, got " + id.dump());
    if (std::find(out.begin(), out.end(), id) == out.end()) out.push_back(id);
  }
  return out;
}

// A drawing layer's fields (appearance `layer`, an entry of a view's display.layers) as the readers take them: each of its
// own type or null (removes it); keys of a newer build pass. Checked where they come in, not on load, so a file stays open.
void check_layer_fields(const json& f, const std::string& what) {
  if (!f.is_object()) throw Error(what + " must be an object");
  auto numbers = [](const json& v, size_t n) {
    return v.is_array() && (!n || v.size() == n) && std::all_of(v.begin(), v.end(), [](const json& x) { return x.is_number(); });
  };
  for (const auto& [key, v] : f.items()) {
    if (v.is_null()) continue;
    const bool ok = key == "on" || key == "off" || key == "frozen" || key == "locked" || key == "plot" ? v.is_boolean()
                    : key == "lineweight" || key == "scale" ? v.is_number()
                    : key == "linetype" || key == "name"    ? v.is_string()
                    : key == "pattern"                      ? numbers(v, 0)
                    : key == "color"                        ? numbers(v, 3)
                                                            : true;
    if (!ok) throw Error(what + ": " + key + " has the wrong type (" + v.dump() + ")");
  }
}

// Appends one op per target: `make(target, index, count)` builds it. The result keeps "id" (the first op) and lists
// every op in "ids" when there are several.
json append_per_target(Document& doc, const std::string& command, const json& a, const std::function<json(const json&, size_t, size_t)>& make) {
  const std::vector<json> targets = targets_of(command, a);
  json j;
  json ids = json::array();
  for (size_t i = 0; i < targets.size(); ++i) {
    json op = {{"op", command}, {"target", targets[i]}};  // the field order of the single-target form
    const json fields = make(targets[i], i, targets.size());
    for (const auto& [k, v] : fields.items()) op[k] = v;
    ids.push_back(doc.append(op, a.value("by", "")).id);
  }
  j["id"] = ids.front();
  if (a.contains("targets")) j["ids"] = ids;
  return j;
}

// TODO 11 UI-37: a locked node, or one under a locked component, is not moved (a transform, a reparent): refused naming
// it and what holds the lock before anything is appended.
void refuse_locked(const Document& doc, const std::vector<json>& targets, const char* what) {
  if (!design::has_locks(doc)) return;
  const Scene s = resolve(doc);
  for (const auto& t : targets)
    if (const Node* n = t.is_string() ? s.node(t.get<std::string>()) : nullptr)
      if (const Node* holder = s.lock_holder(n->id)) throw LockedError(n->name, holder->name, what);
}

KicadOptions kicad_options(const json& a) {
  KicadOptions o;
  for (const auto& dir : str_list(a.value("model_dirs", json()))) o.model_dirs.push_back(path_from_utf8(dir));
  o.components = a.value("components", true);
  o.dnp = a.value("dnp", true);
  o.vias = a.value("vias", false);
  o.placeholder_height = a.value("placeholder_height", 1.0);
  o.origin = a.value("origin", "auto");
  if (o.origin != "auto" && o.origin != "center" && o.origin != "page") throw Error("origin is auto, center or page");
  if (a.contains("kicad_cli")) {  // KiCad's own export, with what it is asked to add
    o.kicad_cli = true;
    for (const auto& x : str_list(a["kicad_cli"]))
      if (x == "tracks") o.tracks = true;
      else if (x == "pads") o.pads = true;
      else if (x == "silkscreen") o.silkscreen = true;
      else if (x != "none") throw Error("kicad_cli takes tracks, pads, silkscreen or none");
  }
  return o;
}

// Linked assets as the CLI reads them: the document's project, or every path with trust_assets.
AssetOptions asset_options(const json& a) {
  AssetOptions o;
  o.trust_all = a.value("trust_assets", false);
  o.kicad.model_dirs = kicad_options(a).model_dirs;
  o.derive = derive_asset;  // a board read through kicad-cli: its STEP made again when missing or synced
  return o;
}

std::string import_arg(const json& a) { return a.value("import", ""); }

// The folders of the document's linked files found where their relative paths put them (beside the document as recorded,
// never a network path): what a read-only command may read without asking.
std::vector<std::filesystem::path> relative_asset_folders(const Document& doc) {
  std::vector<std::filesystem::path> out;
  if (doc.path.empty()) return out;
  try {
    for (const auto& a : asset_status(doc)) {
      if (a.state != "untrusted" || a.file.empty() || a.path.empty()) continue;
      const std::filesystem::path recorded = path_from_utf8(a.path);
      if (recorded.is_absolute() || network_path(a.file)) continue;
      std::error_code ec;
      const auto expected = std::filesystem::weakly_canonical(doc.path.parent_path() / recorded, ec);
      if (ec || !std::filesystem::equivalent(expected, a.file, ec) || ec) continue;
      out.push_back(a.file.parent_path());
    }
  } catch (const std::exception&) {
  }
  return out;
}

void register_builtins() {
  auto& r = raw_registry();
  auto reg = [&](const char* name, const char* desc, json args, bool mutates, Handler h) {
    r.infos.push_back({name, desc, std::move(args), mutates});
    r.handlers[name] = std::move(h);
  };

  reg("version", "OPAD version", json::object(), false, [](Document*, const json&) {
    json j;
    j["version"] = version_string();
    j["build"] = build_number();
    j["commit"] = build_commit();
    j["format"] = kFormatVersion;
    return j;
  });

  reg("commands", "List every command with its arguments (the MCP adapter maps these 1:1)", json::object(), false,
      [](Document*, const json&) {
        json out = json::array();
        for (const auto& c : list()) out.push_back({{"name", c.name}, {"description", c.description}, {"args", c.args}, {"mutates", c.mutates}});
        return out;
      });

  reg("new", "Create an empty document", {{"doc", "path - .opad file to create"}, {"units", "string - mm (default)"}}, true,
      [](Document*, const json& a) {
        Document d = Document::create(a.value("units", "mm"));
        d.save_as(path_from_utf8(a.at("doc").get<std::string>()));
        json j;
        j["doc"] = d.path.string();
        j["uuid"] = d.header.uuid;
        return j;
      });

  reg("info", "Header, units, op count, bodies, bounding box", {{"doc", "path - .opad or .step"}}, false,
      [](Document* d, const json&) { return document_info(need(d), resolve(need(d))); });

  reg("ops", "The op log, optionally filtered; offset/limit page it",
      {{"doc", "path"}, {"type", "string|array - op types to include"}, {"since", "uuid - only ops after this op"},
       {"live_only", "bool - drop tombstoned ops"}, {"target", "uuid - only ops touching this node/op"},
       {"offset", "int - first op of the page (default 0)"}, {"limit", "int - ops per page (default all)"},
       {"detail", {{"type", "string"}, {"enum", {"full", "compact"}}, {"description", "compact: id, op, name, target, state"}}}},
      false, [](Document* d, const json& a) {
        Document& doc = need(d);
        Scene s = resolve(doc);
        std::vector<std::string> types = str_list(a.value("type", json()));
        std::string since = a.value("since", ""), target = a.value("target", "");
        bool live_only = a.value("live_only", false);
        bool started = since.empty();
        json out = json::array();
        for (const auto& o : doc.ops) {
          if (!started) { if (o.id == since) started = true; continue; }
          if (!types.empty() && std::find(types.begin(), types.end(), o.type) == types.end()) continue;
          bool deleted = std::find(s.deleted_ops.begin(), s.deleted_ops.end(), o.id) != s.deleted_ops.end();
          if (live_only && deleted) continue;
          if (!target.empty()) {
            bool hit = o.data.value("target", "") == target;
            if (!hit && o.data.contains("anchor")) hit = o.data["anchor"].dump().find(target) != std::string::npos;
            if (!hit && o.data.contains("refs")) hit = o.data["refs"].dump().find(target) != std::string::npos;
            if (!hit && o.type == "import") hit = o.data.dump().find(target) != std::string::npos;
            if (!hit) continue;
          }
          if (a.value("detail", "full") == "compact") {
            json j = {{"id", o.id}, {"op", o.type}, {"state", deleted ? "deleted" : "live"}};
            if (const auto name = o.data.find("name"); name != o.data.end() && name->is_string()) j["name"] = *name;
            if (const auto t = o.data.find("target"); t != o.data.end() && t->is_string()) j["target"] = *t;
            out.push_back(std::move(j));
            continue;
          }
          json j = o.data;
          if (deleted) j["deleted"] = true;
          out.push_back(j);
        }
        return page_list(std::move(out), a);
      });

  // Paged (an agent's reply stays small on a 76-part board): node lists that component's children instead of the roots,
  // offset/limit take a page of them; total and next_offset say what is left. Without them, the whole hierarchy as before.
  reg("tree", "Component/body hierarchy. Large assemblies: page it with limit (and offset; next_offset when more follow) and drill into a component with node; depth limits nesting (children_count below it)",
      {{"doc", "path"}, {"depth", "int - max depth (default unlimited)"}, {"node", "uuid - list this component's children instead of the roots"},
       {"offset", "int - first item of the page (default 0)"}, {"limit", "int - items per page (default all)"}},
      false, [](Document* d, const json& a) {
        Scene s = resolve(need(d));
        json j;
        std::vector<std::string> level = s.roots;
        if (a.contains("node")) {
          const Node* n = s.node(a.at("node").get<std::string>());
          if (!n) throw Error("tree: no node " + a.at("node").get<std::string>());
          if (n->kind != Node::Kind::Component) throw Error("tree: " + n->name + " is a body, not a component: it has no children");
          level = n->children;
          j["node"] = n->id;
        }
        const bool paged = a.contains("offset") || a.contains("limit") || a.contains("node");
        if (!paged) {
          j["roots"] = s.tree_json(a.value("depth", -1));
        } else {
          const size_t offset = std::min(level.size(), size_t(std::max(0, a.value("offset", 0))));
          const size_t limit = a.contains("limit") ? size_t(std::max(1, a["limit"].get<int>())) : level.size();
          const std::vector<std::string> page(level.begin() + long(offset), level.begin() + long(std::min(level.size(), offset + limit)));
          j["roots"] = s.tree_json(a.value("depth", -1), &page);
          j["offset"] = offset;
          j["total"] = level.size();
          j["next_offset"] = offset + page.size() < level.size() ? json(offset + page.size()) : json(nullptr);
        }
        json unresolved = json::array();
        for (const auto& u : s.unresolved) unresolved.push_back({{"op", u.op_id}, {"type", u.op_type}, {"reason", u.reason}});
        j["unresolved"] = unresolved;
        return j;
      });

  reg("inspect", "Type, bbox, area/volume, normal, adjacent entities of a reference",
      {{"doc", "path"}, {"ref", "string - uuid | uuid/face/N | uuid/edge/N | uuid/vertex/N | point/x,y,z"}, {"refs", "array - several refs"}},
      false, [](Document* d, const json& a) {
        Document& doc = need(d);
        Scene s = resolve(doc);
        if (a.contains("refs")) {
          json out = json::array();
          for (const auto& r : str_list(a["refs"])) out.push_back(inspect_ref(doc, s, Ref::parse(r)));
          return out;
        }
        if (!a.contains("ref")) throw Error("inspect: pass \"ref\" or \"refs\"");
        return inspect_ref(doc, s, Ref::from_json(a["ref"]));
      });

  reg("properties", "Properties panel data for a node", {{"doc", "path"}, {"node", "uuid"}}, false,
      [](Document* d, const json& a) { return node_properties(need(d), resolve(need(d)), a.at("node").get<std::string>()); });

  reg("annotations", "List open annotations. Review ai_agent notes first as user design requests; inspect their anchors before acting. Drawing coordinates are in plane mm.", {{"doc", "path"}, {"by", "string - filter annotations by author"}, {"style", "ok|warning|issue|note|ai_agent"}, {"id", "string - fetch one annotation including drawing and comments"}, {"offset", "int"}, {"limit", "int"}}, false,
      [](Document* d, const json& a) {
        Scene s = resolve(need(d));
        std::string by = a.value("by", "");
        json ann = json::array(), meas = json::array(), sec = json::array(), views = json::array();
        size_t total=0;
        const size_t offset=std::max(0,a.value("offset",0)), limit=std::clamp(a.value("limit",25),1,100);
        for (const auto& x : s.annotations) {
          if (!by.empty() && x.by != by) continue;
          if (a.contains("style") && x.style!=a.at("style").get<std::string>()) continue;
          if (a.contains("id") && x.id!=a.at("id").get<std::string>()) continue;
          if (total++<offset || ann.size()>=limit) continue;
          ann.push_back({{"id", x.id}, {"anchor", x.anchor.str()}, {"text", x.text}, {"style", x.style}, {"by", x.by}, {"ts", x.ts}, {"unresolved", x.unresolved}, {"comments", x.comments}});
          if (!x.drawing.is_null()) ann.back()["drawing"]=x.drawing;
          if (const auto* node=s.node(x.anchor.body)) ann.back()["target"]={{"id",node->id},{"name",node->name},{"body_key",node->body_key}};
        }
        for (const auto& m : s.measurements) {
          json refs = json::array();
          for (const auto& r : m.refs) refs.push_back(r.str());
          meas.push_back({{"id", m.id}, {"kind", m.kind}, {"refs", refs}, {"result", m.result}, {"by", m.by}, {"ts", m.ts}, {"unresolved", m.unresolved}});
        }
        for (const auto& p : s.sections)
          sec.push_back({{"id", p.id}, {"name", p.name}, {"origin", {p.origin[0], p.origin[1], p.origin[2]}}, {"normal", {p.normal[0], p.normal[1], p.normal[2]}}, {"enabled", p.enabled}});
        for (const auto& v : s.views) {
          views.push_back({{"id", v.id}, {"name", v.name}, {"camera", v.camera}});
          if (!v.explode.is_null()) views.back()["explode"] = v.explode;
          if (!v.display.is_null()) views.back()["display"] = v.display;
          if (v.home) views.back()["home"] = true;
        }
        json j;
        j["annotations"] = ann;
        j["total"]=total;
        j["next_offset"]=offset+ann.size()<total ? json(offset+ann.size()) : json(nullptr);
        j["measurements"] = meas;
        j["sections"] = sec;
        j["views"] = views;
        return j;
      });

  reg("measure", "Distance (minimum, centre to centre or maximum), angle, radius, bbox, area, or an edge's length / a face's area and perimeter; optionally pinned as a measurement op. A read unless pinned; queries measures several at once. A component stands for all its bodies; bodies 0 mm apart say contact: touching or intersecting (overlap_volume_mm3)",
      {{"doc", "path"}, {"kind", "distance|angle|radius|bbox|area|length"}, {"refs", "array - references"},
       {"mode", "min|center|max - distance only: the shortest (default), between the centres, or the largest"},
       {"at", "[x,y,z] - area: where one drawing object was clicked (the part of it whose cell is measured)"},
       {"queries", "array - several measurements [{kind, refs, mode, at}], answered in order as results (a failed one carries error)"},
       {"pin", "bool - append a measurement op (each, with queries)"}, {"explode", "uuid|object - measure in an exploded view: a view op id or an explode spec"}, {"by", "string"}},
      true, [](Document* d, const json& a) {
        Document& doc = need(d);
        Scene s = resolve(doc);  // once for every query (gap log #4)
        if (a.contains("explode")) {
          if (a.value("pin", false)) throw Error("measure: pinned measurements use the assembled model; pin without explode");
          s = exploded_scene(doc, s, a["explode"]);
        }
        auto one = [&](const std::string& kind, const json& refArgs, const std::string& mode, const json& at) {
          std::vector<Ref> refs;
          for (const auto& r : str_list(refArgs)) refs.push_back(Ref::parse(r));
          json res;
          if (kind == "distance") {
            if (refs.size() != 2) throw Error("distance needs exactly two refs");
            if (mode == "center") res = measure_center_distance(doc, s, refs[0], refs[1]);
            else if (mode == "max") res = measure_max_distance(doc, s, refs[0], refs[1]);
            else if (mode == "min" || mode.empty()) res = measure_distance(doc, s, refs[0], refs[1]);
            else throw Error("unknown distance mode: " + mode + " (min, center, max)");
          } else if (kind == "angle") {
            if (refs.size() != 2) throw Error("angle needs exactly two refs");
            res = measure_angle(doc, s, refs[0], refs[1]);
          } else if (kind == "radius" || kind == "diameter") {
            if (refs.size() != 1) throw Error("radius needs exactly one ref");
            res = measure_radius(doc, s, refs[0]);
          } else if (kind == "bbox") {
            res = measure_bbox(doc, s, refs);
          } else if (kind == "area") {
            res = measure_area(doc, s, refs, {}, at.is_array() ? std::optional(at.get<Vec3>()) : std::nullopt);
          } else if (kind == "length") {
            if (refs.size() != 1) throw Error("length needs exactly one ref");
            res = measure_length(doc, s, refs[0]);
          } else {
            throw Error("unknown measurement kind: " + kind);
          }
          if (a.value("pin", false)) {
            json op;
            op["op"] = "measurement";
            op["kind"] = kind;
            json rj = json::array();
            for (const auto& r : refs) rj.push_back(r.to_json());
            op["refs"] = rj;
            op["result"] = res;
            res["pinned_op"] = doc.append(op, a.value("by", "")).id;
          }
          return res;
        };
        if (!a.contains("queries")) {
          if (!a.contains("refs")) throw Error("measure: pass refs (with kind) or queries");
          return one(a.value("kind", "distance"), a["refs"], a.value("mode", ""), a.value("at", json()));
        }
        json results = json::array();
        for (const auto& q : a["queries"]) {
          const std::string kind = q.value("kind", "distance");
          try {
            results.push_back(one(kind, q.value("refs", json()), q.value("mode", a.value("mode", "")), q.value("at", json())));
          } catch (const Standard_Failure&) {
            results.push_back({{"kind", kind}, {"refs", q.value("refs", json())}, {"error", kernel_text(kind + " measurement")}});
          } catch (const std::exception& e) {
            results.push_back({{"kind", kind}, {"refs", q.value("refs", json())}, {"error", e.what()}});
          }
        }
        return json{{"results", results}};
      });

  reg("append", "Validate and append one op or a list of ops", {{"doc", "path"}, {"op", "object - the op"}, {"ops", "array - several ops"}, {"by", "string - author"}},
      true, [](Document* d, const json& a) {
        Document& doc = need(d);
        json ids = json::array();
        if (a.contains("ops")) for (const auto& o : a["ops"]) ids.push_back(doc.append(o, a.value("by", "")).id);
        if (a.contains("op")) ids.push_back(doc.append(a["op"], a.value("by", "")).id);
        if (ids.empty()) throw Error("append: pass \"op\" or \"ops\"");
        json j;
        j["appended"] = ids;
        return j;
      });

  reg("import", "Import STEP, IGES, Parasolid (X_T, X_B), BREP, STL, 3MF, OBJ, PLY, glTF, VRML, DXF, DWG (converter), SVG, a KiCad board, a picture or a point cloud (PLY without faces, XYZ, PTS, CSV, E57, LAS) into the document",
      {{"doc", "path"}, {"file", "path - .step/.iges/.x_t/.x_b/.brep/.stl/.3mf/.obj/.ply/.gltf/.glb/.wrl/.dxf/.dwg/.svg/.kicad_pcb/.png/.jpg/.xyz/.pts/.csv/.e57/.las"}, {"by", "string"}, {"parent", "uuid - component to import under"}, {"heal", "bool - default true"},
       {"placement", "[16] - drawings and boards: where the file's XY plane and origin go (row-major 4x4, mm)"}, {"plane", "object - drawings: place on this plane instead, {\"base\":\"xz\"} or {\"face\":ref}, its origin at the plane's"},
       {"center", "bool - drawings: centre the drawing on its origin (default false)"},
       {"width", "number - pictures: mm"},
       {"model_dirs", "string|array - KiCad: model folders"}, {"components", "bool - KiCad: models (default true)"}, {"dnp", "bool - KiCad: do-not-populate parts"},
       {"vias", "bool - KiCad (default false)"}, {"placeholder_height", "number - KiCad: missing-model box, mm"}, {"origin", "auto|center|page - KiCad"},
       {"kicad_cli", "string|array - KiCad: via kicad-cli, adding tracks,pads,silkscreen or none"},
       {"scale", "number - point clouds: mm per file unit (default: E57 and LAS metres, the rest mm)"}, {"up", "z|y - point clouds: the file's up axis (default z)"},
       {"link", "bool - link the file (read from it on open, never stored; see asset)"}},
      true, [](Document* d, const json& a) {
        ImportOptions o;
        o.author = a.value("by", "");
        o.parent = a.value("parent", "");
        o.heal = a.value("heal", true);
        o.kicad = kicad_options(a);
        o.cloud_scale = a.value("scale", 0.0);
        o.up_axis = a.value("up", std::string());
        if (a.contains("placement")) o.placement = Mat4::from_json(a["placement"]);
        if (a.contains("plane")) {  // resolved now, stored as the placement: replay never needs the plane again
          const Frame f = design::resolve_plane(need(d), resolve(need(d)), a["plane"]);
          const Vec3 n = f.normal();
          Mat4 m;
          for (int r = 0; r < 3; ++r) { m.at(r, 0) = f.x[r]; m.at(r, 1) = f.y[r]; m.at(r, 2) = n[r]; m.at(r, 3) = f.origin[r]; }
          o.placement = m * o.placement;
          o.canvas["plane"] = f.to_json();  // a picture's place is given in it
        }
        if (a.contains("width")) o.canvas["width"] = a["width"].get<double>();
        o.center_drawing = a.value("center", false);
        const auto file = path_from_utf8(a.at("file").get<std::string>());
        return (a.value("link", false) ? link_file(need(d), file, o) : import_file(need(d), file, o)).to_json();
      });

  reg("asset", "Linked files (import link=true): status, or sync (read the changed file), embed (editable copy), pack (copy into assets/), git recover or lfs track",
      {{"doc", "path"}, {"action", "status|sync|embed|pack|recover|lfs"}, {"import", "uuid - its import (default: the only one)"}, {"file", "path - sync: the moved file"},
       {"by", "string"}},
      true, [](Document* d, const json& a) {
        Document& doc = need(d);
        const std::string action = a.value("action", "status");
        const AssetOptions o = asset_options(a);
        if (action == "status") {
          json out = json::array();
          for (const auto& s : asset_status(doc, o)) out.push_back(s.to_json());
          return json{{"assets", out}};
        }
        if (action == "pack") return pack_asset(doc, import_arg(a), a.value("by", ""));
        if (action == "recover") {
          const auto file = recover_asset(doc, import_arg(a)).generic_u8string();
          return json{{"file", std::string(file.begin(), file.end())}};
        }
        if (action == "lfs") return track_asset_lfs(doc, import_arg(a));
        design::Plan plan = action == "sync" ? plan_asset_sync(doc, import_arg(a), o, a.contains("file") ? path_from_utf8(a["file"].get<std::string>()) : std::filesystem::path())
                          : action == "embed" ? plan_asset_embed(doc, import_arg(a))
                                              : throw Error("action is status, sync, embed, pack, recover or lfs");
        json report = plan.report;
        design::commit(doc, std::move(plan), a.value("by", ""));
        return report;
      });

  reg("kicad_models", "A KiCad board's 3D models, where each was found; download fetches missing KiCad library ones (CC-BY-SA) to the cache",
      {{"file", "path - .kicad_pcb"}, {"model_dirs", "string|array"}, {"dnp", "bool"}, {"download", "bool"}},
      false, [](Document*, const json& a) {
        const auto board = path_from_utf8(a.at("file").get<std::string>());
        const KicadOptions o = kicad_options(a);
        if (!a.value("download", false)) return kicad_models(board, o);
        const json fetched = kicad_download_models(board, o);
        json j = kicad_models(board, o);
        j["downloaded"] = fetched["downloaded"];
        j["failed"] = fetched["failed"];
        return j;
      });

  reg("kicad_sync_preview", "What re-reading a KiCad board changes in its import, per reference designator",
      {{"doc", "path"}, {"import", "uuid - default: the only one"}, {"file", "path - default: source beside doc"}},
      false, [](Document* d, const json& a) {
        return kicad_sync_preview(need(d), a.value("import", ""), a.contains("file") ? path_from_utf8(a["file"].get<std::string>()) : std::filesystem::path());
      });

  reg("import_brep", "Import a shape given as OCCT ASCII BREP text (build123d/CadQuery/OCP bridge)",
      {{"doc", "path"}, {"brep", "string - BREP text"}, {"file", "path - .brep file (alternative to brep)"}, {"name", "string"}, {"by", "string"}, {"parent", "uuid"}},
      true, [](Document* d, const json& a) {
        ImportOptions o;
        o.author = a.value("by", "");
        o.parent = a.value("parent", "");
        std::string text = a.value("brep", "");
        if (text.empty() && a.contains("file")) text = read_text_file(path_from_utf8(a["file"].get<std::string>()));
        if (text.empty()) throw Error("import_brep: pass \"brep\" text or \"file\"");
        return import_brep(need(d), text, a.value("name", "Body"), o).to_json();
      });

  reg("export", "Export selected objects (or everything) to step|obj|stl|3mf|ply|glb|dxf|svg|dwg|pdf|png, point clouds to ply|xyz|pts|csv|e57, or a plugin format (2D of solids: a hidden-line view; meshes: print placement)",
      {{"doc", "path"}, {"format", "step|obj|stl|3mf|glb|dxf|svg|dwg|pdf|png|ply|xyz|pts|csv|e57|..."}, {"out", "path"}, {"select", "array|csv - node uuids"}, {"schema", "AP214|AP242"},
       {"tolerance", "number - mesh deflection mm"}, {"ascii", "bool - STL text"}, {"per_body", "bool - STL one file per body"}, {"mtl", "bool - OBJ materials"},
       {"build_direction", "string - meshes: up from the bed, as validate print takes it; turned to +Z"},
       {"bed_face", "object - meshes: a face ref laid on the bed"},
       {"drop_to_bed", "bool - meshes: min Z = 0 (default on when turned)"},
       {"center_xy", "bool - meshes: centre at X = Y = 0"},
       {"view", "2D: front|top|iso|..."}, {"dir", "[x,y,z]"}, {"up", "[x,y,z]"}, {"hidden", "bool"}, {"tangent", "bool"}, {"decimals", "int"}, {"dpi", "int - PNG"}, {"sheet", "uuid|name|drawing:<name> - 2D: a sheet, or a drawing's"}, {"issue", "string - with sheet: as issued"}},
      false, [](Document* d, const json& a) {
        Document& doc = need(d);
        if (has_exporter(a.value("format", "step"))) return run_exporter(a.value("format", "step"), doc, a);
        return export_document(doc, resolve(doc), a);
      });

  reg("render", "Headless screenshot (PNG). views puts several fitted views in one labelled grid; edge_lines draws the model's edges; highlight tints faces and edges; shading smooth uses vertex normals; point clouds are drawn as points (cloud_color height: by height above a plane)",
      {{"doc", "path"}, {"out", "path - .png"}, {"view", "iso|top|bottom|front|back|left|right"}, {"camera", "object - {eye,target,up,projection,scale}"},
       {"width", "int"}, {"height", "int"}, {"select", "array|csv - node uuids"}, {"edges", "bool - silhouette outlines (default true)"}, {"background", "[r,g,b] 0..1"}, {"tolerance", "number"},
       {"views", "array|csv - e.g. iso,front,top,right: one labelled grid"}, {"edge_lines", "bool - the model's edges as lines"}, {"highlight", "array - face/edge references to tint"},
       {"shading", "flat|smooth"}, {"cloud_color", "own|height - point clouds in their own colours, or by height above a plane"},
       {"height_plane", "object - a plane input the heights are measured from (default: each cloud's own dominant plane)"},
       {"explode", "uuid|object - an exploded view: a view op id or an explode spec"},
       {"joints", "object - {joint: value}: the mechanism there"}, {"study", "object - {id, t | frame | mode, field (von_mises | displacement | failure_index | temperature | air_speed), streamlines, hide, ghost (body ids: left out, see-through), scale, max}: a study's frame or result map"}},
      false, [](Document* d, const json& a) {
        Document& doc = need(d);
        RenderOptions o = render_options(a);
        Scene scene = a.contains("explode") ? exploded_scene(doc, resolve(doc), a["explode"]) : resolve(doc);
        sim::Picture pic;
        const bool posed = a.contains("joints") || a.contains("study");
        if (posed) {
          pic = sim::picture(doc, std::move(scene), a, o);
          scene = std::move(pic.scene);
        }
        Image img = render_scene(doc, scene, o);
        if (pic.legend) draw_legend(img, pic.title, pic.lo, pic.hi, pic.unit);
        std::string out = a.value("out", "");
        if (out.empty()) throw Error("render: \"out\" path required");
        write_png(path_from_utf8(out), img);
        json j;
        j["out"] = out;
        j["width"] = img.width;
        j["height"] = img.height;
        if (posed && !pic.info.empty()) j["shown"] = pic.info;
        return j;
      });

  reg("project", "Hidden-line projection: typed 2D curves with source edge or face, kind and hidden flag; out .json (all curves) or .png",
      {{"doc", "path"}, {"view", "front|top|right|iso|..."}, {"dir", "[x,y,z]"}, {"up", "[x,y,z]"}, {"select", "array|csv - node uuids"},
       {"hide", "array|csv"}, {"quality", "auto|exact|draft|hybrid"}, {"hidden", "bool"}, {"tangent", "bool"}, {"silhouettes", "bool"},
       {"resolution", "int"}, {"tolerance", "number"}, {"curves", "bool"}, {"bezier", "bool"}, {"out", "path"}, {"width", "int"}, {"cache", "bool"}},
      false, [](Document* d, const json& a) {
        Document& doc = need(d);
        json spec = a;
        spec["nodes"] = str_list(a.value("select", json()));
        spec["hide"] = str_list(a.value("hide", json()));
        const auto view = drawing::ViewSpec::from_json(spec);
        const auto g = drawing::project(doc, resolve(doc), view, {}, a.value("cache", true));
        const double bezier = a.value("bezier", false) ? view.tolerance : 0;  // arcs, ellipses, splines as cubics too
        json j = g->to_json(a.value("curves", false), bezier);
        if (const std::string out = a.value("out", ""); !out.empty()) {
          const auto path = path_from_utf8(out);
          std::string ext = path.extension().string();
          std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return std::tolower(c); });
          const int width = std::clamp(a.value("width", 1600), 16, 8192);  // the height follows the view
          const double w = g->bounds[2] - g->bounds[0], h = g->bounds[3] - g->bounds[1];
          if (ext == ".png") write_png(path, drawing::preview_image(*g, width, std::clamp(static_cast<int>(width * (w > 0 ? h / w : 0.75)), 16, 8192)));
          else write_text_file(path, g->to_json(true, bezier).dump());
          j["out"] = out;
        }
        return j;
      });

  reg("diff", "What changed between two versions of a document: parameters, sketches (entities, constraints, dimensions), feature inputs "
      "before -> after, bodies added/removed/moved/geometry/renamed/appearance/reparented, notes, assets, how the histories relate, and the "
      "op-level lists; optionally a geometric diff image. A side is a file or git:REV[:path]; one side alone is compared with git:HEAD",
      {{"a", "path | git:REV | git:REV:path - the earlier version"}, {"b", "path | git:REV | git:REV:path - the later version"},
       {"metrics", "bool - volume, area and size of each body whose geometry changed"}, {"text", "bool - also the diff as text"},
       {"image", "path - optional .png"}, {"view", "string"}, {"width", "int"}, {"height", "int"}}, false,
      [](Document*, const json& a) {
        std::string as = a.value("a", ""), bs = a.value("b", "");
        if (bs.empty()) std::swap(as, bs);
        if (bs.empty()) throw Error("diff: name a version: a and b, or one document to compare with git:HEAD");
        if (as.empty()) as = "git:HEAD";
        // Both at once, in index mode: only bodies something looks at (metrics, the image) are ever parsed, nothing is hashed.
        Document versions[2];
        std::exception_ptr failed[2];
        OSD_Parallel::For(0, 2, [&](int i) {
          const std::string& spec = i ? bs : as;
          const std::string& other = i ? as : bs;
          try {
            std::filesystem::path file;
            std::string text = version_text(spec, other.rfind("git:", 0) == 0 ? std::filesystem::path() : path_from_utf8(other), &file);
            versions[i] = Document::parse_index(std::move(text), file);
          } catch (...) {
            failed[i] = std::current_exception();
          }
        });
        for (const auto& f : failed)
          if (f) std::rethrow_exception(f);
        const Document &da = versions[0], &db = versions[1];
        DiffOptions opt;
        opt.metrics = a.value("metrics", false);
        json j = semantic_diff(da, db, opt);
        j["a"] = as;
        j["b"] = bs;
        if (a.value("text", false)) j["text"] = diff_text(j);
        if (a.contains("image") && a["image"].is_string()) {
          RenderOptions o = render_options(a);
          write_png(a["image"].get<std::string>(), render_diff(da, db, o));
          j["image"] = a["image"];
        }
        return j;
      });

  reg("gc", "Remove body entries no live op references", {{"doc", "path"}}, true, [](Document* d, const json&) {
    json j;
    j["removed"] = need(d).gc();
    return j;
  });

  reg("size", "What makes the .opad big: bytes per op type and op, per body entry with its step and state (live, deleted, superseded, unreferenced, linked), what optimize saves, suggestions.",
      {{"doc", "path"}, {"limit", "int - rows each, biggest first (default 20, 0 = all)"}}, false,
      [](Document* d, const json& a) { return docsize::to_json(docsize::analyze(need(d)), a.value("limit", 20)); });

  reg("optimize", "Shrink the .opad file: remove body-store entries nothing uses (unreferenced: a deleted import's scan, undone or cancelled reads) and earlier results later changes replaced (superseded). The op log is not touched. deleted=true also drops the bodies of deleted steps (Restore then cannot bring them back). dry_run reports only. Says what each kind saves.",
      {{"doc", "path"}, {"unreferenced", "bool - default true"}, {"superseded", "bool - default true"}, {"deleted", "bool - default false"},
       {"dry_run", "bool - report what would go, change nothing"}},
      true, [](Document* d, const json& a) {
        docsize::Options o;
        o.unreferenced = a.value("unreferenced", true);
        o.superseded = a.value("superseded", true);
        o.deleted = a.value("deleted", false);
        return docsize::optimize(need(d), o, a.value("dry_run", false));
      });

  reg("mesh", "Tessellated geometry of bodies in world coordinates (for plugins and tools)",
      {{"doc", "path"}, {"select", "array|csv"}, {"tolerance", "number"}}, false, [](Document* d, const json& a) {
        Document& doc = need(d);
        Scene s = resolve(doc);
        double tol = a.value("tolerance", 0.1);
        json out = json::array();
        for (const auto& id : select_bodies(s, str_list(a.value("select", json())))) {
          const Node* n = s.node(id);
          if (n->body_missing) continue;
          Mesh m = tessellate_body(doc, n->body_key, tol);
          Mat4 w = s.world(id);
          json pos = json::array(), nrm = json::array();
          for (size_t i = 0; i + 2 < m.positions.size(); i += 3) {
            Vec3 p = w.apply({m.positions[i], m.positions[i + 1], m.positions[i + 2]});
            Vec3 dn = w.apply_dir({m.normals[i], m.normals[i + 1], m.normals[i + 2]});
            pos.push_back(p[0]); pos.push_back(p[1]); pos.push_back(p[2]);
            nrm.push_back(dn[0]); nrm.push_back(dn[1]); nrm.push_back(dn[2]);
          }
          json b;
          b["id"] = id;
          b["name"] = n->name;
          b["color"] = {n->color[0], n->color[1], n->color[2]};
          b["positions"] = pos;
          b["normals"] = nrm;
          b["indices"] = m.indices;
          out.push_back(b);
        }
        return out;
      });

  reg("annotate", "Add an anchored note or hand drawing. ai_agent notes are requests for the agent to review first.",
      {{"doc", "path"}, {"anchor", "string - reference"}, {"text", "string"}, {"style", "ok|warning|issue|note|ai_agent - default note"}, {"drawing", "object - plane and strokes"}, {"reply_to", "uuid"}, {"by", "string"}}, true, [](Document* d, const json& a) {
        json op;
        op["op"] = "annotation";
        op["anchor"] = Ref::from_json(a.at("anchor")).to_json();
        op["text"] = a.at("text");
        if (a.contains("style")) op["style"] = a["style"];
        if (a.contains("drawing")) op["drawing"] = a["drawing"];
        if (a.contains("reply_to")) {
          const auto* parent = need(d).find_op(a.at("reply_to").get<std::string>());
          if (!parent || parent->type != "annotation" || parent->data.contains("reply_to")) throw Error("comment parent must be a top-level annotation");
          op["reply_to"] = parent->id;
        }
        json j;
        j["id"] = need(d).append(op, a.value("by", "")).id;
        return j;
      });

  reg("delete_annotation", "Delete a note or hand drawing from the review UI and agent queue. Undo can restore it; append-only history remains.",
      {{"doc","path"},{"target","uuid - annotation op id"},{"by","string"}}, true, [](Document* d,const json& a) {
        auto& doc=need(d);const auto id=a.at("target").get<std::string>();const auto* target=doc.find_op(id);
        if(!target || target->type!="annotation") throw Error("delete_annotation: target must be an annotation");
        const auto& op=doc.append({{"op","delete"},{"target",id},{"reason","annotation_deleted"}},a.value("by",""));
        return json{{"id",op.id}};
      });

  reg("delete", "Tombstone an earlier op (annotation resolved, rename undone, import removed...)",
      {{"doc", "path"}, {"target", "uuid - op id"}, {"by", "string"}}, true, [](Document* d, const json& a) {
        // Through the design engine: tombstoning (or restoring) a sketch or feature changes what the later
        // features produce, and that is recomputed in the same step. Drawing records and part properties (and
        // edits of them) are never read by the features: no walk for those (the app deletes them on the UI thread).
        json op = op_with_target("delete", a);
        Document& doc = need(d);
        const Op* t = op["target"].is_string() ? doc.find_op(op["target"].get<std::string>()) : nullptr;
        while (t && (t->type == "delete" || t->type == "edit")) t = doc.find_op(t->data.value("target", ""));
        if (t && drawing::is_drawing_op(t->type)) return json{{"id", doc.append(op, a.value("by", "")).id}};
        op["id"] = new_uuid();
        json j = design::apply_ops(doc, {op}, a.value("by", ""));
        j["id"] = op["id"];
        return j;
      });

  reg("rename", "Rename a node, or several: with targets the name is numbered (\"Board screw {n}\" puts the number where {n} is; without {n} it is appended)",
      {{"doc", "path"}, {"target", "uuid"}, {"targets", "array of uuids - instead of target"}, {"name", "string"}}, true, [](Document* d, const json& a) {
    const std::string name = a.at("name").get<std::string>();
    return append_per_target(need(d), "rename", a, [&](const json&, size_t i, size_t n) {
      return json{{"name", a.contains("targets") ? design::numbered_name(name, i + 1, n) : name}};
    });
  });

  reg("appearance", "Set colour/opacity/visibility/lock of a node, or of several (targets)",
      {{"doc", "path"}, {"target", "uuid"}, {"targets", "array of uuids - instead of target"}, {"color", "[r,g,b]"}, {"opacity", "number"}, {"visible", "bool"}, {"locked", "bool"},
       {"layer", "object - drawing layer fields: off, frozen, plot, linetype, lineweight (mm); null removes one"},
       {"default_color", "bool - back to the imported colour (a drawing: none)"}}, true,
      [](Document* d, const json& a) {
        // Earlier builds read an appearance op only with one of their four fields: a change of the others alone carries
        // visible as it is.
        if (a.contains("layer")) check_layer_fields(a["layer"], "appearance: layer");
        const bool alone = (a.contains("layer") || a.contains("default_color")) && !a.contains("color") && !a.contains("opacity") && !a.contains("visible") && !a.contains("locked");
        const Scene shown = alone ? resolve(need(d)) : Scene{};
        return append_per_target(need(d), "appearance", a, [&](const json& target, size_t, size_t) {
          json op = json::object();
          for (const char* k : {"default_color", "color", "opacity", "visible", "locked", "layer"}) if (a.contains(k)) op[k] = a[k];
          if (alone) {
            const Node* n = shown.node(target.is_string() ? target.get<std::string>() : "");
            op["visible"] = n ? n->visible : true;
          }
          return op;
        });
      });

  reg("transform", "Set the local placement of a node", {{"doc", "path"}, {"target", "uuid"}, {"matrix", "[16] row-major"}}, true,
      [](Document* d, const json& a) {
        json op = op_with_target("transform", a);
        op["matrix"] = Mat4::from_json(a.at("matrix")).to_json();
        refuse_locked(need(d), {op["target"]}, "moving");
        json j;
        j["id"] = need(d).append(op, a.value("by", "")).id;
        return j;
      });

  reg("canvas", "Image canvas: info; place (set: x y its centre in its plane, width|height (both: stretched), angle deg); calibrate (points [a,b], distance); align "
      "(points [a,a_to,b,b_to]); flags (set: selectable display_through flip); replace (file); from_backdrop (sketch, images)",
      {{"doc", "path"}, {"action", "info|place|calibrate|align|flags|replace|from_backdrop"}, {"target", "uuid"}, {"set", "object"},
       {"points", {{"type", "array"}, {"items", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 3}, {"maxItems", 3}}}}}, {"distance", "number"},
       {"file", "path"}, {"sketch", "uuid"}, {"images", {{"type", "array"}, {"items", {{"type", "integer"}}}}}, {"by", "string"}},
      true, [](Document* d, const json& a) {
        Document& doc = need(d);
        const std::string action = a.value("action", "info"), by = a.value("by", "");
        auto describe = [](const Scene& s, const std::string& id) {
          const Node& n = canvas_node(s, id);
          const CanvasPlace p = canvas_place(s, id);
          const CanvasFlags f = CanvasFlags::of(n.canvas);
          json j = {{"canvas", id}, {"import", n.source_op}, {"name", n.name}, {"x", p.x}, {"y", p.y}, {"width", p.width}, {"height", p.height},
                    {"angle", p.angle * 180 / M_PI}, {"plane", p.plane.to_json()}, {"on_plane", p.on_plane}, {"body", {p.body_w, p.body_h}},
                    {"selectable", f.selectable}, {"display_through", f.through}, {"flip", {f.flip[0], f.flip[1]}}, {"opacity", n.opacity},
                    {"visible", n.visible}, {"locked", n.locked}};
          if (n.raster.contains("px")) j["px"] = n.raster["px"];
          if (p.stretched()) j["stretched"] = true;
          if (n.linked) j["linked"] = true;
          return j;
        };
        if (action == "from_backdrop") {
          std::vector<int> images;
          for (const auto& i : a.value("images", json::array())) images.push_back(i.get<int>());
          return design::commit(doc, plan_canvas_from_backdrop(doc, a.at("sketch").get<std::string>(), images), by);
        }
        const std::string id = a.at("target").get<std::string>();
        const Scene scene = resolve(doc);
        const Node& n = canvas_node(scene, id);
        if (action == "info") return describe(scene, id);
        if (action == "replace") {
          json report = design::commit(doc, plan_canvas_replace(doc, id, path_from_utf8(a.at("file").get<std::string>())), by);
          return report.update(describe(resolve(doc), id)), report;
        }
        const json set = a.value("set", json::object());
        auto point = [&](size_t i) { return a.at("points").at(i).get<Vec3>(); };
        if (action == "flags") {
          CanvasFlags f = CanvasFlags::of(n.canvas);
          if (set.contains("selectable")) f.selectable = set["selectable"].get<bool>();
          if (set.contains("display_through")) f.through = set["display_through"].get<bool>();
          if (set.contains("flip")) f.flip = {set["flip"].at(0).get<bool>(), set["flip"].at(1).get<bool>()};
          if (!f.plane.is_object()) f.plane = canvas_place(scene, id).plane.to_json();
          json j = describe(scene, id);
          j["id"] = doc.append(design::make_edit_op(n.source_op, {{"canvas", f.to_json()}}), by).id;
          return j.update(describe(resolve(doc), id)), j;
        }
        if (const Node* holder = scene.lock_holder(id)) throw LockedError(n.name, holder->name, "moving");  // or under a locked component (UI-37)
        Mat4 world;
        double residual = 0;
        if (action == "place") {
          CanvasPlace p = canvas_place(scene, id);
          if (set.contains("x")) p.x = set["x"].get<double>();
          if (set.contains("y")) p.y = set["y"].get<double>();
          if (set.contains("angle")) p.angle = set["angle"].get<double>() * M_PI / 180;
          const double ratio = p.height / p.width;  // alone, width or height keeps its proportions (a stretched canvas stays so)
          if (set.contains("width")) p.width = set["width"].get<double>(), p.height = set.contains("height") ? set["height"].get<double>() : p.width * ratio;
          else if (set.contains("height")) p.height = set["height"].get<double>(), p.width = p.height / ratio;
          world = canvas_world(p);
        } else if (action == "calibrate") {
          world = canvas_calibrate(scene.world(id), point(0), point(1), a.at("distance").get<double>());
        } else if (action == "align") {
          world = canvas_align(scene.world(id), point(0), point(1), point(2), point(3), &residual);
        } else {
          throw Error("action is info, place, calibrate, align, flags, replace or from_backdrop");
        }
        json j;
        j["id"] = doc.append(canvas_transform_op(scene, id, world), by).id;
        j.update(describe(resolve(doc), id));
        if (action == "align") j["residual"] = residual;
        return j;
      });

  reg("reparent", "Move a node, or several (targets, kept in that order), under another component (null = root)",
      {{"doc", "path"}, {"target", "uuid"}, {"targets", "array of uuids - instead of target"}, {"parent", "uuid|null"}, {"index", "int"},
       {"keep_place", "bool - stay put in the world (adds transforms)"}}, true,
      [](Document* d, const json& a) {
        Document& doc = need(d);
        const std::vector<json> targets = targets_of("reparent", a);
        refuse_locked(doc, targets, "moving");
        const json parent = a.contains("parent") ? a["parent"] : json(nullptr);
        std::vector<std::pair<std::string, Mat4>> kept;  // node -> its local under the new parent, from the scene before
        if (a.value("keep_place", false)) {
          const Scene s = resolve(doc);
          const std::string into = parent.is_string() ? parent.get<std::string>() : std::string();
          const Node* p = into.empty() ? nullptr : s.node(into);
          if (into.empty() || (p && p->kind == Node::Kind::Component)) {
            const std::vector<std::string> above = into.empty() ? std::vector<std::string>() : s.path_to(into);
            const Mat4 back = p ? s.world(into).inverse() : Mat4{};
            for (const auto& t : targets)
              if (const Node* n = t.is_string() ? s.node(t.get<std::string>()) : nullptr;
                  n && std::find(above.begin(), above.end(), n->id) == above.end()) {  // a cycle is not replayed: nothing moves
                const Mat4 local = back * s.world(n->id);
                if (!(local * n->local.inverse()).is_identity(1e-9)) kept.emplace_back(n->id, local);
              }
          }
        }
        json j = append_per_target(doc, "reparent", a, [&](const json&, size_t i, size_t) {
          json op = {{"parent", parent}};
          if (a.contains("index")) op["index"] = a["index"].get<int>() < 0 ? a["index"].get<int>() : a["index"].get<int>() + static_cast<int>(i);
          return op;
        });
        for (const auto& [id, local] : kept) doc.append({{"op", "transform"}, {"target", id}, {"matrix", local.to_json()}}, a.value("by", ""));
        if (!kept.empty()) j["transformed"] = kept.size();
        return j;
      });

  reg("section", "Add a named section plane", {{"doc", "path"}, {"name", "string"}, {"origin", "[x,y,z]"}, {"normal", "[x,y,z]"}}, true,
      [](Document* d, const json& a) {
        json op;
        op["op"] = "section";
        op["name"] = a.at("name");
        op["origin"] = a.at("origin");
        op["normal"] = a.at("normal");
        json j;
        j["id"] = need(d).append(op, a.value("by", "")).id;
        return j;
      });

  reg("view", "Add a named camera bookmark",
      {{"doc", "path"}, {"name", "string"}, {"camera", "object"}, {"explode", "object - an exploded view (see the explode command)"},
       {"display", "object - layers: {layer id: state} restored with it; hidden: [node uuid] hidden with it, every other node shown"}, {"home", "bool - optional: the document's Home view (H)"}},
      true, [](Document* d, const json& a) {
    json op;
    op["op"] = "view";
    const bool home = a.value("home", false);
    op["name"] = home ? json(a.value("name", "Home")) : a.at("name");
    op["camera"] = a.contains("camera") ? a["camera"] : Camera::preset(a.value("preset", "iso")).to_json();
    if (a.contains("explode")) op["explode"] = ExplodeSpec::from_json(a["explode"]).to_json();
    if (a.contains("display")) {
      const json& display = a["display"];
      if (display.is_object() && display.contains("layers")) {
        if (!display["layers"].is_object()) throw Error("view: display.layers must be an object of layer states");
        for (const auto& [id, state] : display["layers"].items()) check_layer_fields(state, "view: display.layers." + id);
      }
      if (display.is_object() && display.contains("hidden"))  // what the view hides (an older build ignores it)
        if (!display["hidden"].is_array() || !std::all_of(display["hidden"].begin(), display["hidden"].end(), [](const json& h) { return h.is_string(); }))
          throw Error("view: display.hidden must be an array of node uuids");
      op["display"] = display;
    }
    if (home) op["home"] = true;  // an optional key: an older build reads it as a view named Home
    json j;
    j["id"] = need(d).append(op, a.value("by", "")).id;
    return j;
  });

  reg("explode", "Exploded view: what moves together (units, by level) and where, at t. view: start from a view's explode; name: save as a new view; update: save into view",
      {{"doc", "path"}, {"view", "uuid - a view op"}, {"root", "uuid - component (default all)"}, {"levels", "int - split depth: 1 = the root's children whole, 0 = all"},
       {"mode", "radial|axis|stack"}, {"axis", "[x,y,z] - for axis and stack (default +Z)"}, {"spacing", "number - distance factor"},
       {"keep", "array|csv - components moving as one unit"}, {"split", "array|csv - components whose parts split beyond levels"},
       {"groups", "array - node id lists, each moving as one unit"}, {"offsets", "object - manual moves {unit id: [x,y,z]}"},
       {"attach_small", "bool - small parts ride on what they touch"}, {"fasteners", "bool - radial: screws, pins and bolts leave along their axis"},
       {"small_ratio", "number - small: diagonal share of the parent (0.05)"},
       {"small_size", "number - small: diagonal in mm"}, {"stages", "together|units (one after another)"}, {"t", "number - 0 assembled .. 1 exploded"},
       {"name", "string - save as a new view"}, {"camera", "object - the new view's camera"}, {"update", "bool - save into view"}, {"by", "string"}},
      true, [](Document* d, const json& a) {
        Document& doc = need(d);
        const Scene s = resolve(doc);
        const std::string view = a.value("view", "");
        json spec_json = view.empty() ? ExplodeSpec{}.to_json() : view_explode(s, view).to_json();
        for (const char* k : {"root", "levels", "mode", "axis", "spacing", "groups", "offsets", "attach_small", "fasteners", "small_ratio", "small_size", "stages", "t"})
          if (a.contains(k)) spec_json[k] = a[k];
        for (const char* k : {"keep", "split"})
          if (a.contains(k)) spec_json[k] = str_list(a[k]);
        const ExplodeSpec spec = ExplodeSpec::from_json(spec_json);
        if (const Node* r = s.node(spec.root); !spec.root.empty() && (!r || r->kind != Node::Kind::Component))
          throw Error("explode: root " + spec.root + " is not a component of the document");
        if (a.contains("name") && a.value("update", false)) throw Error("explode: name saves a new view, update saves into view: give one");
        json warnings = json::array();
        if (a.value("stages", json()) == "levels") warnings.push_back("stages levels is read as together: the parts no longer move level by level");
        auto known = [&](const std::string& id, const std::string& what) {
          if (!s.node(id)) warnings.push_back(what + " " + id + " is not in the document");
        };
        for (const auto& id : spec.keep) known(id, "keep");
        for (const auto& id : spec.split) known(id, "split");
        for (const auto& g : spec.groups)
          for (const auto& id : g) known(id, "group member");
        const std::vector<ExplodeUnit> units = explode_units(doc, s, spec);
        const std::vector<Vec3> moves = explode_unit_offsets(units, spec, spec.t);
        json list = json::array(), offsets = json::object();
        int deepest = 0;
        for (size_t i = 0; i < units.size(); ++i) {
          const ExplodeUnit& u = units[i];
          deepest = std::max(deepest, u.level);
          list.push_back({{"id", u.id}, {"name", u.name}, {"level", u.level}, {"parent", u.parent < 0 ? json(nullptr) : json(units[static_cast<size_t>(u.parent)].id)},
                          {"bodies", u.bodies}, {"centre", u.centre}, {"dir", u.dir}, {"distance", u.distance}, {"t0", u.t0}, {"t1", u.t1}, {"offset", moves[i]}});
          if (moves[i] != Vec3{0, 0, 0})
            for (const auto& b : u.bodies) offsets[b] = moves[i];
        }
        for (const auto& [id, v] : spec.offsets)
          if (std::none_of(units.begin(), units.end(), [&](const ExplodeUnit& u) { return u.id == id; })) warnings.push_back("offset " + id + " moves no unit");
        const std::string root = explode_root(s, spec);
        json j;
        j["root"] = root.empty() ? json(nullptr) : json(root);
        j["depth"] = explode_depth(s, spec);
        j["deepest_level"] = deepest;
        j["explode"] = spec.to_json();
        j["units"] = list;
        j["offsets"] = offsets;
        if (!warnings.empty()) j["warnings"] = warnings;
        if (a.contains("name")) {
          const json op = {{"op", "view"}, {"name", a["name"]}, {"camera", a.contains("camera") ? a["camera"] : Camera::preset("iso").to_json()}, {"explode", spec.to_json()}};
          j["id"] = doc.append(op, a.value("by", "")).id;
        } else if (a.value("update", false)) {
          if (view.empty()) throw Error("explode: update saves into view: pass view");
          j["id"] = doc.append({{"op", "edit"}, {"target", view}, {"set", {{"explode", spec.to_json()}}}}, a.value("by", "")).id;
        }
        return j;
      });

  reg("cache", "Inspect or clear the user cache", {{"action", "info|clear"}}, false, [](Document*, const json& a) {
    json j;
    if (a.value("action", "info") == "clear") cache_clear();
    j["dir"] = cache_dir().string();
    j["bytes"] = cache_size_bytes();
    return j;
  });

  // F25: the running app publishes its selection to <cache>/selection.json while agent access is on (UI-06); agents read
  // it here.
  reg("selection", "Current GUI selection (refs, node names, types, body keys and boxes; at most 2,000, with the total) as published by the running app while its agent access is on", json::object(), false,
      [](Document*, const json&) {
        json j;
        std::filesystem::path p = cache_dir() / "selection.json";
        std::error_code ec;
        if (!std::filesystem::exists(p, ec)) {
          j["available"] = false;
          j["selection"] = json::array();
          return j;
        }
        j = json::parse(read_text_file(p), nullptr, false);
        if (j.is_discarded()) j = json{{"available", false}, {"selection", json::array()}};
        else j["available"] = true;
        j["file"] = p.string();
        return j;
      });

  register_design_commands([&](const CommandInfo& info, Handler h) {
    r.infos.push_back(info);
    r.handlers[info.name] = std::move(h);
  });
  register_agent_commands([&](const CommandInfo& info,Handler h){r.infos.push_back(info);r.handlers[info.name]=std::move(h);});
  register_sheet_commands([&](const CommandInfo& info, Handler h) {
    r.infos.push_back(info);
    r.handlers[info.name] = std::move(h);
  });
  register_sim_commands([&](const CommandInfo& info, Handler h) {
    r.infos.push_back(info);
    r.handlers[info.name] = std::move(h);
  });
  cloud::register_cloud_commands([&](const CommandInfo& info, Handler h) {
    r.infos.push_back(info);
    r.handlers[info.name] = std::move(h);
  });
}

}  // namespace

void register_command(const CommandInfo& info, Handler h) {
  auto& r = registry();
  std::lock_guard<std::recursive_mutex> lock(r.mu);
  auto it = std::find_if(r.infos.begin(), r.infos.end(), [&](const CommandInfo& c) { return c.name == info.name; });
  if (it != r.infos.end()) *it = info;
  else r.infos.push_back(info);
  r.handlers[info.name] = std::move(h);
}

std::vector<CommandInfo> list() {
  auto& r = registry();
  std::lock_guard<std::recursive_mutex> lock(r.mu);
  return r.infos;
}

bool exists(const std::string& name) {
  auto& r = registry();
  std::lock_guard<std::recursive_mutex> lock(r.mu);
  return r.handlers.count(name) > 0;
}

json run(const std::string& name, const json& args, Document* live) {
  auto& r = registry();
  Handler h;
  CommandInfo info;
  {
    std::lock_guard<std::recursive_mutex> lock(r.mu);
    auto it = r.handlers.find(name);
    if (it == r.handlers.end()) throw Error("unknown command: " + name);
    h = it->second;
    info = *std::find_if(r.infos.begin(), r.infos.end(), [&](const CommandInfo& c) { return c.name == name; });
  }
  Document loaded;
  Document* doc = live;
  const auto identify = [&](const Document* d) {  // scripted builds: ids from this command (gap log #15)
    if (!deterministic_ids()) return;
    json key = args;
    key.erase("doc");
    // Not the path: the same script writes the same document wherever it writes it (a new document's id comes from
    // the seed alone; use a seed per document).
    set_id_context(name + "|" + key.dump() + "|" + (d ? d->header.uuid + ":" + std::to_string(d->ops.size()) : std::string()));
  };
  bool save_after = false, transient = false;
  if (!doc && name != "new" && args.contains("doc") && args["doc"].is_string()) {
    std::filesystem::path p = path_from_utf8(args["doc"].get<std::string>());
    if (is_foreign_path(p)) {
      loaded = Document::create();
      import_file(loaded, p);
      loaded.dirty = false;
      transient = true;
    } else {
      loaded = Document::load(p);
      if (has_assets(loaded)) {  // linked files: read where they are
        AssetOptions o = asset_options(args);
        // A read (info, validate, features, inspect...) also reads a linked file outside the document's project when it is
        // where the document's relative path puts it, on this machine; anything else stays not loaded and is reported
        // (mcp-eval 2026-10-06: validate failed on every document with linked files).
        if (!info.mutates) o.trusted = relative_asset_folders(loaded);
        load_assets(loaded, o);
      }
      save_after = info.mutates && args.value("save", true);
      // A file from before document-wide dimension names is numbered as it is first changed: its own step, before the
      // command's, so the command already sees (and an agent may name) d1, d2...
      if (info.mutates) design::migrate_dimension_numbers(loaded);
    }
    doc = &loaded;
  }
  identify(doc);
  json out;
  try {
    out = h(doc, args);
  } catch (const Standard_Failure&) {
    // A kernel exception is not a std::exception: the CLI died on one ("terminate called", gap log #4). Worded, never the
    // kernel's own text (mcp-eval 2026-10-06).
    throw Error(kernel_text(name));
  }
  if (save_after && doc->dirty) doc->save();
  if (transient && info.mutates && out.is_object()) out["transient"] = true;
  return out;
}

void register_exporter(const std::string& format, ExportFn fn) {
  auto& r = registry();
  std::lock_guard<std::recursive_mutex> lock(r.mu);
  r.exporters[format] = std::move(fn);
}

bool has_exporter(const std::string& format) {
  auto& r = registry();
  std::lock_guard<std::recursive_mutex> lock(r.mu);
  return r.exporters.count(format) > 0;
}

json run_exporter(const std::string& format, const Document& doc, const json& args) {
  ExportFn fn;
  {
    auto& r = registry();
    std::lock_guard<std::recursive_mutex> lock(r.mu);
    auto it = r.exporters.find(format);
    if (it == r.exporters.end()) throw Error("no exporter for format: " + format);
    fn = it->second;
  }
  return fn(doc, args);
}

json export_document(const Document& doc, const Scene& scene, const json& a, const std::function<bool(double, const std::string&)>& progress) {
  const std::string fmt = a.value("format", "step");
  if (has_exporter(fmt)) return run_exporter(fmt, doc, a);
  ExportOptions o;
  o.format = fmt;
  o.select = str_list(a.value("select", json()));
  o.step_schema = a.value("schema", "AP214");
  o.tolerance = a.value("tolerance", 0.1);
  o.ascii = a.value("ascii", false);
  o.per_body = a.value("per_body", false);
  o.mtl = a.value("mtl", true);
  if (a.contains("view") || a.contains("dir")) {
    o.view = json::object();
    for (const char* k : {"view", "dir", "up", "hidden", "tangent", "quality"})
      if (a.contains(k)) o.view[k] = a[k];
  }
  o.decimals = std::clamp(a.value("decimals", 6), 0, 12);
  o.dpi = std::clamp(a.value("dpi", 300), 10, 2400);
  o.sheet = a.value("sheet", "");
  o.issue = a.value("issue", "");
  o.progress = progress;
  // Print placement (mesh formats): up from the bed as validate print takes build_direction, or a face to lie on the bed.
  if (a.contains("build_direction") && a.contains("bed_face")) throw Error("export: give build_direction or bed_face, not both");
  if (a.contains("build_direction")) o.print_up = parse_build_direction(a["build_direction"]);
  if (a.contains("bed_face")) {
    const json& f = a["bed_face"];
    const Vec3 n = face_outward_normal(doc, scene, Ref::from_json(f.is_object() && f.contains("ref") ? f["ref"] : f));  // a reference token too
    o.print_up = {-n[0], -n[1], -n[2]};
  }
  const bool oriented = a.contains("build_direction") || a.contains("bed_face");
  o.drop_to_bed = a.value("drop_to_bed", oriented);
  o.center_xy = a.value("center_xy", false);
  const std::string out = a.value("out", "");
  if (out.empty()) throw Error("export: \"out\" path required");
  // PLY is a point cloud's format and a mesh's: the clouds in the selection (or the document) when there are any.
  if (fmt == "ply") {
    bool clouds = false;
    std::vector<std::string> bodies = o.select.empty() ? scene.all_bodies() : std::vector<std::string>{};
    for (const auto& id : o.select)
      if (scene.node(id))
        for (const auto& b : scene.bodies_under(id)) bodies.push_back(b);
    for (const auto& id : bodies) clouds = clouds || (scene.node(id) && scene.node(id)->representation == "points");
    if (!clouds) return export_selection(doc, scene, path_from_utf8(out), o).to_json();
  }
  if (fmt == "ply" || fmt == "xyz" || fmt == "pts" || fmt == "csv" || fmt == "e57") return cloud::export_points(doc, scene, path_from_utf8(out), o.select);
  if (fmt == "svg" || fmt == "dxf" || fmt == "dwg" || fmt == "pdf" || fmt == "png") return export_drawing(doc, scene, path_from_utf8(out), o).to_json();
  return export_selection(doc, scene, path_from_utf8(out), o).to_json();
}

std::vector<std::string> exporter_formats() {
  std::vector<std::string> out = {"step", "obj", "stl", "3mf", "ply", "glb", "dxf", "svg", "dwg", "xyz", "pts", "csv", "e57"};
  if (drawing::can_paint()) out.insert(out.end(), {"pdf", "png"});
  auto& r = registry();
  std::lock_guard<std::recursive_mutex> lock(r.mu);
  for (const auto& [k, v] : r.exporters) out.push_back(k);
  return out;
}

}  // namespace opad::commands
