#include "opad/doc_size.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <set>
#include <unordered_map>

#include "opad/scene.hpp"

namespace opad::docsize {
namespace {

std::string thousands(std::uint64_t n) {
  std::string s = std::to_string(n);
  for (int i = int(s.size()) - 3; i > 0; i -= 3) s.insert(size_t(i), ",");
  return s;
}

std::string file_name(const std::string& path) {
  const size_t at = path.find_last_of("/\\");
  return at == std::string::npos ? path : path.substr(at + 1);
}

std::string in_quotes(const std::string& s) { return "\"" + s + "\""; }

// Every string that is a body key of the store, or starts with one ("<key>/edge/3"), wherever the record holds it.
void mentioned(const json& j, const std::unordered_map<std::string, size_t>& store, std::set<std::string>& out) {
  if (j.is_string()) {
    const std::string& s = j.get_ref<const std::string&>();
    if (s.size() >= 64 && (s.size() == 64 || !std::isxdigit(static_cast<unsigned char>(s[64])))) {
      const std::string key = s.substr(0, 64);
      if (store.count(key)) out.insert(key);
    }
  } else if (j.is_structured()) {
    for (const auto& v : j) mentioned(v, store, out);
  }
}

// A member by reference (json::value copies: the node pointers below must point into the op itself), null when absent.
const json& field(const json& j, const char* key) {
  static const json none;
  if (!j.is_object()) return none;
  auto it = j.find(key);
  return it == j.end() ? none : *it;
}

void node_keys(const json& nodes, std::vector<std::pair<std::string, const json*>>& out) {
  if (!nodes.is_array()) return;
  for (const auto& n : nodes) {
    if (n.value("type", "") == "body" && n.contains("key") && n["key"].is_string()) out.emplace_back(n["key"].get<std::string>(), &n);
    if (n.contains("children")) node_keys(n["children"], out);
  }
}

void result_keys(const json& result, std::vector<std::pair<std::string, const json*>>& out) {
  if (!result.is_object() || !result.contains("bodies") || !result["bodies"].is_array()) return;
  for (const auto& b : result["bodies"])
    if (b.contains("key") && b["key"].is_string()) out.emplace_back(b["key"].get<std::string>(), &b);
}

std::string op_name(const Op& op, const json& data) {
  if (data.contains("name") && data["name"].is_string() && !data["name"].get<std::string>().empty()) return data["name"].get<std::string>();
  if (op.type == "import") {
    if (data.contains("asset") && data["asset"].is_object()) {
      const std::string p = data["asset"].value("path", data["asset"].value("abs", ""));
      if (!p.empty()) return file_name(p);
    }
    const std::string src = data.value("source", "");
    if (!src.empty()) return file_name(src);
    std::string names;
    for (const auto& n : data.value("nodes", json::array()))
      if (n.contains("name") && n["name"].is_string()) names += (names.empty() ? "" : ", ") + n["name"].get<std::string>();
    if (!names.empty()) return names;
  }
  if (data.contains("kind") && data["kind"].is_string()) return data["kind"].get<std::string>();
  return op.type;
}

std::string describe(const Body& b) {
  std::string what = b.representation == "points" ? "Point cloud " : b.representation == "mesh" ? "Mesh " : "Body ";
  what += in_quotes(b.name.empty() ? b.key.substr(0, 8) : b.name);
  std::string extra;
  if (b.points) extra = thousands(b.points) + " points";
  if (!b.source.empty() && b.source != "design") extra += (extra.empty() ? "from " : ", from ") + file_name(b.source);
  if (!extra.empty()) what += " (" + extra + ")";
  const Use* u = b.uses.empty() ? nullptr : &b.uses.front();
  const std::string step = u ? in_quotes(u->op_name) + (u->op_type == "feature" || u->op_type == "import" ? "" : " (" + u->op_type + ")") : std::string();
  if (b.state == "live") {
    if (!u) what += ": in use";
    else if (u->op_type == "import") what += ": imported by " + step;
    else if (u->op_type == "feature") what += ": result of " + step;
    else what += ": used by " + step;
  } else if (b.state == "deleted") {
    what += ": only " + (u ? step : std::string("a step")) + ", a deleted step, uses it (Restore would need it)";
  } else if (b.state == "superseded") {
    what += ": an earlier result of " + (u ? step : std::string("a step")) + ", replaced by a later change; nothing reads it";
  } else if (b.state == "unreferenced") {
    what += ": no step uses it any more (left by a step removed for good, an undone or cancelled import)";
  } else if (b.state == "linked") {
    what += ": read from its linked file, not stored in the document";
  }
  return what;
}

json body_json(const Body& b) {
  json uses = json::array();
  for (const auto& u : b.uses) {
    json j = {{"op", u.op}, {"op_type", u.op_type}, {"op_name", u.op_name}};
    if (!u.node.empty()) j["node"] = u.node;
    if (!u.node_name.empty()) j["node_name"] = u.node_name;
    uses.push_back(std::move(j));
  }
  json j = {{"key", b.key}, {"name", b.name}, {"state", b.state}, {"bytes", b.bytes}, {"size", format_bytes(b.bytes)}, {"what", b.what}, {"uses", uses}};
  if (!b.representation.empty()) j["representation"] = b.representation;
  if (b.points) j["points"] = b.points;
  if (!b.source.empty()) j["source"] = b.source;
  return j;
}

json category_json(const std::map<std::string, Category>& m) {
  json j = json::object();
  for (const auto& [k, c] : m) j[k] = {{"count", c.count}, {"bytes", c.bytes}, {"size", format_bytes(c.bytes)}};
  return j;
}

}  // namespace

std::string format_bytes(std::uint64_t bytes) {
  char buf[64];
  if (bytes >= (std::uint64_t(1) << 30)) std::snprintf(buf, sizeof buf, "%.2f GB", double(bytes) / double(std::uint64_t(1) << 30));
  else if (bytes >= (std::uint64_t(1) << 20)) std::snprintf(buf, sizeof buf, "%.1f MB", double(bytes) / double(1 << 20));
  else if (bytes >= 1024) std::snprintf(buf, sizeof buf, "%.0f KB", double(bytes) / 1024.0);
  else std::snprintf(buf, sizeof buf, "%llu bytes", static_cast<unsigned long long>(bytes));
  return buf;
}

Report analyze(const Document& doc) {
  Report r;
  r.header = 8 + doc.header.to_json().dump().size() + 1 + 5 + 8;  // "#opad N\n", header, "#ops\n", "#bodies\n"

  // Who names each key: the effective log's uses (live), the log with no tombstones (deleted), every op's raw record.
  std::vector<std::string> deleted_ops;
  const std::vector<EffectiveOp> log = effective_ops(doc, &deleted_ops);
  const std::set<std::string> deleted(deleted_ops.begin(), deleted_ops.end());
  const std::set<std::string> live = doc.live_body_keys(false);
  const std::set<std::string> revivable = doc.live_body_keys(true);
  std::unordered_map<std::string, std::string> names;  // op id -> its name, from the effective data
  for (const auto& e : log) names[e.op->id] = op_name(*e.op, e.data());
  for (const auto& op : doc.ops)
    if (!names.count(op.id)) names[op.id] = op_name(op, op.data);

  std::unordered_map<std::string, std::vector<Use>> uses;  // key -> current uses (live first), then earlier ones
  std::set<std::pair<std::string, std::string>> seen;      // (key, op) once
  auto note = [&](const std::string& key, const std::string& op_id, const std::string& op_type, const json* node) {
    if (!seen.insert({key, op_id}).second) return;
    Use u{op_id, op_type, names[op_id], {}, {}};
    if (node) {
      u.node = node->value("id", "");
      u.node_name = node->value("name", "");
    }
    uses[key].push_back(std::move(u));
  };
  for (const auto& e : log) {  // live and its effective records first
    std::vector<std::pair<std::string, const json*>> keys;
    if (e.op->type == "import") node_keys(field(e.data(), "nodes"), keys);
    else if (e.op->type == "feature" && e.data().contains("result")) result_keys(e.data()["result"], keys);
    for (const auto& [k, n] : keys) note(k, e.op->id, e.op->type, n);
  }
  std::unordered_map<std::string, size_t> store;
  for (size_t i = 0; i < doc.bodies().size(); ++i) store[doc.bodies()[i].key] = i;
  std::set<std::string> any;  // every key an op mentions
  for (const auto& op : doc.ops) {
    std::vector<std::pair<std::string, const json*>> keys;
    std::string owner = op.id, owner_type = op.type;
    if (op.type == "import") node_keys(field(op.data, "nodes"), keys);
    else if (op.type == "feature" && op.data.contains("result")) result_keys(op.data["result"], keys);
    else if (op.type == "regen" && op.data.contains("results") && op.data["results"].is_object()) {
      for (const auto& [target, result] : op.data["results"].items()) {
        std::vector<std::pair<std::string, const json*>> k2;
        result_keys(result, k2);
        const Op* t = doc.find_op(target);
        for (const auto& [k, n] : k2) note(k, target, t ? t->type : "feature", n);
      }
    } else if (op.type == "edit" && op.data.contains("set") && op.data["set"].is_object()) {
      owner = op.data.value("target", op.id);
      const Op* t = doc.find_op(owner);
      owner_type = t ? t->type : "edit";
      const json& set = op.data["set"];
      if (set.contains("result")) result_keys(set["result"], keys);
      if (set.contains("nodes")) node_keys(set["nodes"], keys);
    }
    for (const auto& [k, n] : keys) note(k, owner, owner_type, n);
    std::set<std::string> m;
    mentioned(op.data, store, m);
    for (const auto& k : m) {
      any.insert(k);
      if (!uses.count(k)) note(k, op.id, op.type, nullptr);
    }
  }

  for (const auto& b : doc.bodies()) {
    Body row;
    row.key = b.key;
    row.bytes = Document::entry_bytes(b);
    row.name = b.meta.value("name", "");
    row.representation = b.meta.value("representation", "");
    if (b.meta.contains("points") && b.meta["points"].is_number_integer() && b.meta["points"].get<long long>() > 0) row.points = b.meta["points"].get<std::uint64_t>();
    row.source = b.meta.value("source", "");
    row.state = b.external ? "linked" : live.count(b.key) ? "live" : revivable.count(b.key) ? "deleted" : any.count(b.key) ? "superseded" : "unreferenced";
    if (auto it = uses.find(b.key); it != uses.end()) row.uses = it->second;
    if (row.state == "deleted")  // the deleted step first
      std::stable_partition(row.uses.begin(), row.uses.end(), [&](const Use& u) { return deleted.count(u.op) > 0; });
    if (row.state == "unreferenced") row.uses.clear();
    row.what = describe(row);
    r.bodies += row.bytes;
    auto& c = r.states[row.state];
    ++c.count;
    c.bytes += row.bytes;
    r.body_rows.push_back(std::move(row));
  }
  std::stable_sort(r.body_rows.begin(), r.body_rows.end(), [](const Body& a, const Body& b) { return a.bytes > b.bytes; });

  for (const auto& op : doc.ops) {
    OpRow row;
    row.id = op.id;
    row.type = op.type;
    row.bytes = Document::op_text(op).size() + 1;
    row.state = op.type == "edit" || op.type == "regen" || op.type == "delete" ? "change" : deleted.count(op.id) ? "deleted" : "live";
    const std::string target = op.data.value("target", "");
    if (row.state == "change" && !target.empty() && names.count(target)) row.name = names[target];
    else row.name = names[op.id];
    if (op.type == "edit") row.what = "Change of " + in_quotes(row.name);
    else if (op.type == "regen") row.what = "Regeneration after a change (" + std::to_string(op.data.value("results", json::object()).size()) + " results)";
    else if (op.type == "delete") row.what = "Deletion of " + in_quotes(row.name);
    else row.what = op.type + " " + in_quotes(row.name) + (row.state == "deleted" ? " (deleted step)" : "");
    r.ops += row.bytes;
    auto& c = r.op_types[op.type];
    ++c.count;
    c.bytes += row.bytes;
    r.op_rows.push_back(std::move(row));
  }
  std::stable_sort(r.op_rows.begin(), r.op_rows.end(), [](const OpRow& a, const OpRow& b) { return a.bytes > b.bytes; });

  for (const auto& e : log)
    if (e.op->type == "import" && e.data().contains("asset") && e.data()["asset"].is_object()) {
      const json& a = e.data()["asset"];
      if (a.value("storage", "linked") == "embedded") continue;
      Linked l;
      l.op = e.op->id;
      l.name = names[e.op->id];
      l.path = a.value("path", a.value("abs", ""));
      l.kind = a.value("kind", "");
      if (a.contains("size") && a["size"].is_number()) l.file_bytes = a["size"].get<std::uint64_t>();
      std::vector<std::pair<std::string, const json*>> keys;
      node_keys(field(e.data(), "nodes"), keys);
      l.bodies = int(keys.size());
      r.linked.push_back(std::move(l));
    }

  // Suggestions: a big scan or mesh stored in the document is better linked; tombstones that hold a lot.
  for (const auto& b : r.body_rows) {
    if (b.bytes < (std::uint64_t(10) << 20) || (b.state != "live" && b.state != "deleted")) continue;
    if (b.representation != "points" && b.representation != "mesh") continue;
    const Use* imp = nullptr;
    for (const auto& u : b.uses)
      if (u.op_type == "import") imp = &u;
    if (!imp) continue;
    r.suggestions.push_back({{"kind", "link"}, {"op", imp->op}, {"key", b.key}, {"name", b.name}, {"bytes", b.bytes},
                             {"text", in_quotes(b.name) + " takes " + format_bytes(b.bytes) + " inside the document. Import " +
                                          (b.source.empty() ? std::string("the scan") : file_name(b.source)) +
                                          " linked instead (import with link: true; in the app, Insert > Link as asset) to keep it in its own file."}});
  }
  if (auto it = r.states.find("deleted"); it != r.states.end() && it->second.bytes >= (std::uint64_t(1) << 20))
    r.suggestions.push_back({{"kind", "deleted"}, {"bytes", it->second.bytes},
                             {"text", "Deleted steps keep " + format_bytes(it->second.bytes) + " so Restore can bring them back. Optimise with deleted: true to drop them too."}});
  r.total = r.header + r.ops + r.bodies;
  return r;
}

std::uint64_t estimate(const Document& doc) {
  std::uint64_t n = 32 + doc.header.to_json().dump().size();
  for (const auto& op : doc.ops) n += (op.raw.empty() ? Document::op_text(op).size() : op.raw.size()) + 1;
  for (const auto& b : doc.bodies())
    if (!b.external) n += 6 + b.key.size() + 8 + b.meta.dump().size() + b.text().size();
  return n;
}

std::vector<std::string> plan(const Report& report, const Options& opt) {
  std::vector<std::string> keys;
  for (const auto& b : report.body_rows)
    if ((opt.unreferenced && b.state == "unreferenced") || (opt.superseded && b.state == "superseded") || (opt.deleted && b.state == "deleted"))
      keys.push_back(b.key);
  return keys;
}

std::uint64_t plan_bytes(const Report& report, const std::vector<std::string>& keys) {
  const std::set<std::string> want(keys.begin(), keys.end());
  std::uint64_t n = 0;
  for (const auto& b : report.body_rows)
    if (want.count(b.key)) n += b.bytes;
  return n;
}

json to_json(const Report& r, std::size_t limit) {
  json ops = json::array(), bodies = json::array(), linked = json::array();
  for (const auto& o : r.op_rows) {
    if (limit && ops.size() >= limit) break;
    ops.push_back({{"id", o.id}, {"type", o.type}, {"name", o.name}, {"state", o.state}, {"bytes", o.bytes}, {"size", format_bytes(o.bytes)}, {"what", o.what}});
  }
  for (const auto& b : r.body_rows) {
    if (limit && bodies.size() >= limit) break;
    bodies.push_back(body_json(b));
  }
  for (const auto& l : r.linked)
    linked.push_back({{"op", l.op}, {"name", l.name}, {"path", l.path}, {"kind", l.kind}, {"file_bytes", l.file_bytes}, {"size", format_bytes(l.file_bytes)}, {"bodies", l.bodies}});
  const auto cat = [&](const char* s) {
    auto it = r.states.find(s);
    return it == r.states.end() ? Category{} : it->second;
  };
  const Category unref = cat("unreferenced"), sup = cat("superseded"), del = cat("deleted");
  json reclaim = {{"unreferenced", {{"count", unref.count}, {"bytes", unref.bytes}}},
                  {"superseded", {{"count", sup.count}, {"bytes", sup.bytes}}},
                  {"deleted", {{"count", del.count}, {"bytes", del.bytes}, {"note", "only with deleted: true (Restore can no longer bring those steps back)"}}},
                  {"default_bytes", unref.bytes + sup.bytes}};
  std::string summary = "The file is " + format_bytes(r.total) + ": body store " + format_bytes(r.bodies) + " in " +
                        std::to_string(r.body_rows.size()) + " entries, op log " + format_bytes(r.ops) + " in " + std::to_string(r.op_rows.size()) + " ops.";
  if (unref.bytes + sup.bytes > 0)
    summary += " Optimising saves " + format_bytes(unref.bytes + sup.bytes) + " (unreferenced " + format_bytes(unref.bytes) + ", superseded results " +
               format_bytes(sup.bytes) + ").";
  if (!r.body_rows.empty() && r.body_rows.front().bytes * 4 >= r.total)
    summary += " Biggest: " + r.body_rows.front().what + ", " + format_bytes(r.body_rows.front().bytes) + ".";
  if (r.total > kHostLimit && r.total - unref.bytes - sup.bytes > kHostLimit)
    summary += " Even after optimising it is over the 100 MB that GitHub accepts per file.";
  return {{"total", r.total}, {"size", format_bytes(r.total)}, {"header", r.header}, {"ops_bytes", r.ops}, {"bodies_bytes", r.bodies},
          {"op_count", r.op_rows.size()}, {"body_count", r.body_rows.size()},
          {"op_types", category_json(r.op_types)}, {"body_states", category_json(r.states)},
          {"ops", ops}, {"bodies", bodies}, {"linked", linked}, {"reclaimable", reclaim}, {"suggestions", r.suggestions},
          {"over_host_limit", r.total > kHostLimit}, {"host_limit", kHostLimit}, {"summary", summary}};
}

json optimize(Document& doc, const Options& opt, bool dry_run, std::vector<RemovedBody>* removed) {
  const Report r = analyze(doc);
  const std::vector<std::string> keys = plan(r, opt);
  std::map<std::string, Category> by;
  json entries = json::array();
  const std::set<std::string> taking(keys.begin(), keys.end());
  for (const auto& b : r.body_rows)
    if (taking.count(b.key)) {
      auto& c = by[b.state];
      ++c.count;
      c.bytes += b.bytes;
      if (entries.size() < 20) entries.push_back(body_json(b));
    }
  const std::uint64_t saved = plan_bytes(r, keys);
  if (!dry_run && !keys.empty()) {
    auto gone = doc.take_bodies(keys);
    if (removed) *removed = std::move(gone);
  }
  std::string summary = keys.empty() ? "Nothing to remove: every body entry is in use." :
                        std::string(dry_run ? "Would remove " : "Removed ") + std::to_string(keys.size()) + " body entries, " + format_bytes(saved) +
                        ": " + format_bytes(r.total) + " -> " + format_bytes(r.total - saved) + ".";
  if (!opt.deleted)
    if (auto it = r.states.find("deleted"); it != r.states.end() && it->second.count)
      summary += " Deleted steps still keep " + format_bytes(it->second.bytes) + " (deleted: true drops it; Restore then cannot bring them back).";
  if (r.total - saved > kHostLimit) summary += " Still over the 100 MB GitHub accepts per file.";
  return {{"before", r.total}, {"after", r.total - saved}, {"saved", saved}, {"before_size", format_bytes(r.total)},
          {"after_size", format_bytes(r.total - saved)}, {"saved_size", format_bytes(saved)}, {"removed", category_json(by)},
          {"count", keys.size()}, {"entries", entries}, {"dry_run", dry_run}, {"summary", summary}};
}

}  // namespace opad::docsize
