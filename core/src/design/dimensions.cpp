#include "opad/design/dimensions.hpp"

#include <algorithm>
#include <map>
#include <set>

#include "opad/design/feature.hpp"
#include "opad/document.hpp"
#include "opad/scene.hpp"

namespace opad::design {

namespace {

bool ident_char(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }

int record_num(const json& rec) {
  const auto n = rec.find("num");
  return n != rec.end() && n->is_number_integer() ? std::max(0, n->get<int>()) : 0;
}

bool dimension_record(const json& rec) {
  if (!rec.is_object() || rec.value("deleted", false)) return false;
  const auto t = rec.find("type");
  if (t == rec.end() || !t->is_string()) return false;
  try {
    return SkConstraint::type_from_name(t->get<std::string>()) >= SkConstraint::Type::Distance;
  } catch (const std::exception&) {
    return false;  // a later build's kind
  }
}

int record_id(const json& rec) {
  const auto i = rec.find("id");
  return i != rec.end() && i->is_number_integer() ? i->get<int>() : 0;
}

// The constraint record arrays of a geometry (whole, or an edit's delta: its records and its more_constraints list).
template <class G, class F> void each_list(G& geometry, F f) {
  if (!geometry.is_object()) return;
  for (const char* key : {"constraints", "more_constraints"})
    if (const auto it = geometry.find(key); it != geometry.end() && it->is_array()) f(*it);
}

// Every dimension record an op writes, with the sketch it belongs to.
template <class F> void each_dimension(const Op& op, F f) {
  const json& d = op.data;
  auto lists = [&](const json& geometry, const std::string& sketch) {
    each_list(geometry, [&](const json& list) {
      for (const auto& rec : list)
        if (dimension_record(rec)) f(sketch, rec);
    });
  };
  if (op.type == "sketch") {
    if (d.contains("geometry")) lists(d["geometry"], op.id);
    if (d.contains("result") && d["result"].is_object() && d["result"].contains("geometry")) lists(d["result"]["geometry"], op.id);
  } else if (op.type == "edit") {
    const auto set = d.find("set");
    if (set == d.end() || !set->is_object()) return;
    const std::string target = d.value("target", "");
    for (const char* key : {"geometry", "geometry_delta"})
      if (set->contains(key)) lists((*set)[key], target);
  } else if (op.type == "regen") {
    const auto results = d.find("results");
    if (results == d.end() || !results->is_object()) return;
    for (const auto& [target, result] : results->items())
      if (result.is_object() && result.contains("geometry")) lists(result["geometry"], target);
  }
}

// The d<N> a geometry's expressions write: dimensions, pattern values, equation curves (never the pictures: megabytes).
void geometry_numbers(const json& geometry, std::set<int>& out) {
  if (!geometry.is_object()) return;
  each_list(geometry, [&](const json& list) {
    for (const auto& rec : list)
      if (rec.is_object())
        if (const auto e = rec.find("expr"); e != rec.end() && e->is_string()) dimension_numbers_in(e->get<std::string>(), out);
  });
  if (const auto p = geometry.find("patterns"); p != geometry.end()) dimension_numbers_in(p->dump(), out);
  if (const auto list = geometry.find("entities"); list != geometry.end() && list->is_array())
    for (const auto& e : *list)
      if (e.is_object() && e.contains("equation")) dimension_numbers_in(e["equation"].dump(), out);
}

void strings_numbers(const json& v, std::set<int>& out) {
  if (v.is_string()) dimension_numbers_in(v.get<std::string>(), out);
  else if (v.is_array() || v.is_object())
    for (const auto& x : v) strings_numbers(x, out);
}

// The d<N> an op's expressions (or a parameter's name) write, from its data as given or as edits leave it.
void op_numbers(const std::string& type, const json& d, std::set<int>& out) {
  if (type == "param") {
    for (const char* key : {"expr", "name"})
      if (d.contains(key) && d[key].is_string()) dimension_numbers_in(d[key].get<std::string>(), out);
  } else if (type == "feature") {
    if (d.contains("inputs")) strings_numbers(d["inputs"], out);
    if (d.contains("suppress_if")) strings_numbers(d["suppress_if"], out);
  } else if (type == "sketch") {
    if (d.contains("geometry")) geometry_numbers(d["geometry"], out);
  } else if (type == "edit" && d.contains("set") && d["set"].is_object()) {
    const json& set = d["set"];
    for (const char* key : {"expr", "name", "inputs", "suppress_if"})
      if (set.contains(key)) strings_numbers(set[key], out);
    for (const char* key : {"geometry", "geometry_delta"})
      if (set.contains(key)) geometry_numbers(set[key], out);
  }
}

// `rec` with "num" set, written where Sketch::to_json writes it (before "value"), so a later round trip changes nothing.
void set_num(json& rec, int num) {
  if (rec.contains("num")) {
    rec["num"] = num;
    return;
  }
  json out = json::object();
  bool placed = false;
  for (auto& [k, v] : rec.items()) {
    if (k == "value" && !placed) {
      out["num"] = num;
      placed = true;
    }
    out[k] = std::move(v);
  }
  if (!placed) out["num"] = num;
  rec = std::move(out);
}

std::string sketch_label(const Document& doc, const std::string& sketch) {
  if (const Op* op = doc.find_op(sketch)) {
    const std::string name = op->data.value("name", "");
    if (!name.empty()) return "\"" + name + "\"";
  }
  return "a sketch";
}

}  // namespace

std::string dimension_name(int num) { return "d" + std::to_string(num); }

int dimension_number(const std::string& name) {
  if (name.size() < 2 || name.size() > 10 || name[0] != 'd' || name[1] < '1' || name[1] > '9') return 0;
  long long n = 0;
  for (size_t i = 1; i < name.size(); ++i) {
    if (name[i] < '0' || name[i] > '9') return 0;
    n = n * 10 + (name[i] - '0');
  }
  return n > 2000000000 ? 0 : int(n);
}

void dimension_numbers_in(const std::string& text, std::set<int>& out) {
  const size_t n = text.size();
  for (size_t i = 0; i < n; ++i) {
    if (text[i] != 'd' || (i > 0 && (ident_char(text[i - 1]) || text[i - 1] == '.'))) continue;
    size_t j = i + 1;
    while (j < n && text[j] >= '0' && text[j] <= '9') ++j;
    if (j == i + 1 || (j < n && ident_char(text[j]))) continue;
    if (const int num = dimension_number(text.substr(i, j - i))) out.insert(num);
    i = j - 1;
  }
}

void expression_numbers(const std::string& op_type, const json& data, std::set<int>& out) { op_numbers(op_type, data, out); }

void each_numbered_dimension(const json& geometry, const std::function<void(int, const json&)>& f) {
  each_list(geometry, [&](const json& list) {
    for (const auto& rec : list)
      if (dimension_record(rec))
        if (const int num = record_num(rec)) f(num, rec);
  });
}

std::map<int, std::string> dimension_owners(const Document& doc, const std::set<int>& nums) {
  std::map<int, std::string> out;
  if (nums.empty()) return out;
  for (const auto& op : doc.ops)
    each_dimension(op, [&](const std::string& sketch, const json& rec) {
      if (const int num = record_num(rec); nums.count(num)) out[num] = sketch;
    });
  return out;
}

int highest_dimension_number(const Document& doc) {
  int top = 0;
  std::set<int> named;
  for (const auto& op : doc.ops) {
    each_dimension(op, [&](const std::string&, const json& rec) { top = std::max(top, record_num(rec)); });
    op_numbers(op.type, op.data, named);
  }
  if (!named.empty()) top = std::max(top, *named.rbegin());
  return top;
}

bool number_dimensions(Sketch& sk, int& next) {
  for (const auto& c : sk.constraints)
    if (c.is_dimension()) next = std::max(next, c.num + 1);
  next = std::max(next, 1);
  std::set<int> seen;
  bool changed = false;
  for (auto& c : sk.constraints) {
    if (!c.is_dimension()) continue;
    if (c.num <= 0 || !seen.insert(c.num).second) {
      c.num = next++;
      seen.insert(c.num);
      changed = true;
    }
  }
  return changed;
}

void settle_dimension_numbers(const Document& doc, std::vector<json>& new_ops) {
  auto touches = [](const json& op) {
    const std::string type = op.value("op", "");
    if (type == "sketch") return op.contains("geometry");
    return type == "edit" && op.contains("set") && op["set"].is_object() && (op["set"].contains("geometry") || op["set"].contains("geometry_delta"));
  };
  if (std::none_of(new_ops.begin(), new_ops.end(), touches)) return;
  using Key = std::pair<std::string, int>;  // sketch, constraint id
  std::map<int, std::set<Key>> owners;      // number -> every constraint the log ever gave it
  std::map<Key, int> latest;                // constraint -> its number, last in log order
  int top = 0;
  std::set<int> named;
  for (const auto& op : doc.ops) {
    each_dimension(op, [&](const std::string& sketch, const json& rec) {
      if (const int num = record_num(rec)) {
        const Key key{sketch, record_id(rec)};
        owners[num].insert(key);
        latest[key] = num;
        top = std::max(top, num);
      }
    });
    op_numbers(op.type, op.data, named);
  }
  // Only names the document already holds stay free (a removed dimension's users must not get a new one by its name);
  // what the new ops write may well be the numbers they are about to take (a sketch whose height is "d1 / 2").
  if (!named.empty()) top = std::max(top, *named.rbegin());
  auto held_by_others = [&](int num, const Key& key) {
    const auto it = owners.find(num);
    return it != owners.end() && std::any_of(it->second.begin(), it->second.end(), [&](const Key& k) { return k != key; });
  };
  auto other_sketch = [&](int num, const std::string& sketch) {
    const auto it = owners.find(num);
    return it != owners.end() && std::any_of(it->second.begin(), it->second.end(), [&](const Key& k) { return k.first != sketch; });
  };
  for (auto& op : new_ops) {
    if (!touches(op)) continue;
    const bool fresh = op.value("op", "") == "sketch";
    const std::string sketch = fresh ? op.value("id", "") : op.value("target", "");
    std::vector<json*> geometries;
    if (fresh) geometries.push_back(&op["geometry"]);
    else
      for (const char* key : {"geometry", "geometry_delta"})
        if (op["set"].contains(key)) geometries.push_back(&op["set"][key]);
    std::map<std::string, std::string> renames;  // d<old> -> d<new>: a number another sketch holds, taken by this op
    for (json* geometry : geometries)
      each_list(*geometry, [&](json& list) {
        for (auto& rec : list) {
          if (!dimension_record(rec)) continue;
          const Key key{sketch, record_id(rec)};
          const int num = record_num(rec);
          const auto before = latest.find(key);
          int want;
          if (num > 0 && !held_by_others(num, key)) want = num;
          else if (before != latest.end() && !held_by_others(before->second, key)) want = before->second;
          else want = ++top;
          if (num > 0 && want != num && other_sketch(num, sketch)) renames[dimension_name(num)] = dimension_name(want);
          if (want != num) set_num(rec, want);
          owners[want].insert(key);
          latest[key] = want;
          top = std::max(top, want);
        }
      });
    if (renames.empty()) continue;
    for (json* geometry : geometries)
      each_list(*geometry, [&](json& list) {
        for (auto& rec : list)
          if (rec.is_object() && rec.contains("expr") && rec["expr"].is_string()) rec["expr"] = expr_rename(rec["expr"].get<std::string>(), renames);
      });
  }
}

bool has_unnumbered_dimensions(const Document& doc) {
  bool any = false;  // only a record without a number can leave a live dimension without one (no replay needed otherwise)
  for (const auto& op : doc.ops)
    each_dimension(op, [&](const std::string&, const json& rec) { any |= record_num(rec) == 0; });
  if (!any) return false;
  for (const auto& e : effective_ops(doc)) {
    if (e.op->type != "sketch") continue;
    bool unnumbered = false;
    const json geometry = solved_geometry(e.data());
    each_list(geometry, [&](const json& list) {
      for (const auto& rec : list) unnumbered |= dimension_record(rec) && record_num(rec) == 0;
    });
    if (unnumbered) return true;
  }
  return false;
}

std::vector<json> number_legacy_dimensions(const Document& doc) {
  std::set<int> taken;  // numbers the log gave, and parameters called d<N>
  for (const auto& op : doc.ops) {
    each_dimension(op, [&](const std::string&, const json& rec) {
      if (const int num = record_num(rec)) taken.insert(num);
    });
    if (op.type == "param" || (op.type == "edit" && op.data.contains("set")))
      if (const int num = dimension_number(op.type == "param" ? op.data.value("name", "") : op.data["set"].value("name", ""))) taken.insert(num);
  }
  struct Legacy {
    std::string id;
    Sketch sk;
    json base;
    std::map<int, int> nums;  // constraint id -> number (0 until the second pass)
  };
  std::vector<Legacy> legacy;
  for (const auto& e : effective_ops(doc)) {
    if (e.op->type != "sketch") continue;
    Legacy l{e.op->id, {}, {}, {}};
    try {
      l.sk = Sketch::from_json(solved_geometry(e.data()));
    } catch (const std::exception&) {
      continue;  // a sketch that does not read is left as it is
    }
    for (const auto& c : l.sk.constraints)
      if (c.is_dimension() && c.num == 0) l.nums[c.id] = 0;
    if (l.nums.empty()) continue;
    l.base = l.sk.to_json();
    legacy.push_back(std::move(l));
  }
  // Each keeps its old number where no earlier sketch (in the timeline) has it, so most names stay as they were shown.
  for (auto& l : legacy)
    for (auto& [id, num] : l.nums)
      if (taken.insert(id).second) num = id;
  int top = taken.empty() ? 0 : *taken.rbegin();
  std::vector<json> out;
  for (auto& l : legacy) {
    std::map<std::string, std::string> renames;  // the sketch's own d<id> -> d<num>
    for (auto& [id, num] : l.nums) {
      if (!num) num = ++top;
      if (num != id) renames["d" + std::to_string(id)] = dimension_name(num);
    }
    for (auto& c : l.sk.constraints) {
      if (!c.is_dimension()) continue;
      if (const auto it = l.nums.find(c.id); it != l.nums.end()) c.num = it->second;
      if (!c.expr.empty()) c.expr = expr_rename(c.expr, renames);
    }
    const json delta = sketch_delta(l.base, l.sk.to_json());
    if (!delta.empty()) out.push_back(make_edit_op(l.id, {{"geometry_delta", delta}}));
  }
  return out;
}

bool migrate_dimension_numbers(Document& doc, const std::string& author) {
  std::vector<json> ops = number_legacy_dimensions(doc);
  if (ops.empty()) return false;
  commit(doc, plan_ops(doc, std::move(ops), false), author);
  return true;
}

ParamDef dimension_def(const json& record, const std::string& sketch_id) {
  const bool angle = record.value("type", "") == SkConstraint::type_name(SkConstraint::Type::Angle);
  const double value = record.contains("value") && record["value"].is_number() ? record["value"].get<double>() : 0.0;
  return {"dim:" + sketch_id, dimension_name(record_num(record)), json(value).dump() + (angle ? " rad" : " mm"), {}, {}};
}

ParamDef refused_dimension_def(int num, const std::string& sketch_id, const std::string& why) {
  return {"dim:" + sketch_id, dimension_name(num), "0", {}, why};
}

json sketch_dimension_names(const Document& doc, const std::string& sketch) {
  std::map<int, int> nums;  // constraint id -> number
  auto read = [&](const json& geometry, bool whole) {
    if (whole) nums.clear();
    each_list(geometry, [&](const json& list) {
      for (const auto& rec : list) {
        if (!rec.is_object()) continue;
        if (rec.value("deleted", false)) nums.erase(record_id(rec));
        else if (dimension_record(rec) && record_num(rec)) nums[record_id(rec)] = record_num(rec);
      }
    });
  };
  for (const auto& op : doc.ops) {
    if (op.id == sketch && op.type == "sketch" && op.data.contains("geometry")) read(op.data["geometry"], true);
    else if (op.type == "edit" && op.data.value("target", "") == sketch && op.data.contains("set") && op.data["set"].is_object()) {
      if (op.data["set"].contains("geometry")) read(op.data["set"]["geometry"], true);
      if (op.data["set"].contains("geometry_delta")) read(op.data["set"]["geometry_delta"], false);
    }
  }
  json out = json::object();
  for (const auto& [id, num] : nums) out[std::to_string(id)] = dimension_name(num);
  return out;
}

json named_constraint_records(json records) {
  if (records.is_array())
    for (auto& rec : records)
      if (dimension_record(rec))
        if (const int num = record_num(rec)) rec["name"] = dimension_name(num);
  return records;
}

ParamTable scene_parameters(const Scene& scene, const std::string& before, const std::string& unit) {
  std::vector<ParamDef> defs;
  std::set<std::string> params;
  for (const auto& p : scene.params) {
    defs.push_back({p.id, p.name, p.expr, p.comment, {}});
    params.insert(p.name);
  }
  bool later = false;
  for (const auto& sk : scene.sketches) {
    later |= !before.empty() && sk.id == before;
    for (const auto& rec : constraint_records(sk.geometry)) {
      if (!dimension_record(rec) || !record_num(rec) || params.count(dimension_name(record_num(rec)))) continue;
      if (!later) defs.push_back(dimension_def(rec, sk.id));
      else
        defs.push_back(refused_dimension_def(record_num(rec), sk.id,
                                             dimension_name(record_num(rec)) + " is a dimension of \"" + sk.name + "\", which comes later in the timeline"));
    }
  }
  return ParamTable(std::move(defs), unit.empty() ? scene.units : unit);
}

std::string fingerprint_text(const json& geometry) {
  if (!geometry.is_object()) return geometry.dump();
  bool numbered = false;
  each_list(geometry, [&](const json& list) {
    for (const auto& rec : list) numbered |= rec.is_object() && rec.contains("num");
  });
  if (!numbered) return geometry.dump();
  // As json::dump() writes it (compact, in order), with each constraint record's "num" left out.
  std::string out = "{";
  bool first = true;
  for (const auto& [key, value] : geometry.items()) {
    if (!first) out += ',';
    first = false;
    out += json(key).dump() + ':';
    if ((key != "constraints" && key != "more_constraints") || !value.is_array()) {
      out += value.dump();
      continue;
    }
    json list = json::array();
    for (const auto& rec : value) {
      if (!rec.is_object() || !rec.contains("num")) {
        list.push_back(rec);
        continue;
      }
      json copy = rec;
      copy.erase("num");
      list.push_back(std::move(copy));
    }
    out += list.dump();
  }
  return out + "}";
}

}  // namespace opad::design
