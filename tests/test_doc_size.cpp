// What makes an .opad big and what can go (opad/doc_size.hpp): each body entry's state, sizes that add up to the file,
// optimizing that keeps the model and the op log, and taking entries out and back byte-identically (the app's undo).
#include <BRepPrimAPI_MakeBox.hxx>

#include <string>

#include "check.hpp"
#include "opad/core.hpp"
#include "opad/doc_size.hpp"
#include "opad/geometry.hpp"

using namespace opad;

namespace {

std::string box_brep(double size) { return brep_from_shape(BRepPrimAPI_MakeBox(size, size, size).Shape()); }

// A body node of an import, as a reader leaves it.
std::string import_body(Document& d, const std::string& name, const std::string& brep, json meta = json::object()) {
  meta["name"] = name;
  const std::string key = d.add_body(brep, meta);
  return d.append({{"op", "import"}, {"source", name + ".step"},
                   {"nodes", json::array({{{"type", "body"}, {"id", new_uuid()}, {"name", name}, {"key", key}}})}}).id;
}

std::string key_of(const Document& d, const std::string& name) {
  for (const auto& b : d.bodies())
    if (b.meta.value("name", "") == name) return b.key;
  return {};
}

const docsize::Body* row(const docsize::Report& r, const std::string& name) {
  for (const auto& b : r.body_rows)
    if (b.name == name) return &b;
  return nullptr;
}

// Live part, a scan imported and then removed for good, a deleted (tombstoned) import, a feature whose first result a
// later regeneration replaced.
Document sample() {
  Document d = Document::create();
  import_body(d, "Part", box_brep(10));
  // A stand-in for a scan: big text, its import removed for good (as the timeline's Del does), the entry left behind.
  std::string scan = box_brep(5);
  for (int i = 0; i < 2000; ++i) scan += "0.0 0.0 0.0\n";
  const std::string scanOp = import_body(d, "Scan", scan, {{"representation", "points"}, {"points", 2000}, {"source", "scan.xyz"}});
  const std::string deletedOp = import_body(d, "Old fixture", box_brep(7));
  d.append({{"op", "delete"}, {"target", deletedOp}});
  const std::string first = d.add_body(box_brep(3), {{"name", "Body"}, {"source", "design"}});
  const std::string node = new_uuid();
  const std::string feature = d.append({{"op", "feature"}, {"kind", "extrude"}, {"name", "Boss"}, {"inputs", json::object()},
                                        {"result", {{"bodies", json::array({{{"id", node}, {"name", "Body"}, {"new", true}, {"key", first}}})}}}}).id;
  const std::string second = d.add_body(box_brep(4), {{"name", "Body 2"}, {"source", "design"}});
  d.append({{"op", "edit"}, {"target", feature}, {"set", {{"name", "Boss"}}}});
  json results = json::object();
  results[feature] = {{"bodies", json::array({{{"id", node}, {"name", "Body"}, {"new", true}, {"key", second}}})}};
  d.append({{"op", "regen"}, {"results", results}});
  CHECK(d.remove_ops({scanOp}).size() == 1);
  return d;
}

}  // namespace

TEST(doc_size_states_and_sizes_add_up_to_the_file) {
  Document d = sample();
  const docsize::Report r = docsize::analyze(d);
  CHECK(r.total == d.serialize().size());
  CHECK(r.header + r.ops + r.bodies == r.total);
  CHECK(row(r, "Part") && row(r, "Part")->state == "live");
  CHECK(row(r, "Part")->uses.size() == 1 && row(r, "Part")->uses[0].op_type == "import");
  CHECK(row(r, "Scan") && row(r, "Scan")->state == "unreferenced");
  CHECK(row(r, "Scan")->what.find("Point cloud") == 0);
  CHECK(row(r, "Scan")->points == 2000);
  CHECK(r.body_rows.front().name == "Scan");  // biggest first
  CHECK(row(r, "Old fixture") && row(r, "Old fixture")->state == "deleted");
  CHECK(row(r, "Body") && row(r, "Body")->state == "superseded");
  CHECK(row(r, "Body")->uses.size() == 1 && row(r, "Body")->uses[0].op_name == "Boss");
  CHECK(row(r, "Body 2") && row(r, "Body 2")->state == "live");
  CHECK(r.states.at("unreferenced").count == 1 && r.states.at("superseded").count == 1 && r.states.at("deleted").count == 1);
  CHECK(r.op_types.at("import").count == 2 && r.op_types.at("regen").count == 1);
  const json j = docsize::to_json(r, 2);
  CHECK(j["bodies"].size() == 2 && j["ops"].size() == 2);
  CHECK(j["reclaimable"]["default_bytes"].get<std::uint64_t>() == r.states.at("unreferenced").bytes + r.states.at("superseded").bytes);
  CHECK(j["summary"].get<std::string>().find("Optimising saves") != std::string::npos);
  CHECK(!j["over_host_limit"].get<bool>());
}

TEST(doc_size_optimize_keeps_the_model_and_the_log) {
  Document d = sample();
  const std::string before = d.serialize();
  const Scene s0 = resolve(d);
  const size_t ops = d.ops.size();
  const json dry = docsize::optimize(d, {}, true);
  CHECK(d.serialize() == before);  // dry run: nothing
  CHECK(dry["count"] == 2);
  std::vector<RemovedBody> removed;
  const json out = docsize::optimize(d, {}, false, &removed);
  CHECK(out["count"] == 2 && removed.size() == 2);
  CHECK(out["removed"]["unreferenced"]["count"] == 1 && out["removed"]["superseded"]["count"] == 1);
  CHECK(d.ops.size() == ops);
  CHECK(!d.has_body(key_of(sample(), "Scan")) && d.has_body(key_of(d, "Old fixture")) && d.has_body(key_of(d, "Part")));
  const std::string after = d.serialize();
  CHECK(after.size() == out["after"].get<std::uint64_t>());
  CHECK(before.size() - after.size() == out["saved"].get<std::uint64_t>());
  const Scene s1 = resolve(d);  // the model as it was: every body node still has its entry
  CHECK(s1.nodes.size() == s0.nodes.size());
  for (const auto& [id, n] : s1.nodes)
    if (n.kind == Node::Kind::Body) CHECK(d.has_body(n.body_key));
  CHECK(docsize::optimize(d, {})["count"] == 0);  // nothing left by default
  // The file reads back as saved, with no unreferenced or superseded entries.
  const Document back = Document::parse(after);
  const docsize::Report r = docsize::analyze(back);
  CHECK(!r.states.count("unreferenced") && !r.states.count("superseded"));
  // Undo: the entries back where they stood, the file as before.
  d.put_bodies(std::move(removed));
  CHECK(d.serialize() == before);
}

TEST(doc_size_deleted_steps_go_only_when_asked) {
  Document d = sample();
  docsize::Options o;
  o.deleted = true;
  const json out = docsize::optimize(d, o);
  CHECK(out["count"] == 3 && out["removed"]["deleted"]["count"] == 1);
  CHECK(!d.has_body(key_of(sample(), "Old fixture")));
  CHECK(d.live_body_keys(true).size() == d.live_body_keys(false).size() + 1);  // Restore would now miss that one entry
  // gc keeps what live_body_keys keeps
  Document g = sample();
  const auto live = g.live_body_keys();
  g.gc();
  CHECK(g.body_count() == live.size());
}

TEST(doc_size_take_bodies_puts_them_back_in_order) {
  Document d = sample();
  const std::string before = d.serialize();
  const std::vector<std::string> keys{d.bodies()[0].key, d.bodies()[2].key, d.bodies()[4].key};
  auto taken = d.take_bodies(keys);
  CHECK(taken.size() == 3 && d.body_count() == 2);
  CHECK(d.take_bodies({"nope"}).empty());
  d.put_bodies(std::move(taken));
  CHECK(d.serialize() == before);
}

TEST(doc_size_suggests_linking_a_big_scan) {
  Document d = Document::create();
  std::string scan = box_brep(5);
  scan.reserve(11u << 20);
  while (scan.size() < (11u << 20)) scan += "0.123456789 0.123456789 0.123456789\n";
  import_body(d, "Scan", scan, {{"representation", "points"}, {"points", 300000}, {"source", "C:/scans/room.e57"}});
  const docsize::Report r = docsize::analyze(d);
  CHECK(r.suggestions.size() == 1 && r.suggestions[0]["kind"] == "link");
  CHECK(r.suggestions[0]["text"].get<std::string>().find("room.e57") != std::string::npos);
  CHECK(docsize::format_bytes(135u << 20) == "135.0 MB");
  CHECK(docsize::format_bytes(2048) == "2 KB");
  CHECK(docsize::format_bytes(12) == "12 bytes");
}

CHECK_MAIN()
