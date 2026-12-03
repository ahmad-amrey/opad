// Sketch dimensions' document-wide names (d1, d2... across every sketch): numbering, any numeric input naming one,
// regeneration of exactly what uses it, order / cycle / delete refusals, files from before the names, agents' view.
#include <algorithm>
#include <cmath>
#include <string>

#include "check.hpp"
#include "opad/agent.hpp"
#include "opad/core.hpp"
#include "opad/design/dimensions.hpp"
#include "opad/design/expr.hpp"
#include "opad/design/feature.hpp"
#include "opad/design/sketch.hpp"
#include "opad/geometry.hpp"
#include "opad/mass.hpp"
#include <BRepGProp.hxx>
#include <GProp_GProps.hxx>

using namespace opad;
using namespace opad::design;

namespace {

// w x h rectangle with its lower-left corner at (x, y), fixed there, width then height dimensioned (ids 14, 15).
Sketch rectangle(double x, double y, double w, double h, const std::string& wexpr = {}, const std::string& hexpr = {}) {
  Sketch sk;
  const int a = sk.add_point(x, y), b = sk.add_point(x + w, y), c = sk.add_point(x + w, y + h), d = sk.add_point(x, y + h);
  const int l0 = sk.add_line(a, b), l1 = sk.add_line(b, c), l2 = sk.add_line(c, d), l3 = sk.add_line(d, a);
  sk.add_constraint(SkConstraint::Type::Horizontal, {l0});
  sk.add_constraint(SkConstraint::Type::Horizontal, {l2});
  sk.add_constraint(SkConstraint::Type::Vertical, {l1});
  sk.add_constraint(SkConstraint::Type::Vertical, {l3});
  sk.add_constraint(SkConstraint::Type::Fix, {a});
  sk.add_constraint(SkConstraint::Type::Distance, {l0}, w, wexpr);
  sk.add_constraint(SkConstraint::Type::Distance, {l1}, h, hexpr);
  return sk;
}

std::string first_id(const json& report) { return report["ids"][0].get<std::string>(); }

std::string sketch_cmd(Document& doc, const Sketch& sk, const std::string& name) {
  return first_id(commands::run("sketch", {{"name", name}, {"plane", {{"base", "xy"}}}, {"geometry", sk.to_json()}}, &doc));
}

json feature_cmd(Document& doc, const std::string& kind, const json& inputs) { return commands::run("feature", {{"kind", kind}, {"inputs", inputs}}, &doc); }

Sketch sketch_of(const Document& doc, const std::string& id) { return Sketch::from_json(resolve(doc).sketch(id)->geometry); }

// The sketch's dimension names in constraint order.
std::vector<std::string> names_of(const Document& doc, const std::string& id) {
  std::vector<std::string> out;
  for (const auto& c : sketch_of(doc, id).constraints)
    if (c.is_dimension()) out.push_back(dimension_name(c));
  return out;
}

double volume(const Document& doc) {
  const Scene s = resolve(doc);
  double v = 0;
  for (const auto& b : s.all_bodies()) {
    GProp_GProps g;
    BRepGProp::VolumeProperties(node_world_shape(doc, s, b), g);
    v += g.Mass();
  }
  return v;
}

const Feature* feature(const Scene& s, const std::string& id) { return s.feature(id); }

// The dimension called `name` set to `value` (and `expr`), through sketch_edit as an agent would.
json set_dimension(Document& doc, const std::string& sketch, const std::string& name, double value, const std::string& expr = {}) {
  Sketch sk = sketch_of(doc, sketch);
  for (auto& c : sk.constraints)
    if (c.is_dimension() && dimension_name(c) == name) {
      c.value = value;
      c.expr = expr;
    }
  return commands::run("sketch_edit", {{"target", sketch}, {"geometry", sk.to_json()}}, &doc);
}

std::string thrown(const std::function<void()>& f) {
  try {
    f();
  } catch (const std::exception& e) {
    return e.what();
  }
  return {};
}

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

json profile(const std::string& sketch, double u, double v) { return json::array({json{{"sketch", sketch}, {"at", {u, v}}}}); }

}  // namespace

TEST(names_are_document_wide) {
  Document doc = Document::create();
  const std::string a = sketch_cmd(doc, rectangle(0, 0, 40, 20), "A");
  const std::string b = sketch_cmd(doc, rectangle(100, 0, 30, 10), "B");
  CHECK((names_of(doc, a) == std::vector<std::string>{"d1", "d2"}));
  CHECK((names_of(doc, b) == std::vector<std::string>{"d3", "d4"}));  // not d14/d15 again: one number across the document
  CHECK_EQ(next_dimension_number(doc), 5);
  // A sketch's own table names its dimensions by number; the scene's table has every one as a value.
  const ParamTable table = sketch_parameters(sketch_of(doc, b));
  CHECK_NEAR(table.length("d3"), 30, 1e-9);
  const ParamTable scene = scene_parameters(resolve(doc));
  CHECK_NEAR(scene.length("d1 + d4"), 50, 1e-9);
  // ...with the order a regeneration has: B's own and later ones refuse, saying why.
  const ParamTable before_b = scene_parameters(resolve(doc), b);
  CHECK_NEAR(before_b.length("d2"), 20, 1e-9);
  CHECK(contains(thrown([&] { before_b.length("d3"); }), "later in the timeline"));
  CHECK(contains(thrown([&] { scene.length("d99"); }), "no sketch dimension is called d99"));
  // A parameter cannot take a dimension's kind of name.
  CHECK(contains(thrown([&] { commands::run("param", {{"name", "d7"}, {"expr", "1 mm"}}, &doc); }), "dimension"));
}

TEST(number_dimensions_fills_gaps_and_copies) {
  Sketch sk = rectangle(0, 0, 10, 10);
  int next = 7;
  CHECK(number_dimensions(sk, next));
  CHECK_EQ(next, 9);
  std::vector<int> nums;
  for (const auto& c : sk.constraints)
    if (c.is_dimension()) nums.push_back(c.num);
  CHECK((nums == std::vector<int>{7, 8}));
  SkConstraint copy = sk.constraints.back();  // a copy keeps the number of what it copied: it gets its own
  copy.id = sk.next_id();
  sk.constraints.push_back(copy);
  CHECK(number_dimensions(sk, next));
  CHECK_EQ(sk.constraints.back().num, 9);
  CHECK(!number_dimensions(sk, next));
  // Saved and read back.
  CHECK_EQ(Sketch::from_json(sk.to_json()).constraints.back().num, 9);
  // dimension names in text
  std::set<int> found;
  dimension_numbers_in("d3 + width*d12 - add4 + d0 + d5x + 2*(d7)", found);
  CHECK((found == std::set<int>{3, 12, 7}));
}

TEST(feature_value_names_a_dimension_and_follows_it) {
  Document doc = Document::create();
  const std::string a = sketch_cmd(doc, rectangle(0, 0, 40, 20), "A");      // d1 = 40, d2 = 20
  const std::string b = sketch_cmd(doc, rectangle(100, 0, 10, 10), "B");    // d3, d4
  const std::string ea = first_id(feature_cmd(doc, "extrude", {{"profiles", profile(a, 5, 5)}, {"distance", "d2 / 4"}, {"operation", "new"}}));
  const std::string eb = first_id(feature_cmd(doc, "extrude", {{"profiles", profile(b, 105, 5)}, {"distance", "3 mm"}, {"operation", "new"}}));
  CHECK_NEAR(volume(doc), 40 * 20 * 5 + 10 * 10 * 3, 1e-6);
  // B's height changes: A's extrude does not name it and is not regenerated; B's own extrude is (its profile changed).
  json rep = set_dimension(doc, b, "d4", 20);
  std::vector<std::string> regenerated = rep["regenerated"].get<std::vector<std::string>>();
  CHECK(std::find(regenerated.begin(), regenerated.end(), ea) == regenerated.end());
  CHECK(std::find(regenerated.begin(), regenerated.end(), eb) != regenerated.end());
  // A's height changes: A's extrude follows d2 (its profile and its distance), B's extrude stays.
  rep = set_dimension(doc, a, "d2", 40);
  regenerated = rep["regenerated"].get<std::vector<std::string>>();
  CHECK(std::find(regenerated.begin(), regenerated.end(), ea) != regenerated.end());
  CHECK(std::find(regenerated.begin(), regenerated.end(), eb) == regenerated.end());
  CHECK_NEAR(volume(doc), 40 * 40 * 10 + 10 * 20 * 3, 1e-6);
  // B's extrude made to name A's width: a change of d1 now reaches it, through its value alone.
  commands::run("feature_edit", {{"target", eb}, {"inputs", {{"distance", "d1 / 10"}}}}, &doc);
  CHECK_NEAR(volume(doc), 40 * 40 * 10 + 10 * 20 * 4, 1e-6);
  rep = set_dimension(doc, a, "d1", 50);
  regenerated = rep["regenerated"].get<std::vector<std::string>>();
  CHECK(std::find(regenerated.begin(), regenerated.end(), eb) != regenerated.end());
  CHECK_NEAR(volume(doc), 50 * 40 * 10 + 10 * 20 * 5, 1e-6);
  // Nothing left out of date.
  const size_t ops = doc.ops.size();
  commands::run("regenerate", json::object(), &doc);
  CHECK_EQ(doc.ops.size(), ops);
}

TEST(parameters_and_other_sketches_name_dimensions) {
  Document doc = Document::create();
  const std::string a = sketch_cmd(doc, rectangle(0, 0, 40, 20), "A");  // d1, d2
  commands::run("param", {{"name", "half"}, {"expr", "d1 / 2"}}, &doc);
  CHECK_NEAR(resolve(doc).param("half")->value, 20, 1e-9);
  // B sized by A's width and the parameter
  const std::string b = sketch_cmd(doc, rectangle(100, 0, 10, 10, "d1", "half"), "B");
  Sketch sb = sketch_of(doc, b);
  CHECK_NEAR(sb.constraints[5].value, 40, 1e-9);
  CHECK_NEAR(sb.constraints[6].value, 20, 1e-9);
  // A's width changes: B follows, and so does the parameter
  set_dimension(doc, a, "d1", 60);
  sb = sketch_of(doc, b);
  CHECK_NEAR(sb.constraints[5].value, 60, 1e-9);
  CHECK_NEAR(sb.constraints[6].value, 30, 1e-9);
  CHECK_NEAR(resolve(doc).param("half")->value, 30, 1e-9);
  CHECK(resolve(doc).unresolved.empty());
}

TEST(later_dimensions_and_cycles_are_refused) {
  Document doc = Document::create();
  const std::string a = sketch_cmd(doc, rectangle(0, 0, 40, 20), "A");  // d1, d2
  const std::string ea = first_id(feature_cmd(doc, "extrude", {{"profiles", profile(a, 5, 5)}, {"distance", "5 mm"}, {"operation", "new"}}));
  const std::string b = sketch_cmd(doc, rectangle(100, 0, 10, 10), "B");  // d3, d4: after the extrude
  const size_t ops = doc.ops.size();
  // The extrude is before B: naming B's dimension says so and changes nothing.
  std::string why = thrown([&] { commands::run("feature_edit", {{"target", ea}, {"inputs", {{"distance", "d3"}}}}, &doc); });
  CHECK(contains(why, "d3 is a dimension of \"B\", which comes later in the timeline"));
  // A sketch before B cannot name it either.
  why = thrown([&] { set_dimension(doc, a, "d1", 40, "d4 * 2"); });
  CHECK(contains(why, "later in the timeline"));
  CHECK_EQ(doc.ops.size(), ops);
  // A cycle through a parameter is refused: half = d1 / 2, and d1 = half.
  commands::run("param", {{"name", "half"}, {"expr", "d1 / 2"}}, &doc);
  const size_t with_param = doc.ops.size();
  why = thrown([&] { set_dimension(doc, a, "d1", 40, "half"); });
  CHECK(contains(why, "refers to itself"));
  CHECK_EQ(doc.ops.size(), with_param);
  (void)b;
}

TEST(deleted_dimensions_fail_their_users_by_name) {
  Document doc = Document::create();
  const std::string a = sketch_cmd(doc, rectangle(0, 0, 40, 20), "A");    // d1, d2
  const std::string b = sketch_cmd(doc, rectangle(100, 0, 10, 10), "B");  // d3, d4
  const std::string ea = first_id(feature_cmd(doc, "extrude", {{"profiles", profile(a, 5, 5)}, {"distance", "d4 / 2"}, {"operation", "new"}}));
  CHECK_NEAR(volume(doc), 40 * 20 * 5, 1e-6);
  // d4 taken out of B: the extrude fails naming it, and keeps the body it made.
  Sketch sb = sketch_of(doc, b);
  sb.remove(sb.constraints.back().id);
  commands::run("sketch_edit", {{"target", b}, {"geometry", sb.to_json()}}, &doc);
  Scene s = resolve(doc);
  CHECK(contains(feature(s, ea)->error, "d4 was deleted from \"B\""));
  // Held, as other failures hold theirs: the body's id waits to come back under its name.
  const json held = feature(s, ea)->result.value("held", json::array());
  CHECK_EQ(held.size(), size_t(1));
  // The number is never given again: B's next dimension is d5.
  CHECK_EQ(next_dimension_number(doc), 5);
  sb = sketch_of(doc, b);
  sb.add_constraint(SkConstraint::Type::Distance, {sb.entities[1].id}, 10);
  commands::run("sketch_edit", {{"target", b}, {"geometry", sb.to_json()}}, &doc);
  CHECK((names_of(doc, b) == std::vector<std::string>{"d3", "d5"}));
  CHECK(contains(feature(resolve(doc), ea)->error, "d4 was deleted"));
  // Named again (d5), it works; then B goes altogether.
  commands::run("feature_edit", {{"target", ea}, {"inputs", {{"distance", "d5 / 2"}}}}, &doc);
  CHECK(feature(resolve(doc), ea)->error.empty());
  CHECK_EQ(resolve(doc).all_bodies().front(), held[0]["id"].get<std::string>());  // the same body back
  commands::run("delete", {{"target", b}}, &doc);
  s = resolve(doc);
  CHECK(contains(feature(s, ea)->error, "d5 was deleted with \"B\""));
  CHECK_EQ(feature(s, ea)->result.value("held", json::array()), held);
}

TEST(plan_settles_numbers_that_collide) {
  Document doc = Document::create();
  sketch_cmd(doc, rectangle(0, 0, 40, 20), "A");  // d1, d2
  // A sketch op that arrives with A's numbers (copied geometry): its own expression meant its own dimension.
  Sketch copy = sketch_of(doc, resolve(doc).sketches[0].id);
  copy.constraints[6].expr = "d1 / 2";  // its height: half its width
  json op = make_sketch_op("Copy", {{"base", "xy"}}, copy.to_json());
  Plan plan = plan_ops(doc, {op});
  commit(doc, std::move(plan));
  const Scene s = resolve(doc);
  const Sketch made = Sketch::from_json(s.sketches[1].geometry);
  CHECK_EQ(made.constraints[5].num, 3);
  CHECK_EQ(made.constraints[6].num, 4);
  CHECK_EQ(made.constraints[6].expr, "d3 / 2");
  CHECK_NEAR(made.constraints[6].value, 20, 1e-9);
  // An edit that drops a number (an older build's) gets it back.
  Sketch dropped = made;
  for (auto& c : dropped.constraints) c.num = 0;
  dropped.constraints[5].value = 50;
  commands::run("sketch_edit", {{"target", s.sketches[1].id}, {"geometry", dropped.to_json()}}, &doc);
  CHECK((names_of(doc, s.sketches[1].id) == std::vector<std::string>{"d3", "d4"}));
  CHECK_NEAR(sketch_of(doc, s.sketches[1].id).constraints[6].value, 25, 1e-9);
}

TEST(files_from_before_the_names_are_numbered_once) {
  // Two sketches written as before: no numbers, the second's height naming its own width by id (d14).
  Document doc = Document::create();
  doc.append(make_sketch_op("A", {{"base", "xy"}, {"frame", Frame().to_json()}}, rectangle(0, 0, 40, 20).to_json()));
  doc.append(make_sketch_op("B", {{"base", "xy"}, {"frame", Frame().to_json()}}, rectangle(100, 0, 30, 10, "", "d14 / 2").to_json()));
  commit(doc, plan_regenerate(doc));
  const std::string a = resolve(doc).sketches[0].id, b = resolve(doc).sketches[1].id;
  CHECK((names_of(doc, a) == std::vector<std::string>{"d14", "d15"}));  // the local names still evaluate
  CHECK_NEAR(sketch_of(doc, b).constraints[6].value, 15, 1e-9);
  CHECK(has_unnumbered_dimensions(doc));
  const std::string extrude = first_id(feature_cmd(doc, "extrude", {{"profiles", profile(a, 5, 5)}, {"distance", "5 mm"}, {"operation", "new"}}));
  (void)extrude;
  const size_t ops = doc.ops.size();
  // One step: A keeps d14/d15 (no earlier sketch has them); B, whose 14 and 15 are taken, gets d16/d17 and its
  // expression follows. A's numbers alone regenerate nothing.
  const std::vector<json> edits = number_legacy_dimensions(doc);
  CHECK_EQ(edits.size(), size_t(2));
  Plan plan = plan_ops(doc, edits, false);
  const auto regenerated = plan.report["regenerated"].get<std::vector<std::string>>();
  CHECK(std::find(regenerated.begin(), regenerated.end(), a) == regenerated.end());
  CHECK(std::find(regenerated.begin(), regenerated.end(), extrude) == regenerated.end());
  CHECK(migrate_dimension_numbers(doc));
  CHECK(doc.ops.size() > ops);
  CHECK(!has_unnumbered_dimensions(doc));
  CHECK((names_of(doc, a) == std::vector<std::string>{"d14", "d15"}));
  CHECK((names_of(doc, b) == std::vector<std::string>{"d16", "d17"}));
  CHECK_EQ(sketch_of(doc, b).constraints[6].expr, "d16 / 2");
  CHECK_NEAR(sketch_of(doc, b).constraints[6].value, 15, 1e-9);
  CHECK(!migrate_dimension_numbers(doc));  // once
  CHECK(resolve(doc).unresolved.empty());
  // Now a feature can name B's width.
  const std::string eb = first_id(feature_cmd(doc, "extrude", {{"profiles", profile(b, 105, 5)}, {"distance", "d16 / 10"}, {"operation", "new"}}));
  CHECK(resolve(doc).feature(eb)->error.empty());
  CHECK_NEAR(volume(doc), 40 * 20 * 5 + 30 * 15 * 3, 1e-6);
}

TEST(agents_see_and_use_the_names) {
  Document doc = Document::create();
  const json made = commands::run("sketch", {{"name", "A"}, {"plane", {{"base", "xy"}}}, {"geometry", rectangle(0, 0, 40, 20).to_json()}}, &doc);
  CHECK_EQ(made["dimension_names"]["14"], "d1");
  CHECK_EQ(made["dimension_names"]["15"], "d2");
  const std::string a = made["sketch_id"].get<std::string>();
  const json listed = agent::sketch_details(doc, resolve(doc), {{"sketch", a}, {"section", "constraints"}});
  int named = 0;
  for (const auto& c : listed["items"])
    if (c.contains("name")) {
      ++named;
      CHECK(c["name"] == "d1" || c["name"] == "d2");
    }
  CHECK_EQ(named, 2);
  // A feature value given as a name, as through MCP
  const json extrude = feature_cmd(doc, "extrude", {{"profiles", profile(a, 5, 5)}, {"distance", "d2 / 2"}, {"operation", "new"}});
  CHECK(extrude["errors"].empty());
  CHECK_NEAR(volume(doc), 40 * 20 * 10, 1e-6);
}

CHECK_MAIN()
