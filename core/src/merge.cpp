#include "opad/merge.hpp"
#include "opad/repo_readme.hpp"

#include <OSD_Parallel.hxx>

#include <algorithm>
#include <cstdio>
#include <cctype>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace opad {
namespace {
size_t record_hash(const Op& o) {
  return o.raw.empty() ? std::hash<std::string>{}(o.data.dump()) : std::hash<std::string_view>{}(o.raw);
}
bool design_type(const std::string& type) { return type == "param" || type == "sketch" || type == "feature" || type == "regen"; }
}  // namespace

Manifest Manifest::of(const Document& d) {
  Manifest m;
  m.uuid = d.header.uuid;
  m.header = d.header.to_json().dump();
  m.ops.reserve(d.ops.size());
  for (const auto& o : d.ops) m.ops.emplace_back(o.id, record_hash(o));
  for (const auto& b : d.bodies()) m.bodies.insert(b.key);
  return m;
}

const char* relation_name(Relation r) {
  switch (r) {
    case Relation::same: return "same";
    case Relation::extends: return "extends";
    case Relation::rewritten: return "rewritten";
    default: return "other";
  }
}

Relation relation(const Manifest& base, const Document& version) {
  if (version.header.uuid != base.uuid) return Relation::other;
  if (version.header.to_json().dump() != base.header) return Relation::rewritten;
  std::unordered_set<std::string_view> ids;
  for (const auto& [id, hash] : base.ops) ids.insert(id);
  size_t next = 0;
  for (const auto& o : version.ops) {
    if (!ids.count(o.id)) continue;  // new
    if (next >= base.ops.size() || o.id != base.ops[next].first || record_hash(o) != base.ops[next].second) return Relation::rewritten;
    ++next;
  }
  if (next < base.ops.size()) return Relation::rewritten;
  return version.ops.size() == base.ops.size() ? Relation::same : Relation::extends;
}

json MergeConflict::to_json() const { return {{"target", target}, {"field", field}, {"ours", ours}, {"theirs", theirs}}; }

bool derived_conflict(const MergeConflict& c, const Document& ours, const Document& theirs) {
  const Op* o = ours.find_op(c.ours);
  const Op* t = theirs.find_op(c.theirs);
  return (o && o->type == "regen") || (t && t->type == "regen");
}

std::vector<MergeConflict> source_conflicts(const std::vector<MergeConflict>& conflicts, const Document& ours, const Document& theirs, size_t* derived) {
  std::vector<MergeConflict> out;
  size_t left = 0;
  for (const auto& c : conflicts) {
    if (derived_conflict(c, ours, theirs)) ++left;
    else out.push_back(c);
  }
  if (derived) *derived = left;
  return out;
}

std::vector<std::pair<std::string, std::string>> op_effects(const json& op) {
  std::vector<std::pair<std::string, std::string>> out;
  const std::string kind = op.contains("op") && op["op"].is_string() ? op["op"].get<std::string>() : std::string();
  const std::string target = op.contains("target") && op["target"].is_string() ? op["target"].get<std::string>() : std::string();
  if (kind == "regen") {
    if (op.contains("results") && op["results"].is_object())
      for (const auto& [key, value] : op["results"].items()) out.emplace_back(key, "geometry");
  } else if (kind == "param") {
    out.emplace_back("parameter:" + op.value("name", ""), "*");
  } else if (kind == "edit") {
    if (op.contains("set") && op["set"].is_object())
      for (const auto& [key, value] : op["set"].items())
        out.emplace_back(target, key == "geometry_delta" || key == "geometry" || key == "result" || key == "inputs" || key == "plane" ? "geometry" : key);
  } else if (kind == "properties") {  // part properties are set key by key: different ones on one part do not collide
    if (op.contains("set") && op["set"].is_object())
      for (const auto& [key, value] : op["set"].items()) out.emplace_back(target, "property:" + key);
  } else if (kind == "delete") {
    out.emplace_back(target, "*");
  } else if (!target.empty()) {
    for (const auto& [key, value] : op.items())
      if (key != "op" && key != "id" && key != "ts" && key != "by" && key != "target") out.emplace_back(target, key);
  }
  return out;
}

json op_effect(const json& op, const std::string& target, const std::string& field) {
  const json kind = op.contains("op") ? op["op"] : json();
  const std::string type = kind.is_string() ? kind.get<std::string>() : std::string();
  if (type == "delete") return json::array({kind, nullptr});
  if (type == "param") {
    json rest = op;
    for (const char* k : {"id", "ts", "by"}) rest.erase(k);
    return json::array({kind, rest});
  }
  if (type == "regen") return json::array({kind, op.contains("results") && op["results"].is_object() ? op["results"].value(target, json()) : json()});
  if (type == "edit") {
    json values = json::object();
    if (op.contains("set") && op["set"].is_object())
      for (const auto& [key, value] : op["set"].items())
        if ((key == "geometry_delta" || key == "geometry" || key == "result" || key == "inputs" || key == "plane" ? "geometry" : key) == field) values[key] = value;
    return json::array({kind, values});
  }
  if (type == "properties" && field.rfind("property:", 0) == 0) {  // the value it sets for that property
    const std::string key = field.substr(9);
    return json::array({kind, op.contains("set") && op["set"].is_object() ? op["set"].value(key, json()) : json()});
  }
  return json::array({kind, op.contains(field) ? op[field] : json()});
}

bool same_effect(const json& a, const std::string& fieldA, const json& b, const std::string& fieldB, const std::string& target) {
  return fieldA == fieldB && op_effect(a, target, fieldA) == op_effect(b, target, fieldB);
}

MergePlan plan_merge(const Manifest& base, const Document& ours, const Document& theirs) {
  MergePlan p;
  p.theirs = relation(base, theirs);
  if (p.theirs == Relation::other) { p.error = "the file is another document"; return p; }
  if (p.theirs == Relation::rewritten) { p.error = "the history in the file was rewritten"; return p; }
  // A session only appends to what it read or wrote, or undoes: undone past that, its log no longer continues the base.
  const size_t n = base.ops.size();
  bool continues = ours.header.uuid == base.uuid && ours.ops.size() >= n;
  for (size_t i = 0; continues && i < n; ++i) continues = ours.ops[i].id == base.ops[i].first;
  if (!continues) { p.error = "changes saved before were undone"; return p; }
  p.appended = theirs.ops.size() >= n;
  for (size_t i = 0; p.appended && i < n; ++i) p.appended = theirs.ops[i].id == base.ops[i].first;
  std::unordered_map<std::string_view, size_t> fresh;  // theirs' ops the base lacks
  std::unordered_set<std::string_view> baseIds;
  for (const auto& [id, hash] : base.ops) baseIds.insert(id);
  for (size_t i = 0; i < theirs.ops.size(); ++i)
    if (!baseIds.count(theirs.ops[i].id)) fresh.emplace(theirs.ops[i].id, i);
  std::unordered_set<size_t> both;
  for (size_t i = n; i < ours.ops.size(); ++i) {
    const auto it = fresh.find(ours.ops[i].id);
    if (it == fresh.end()) { p.mine.push_back(i); continue; }
    if (theirs.ops[it->second].raw != ours.ops[i].raw) { p.error = "both versions hold a different operation " + ours.ops[i].id; return p; }
    p.shared = true;
    both.insert(it->second);
  }
  p.incoming = fresh.size() - both.size();
  // Conflicts: what ours' unsaved ops and theirs' new ones both change.
  std::map<std::string, std::vector<std::pair<std::string, const Op*>>> changed;  // target -> (field, theirs op)
  std::unordered_map<std::string_view, const std::string*> types;
  for (const auto& o : theirs.ops) types.emplace(o.id, &o.type);
  for (size_t i : p.mine) types.emplace(ours.ops[i].id, &ours.ops[i].type);
  auto design = [&](const Op& o) {
    if (design_type(o.type)) return true;
    if (o.type != "edit" && o.type != "delete") return false;
    const auto it = types.find(o.data.value("target", ""));
    return it != types.end() && design_type(*it->second);
  };
  bool theirsDesign = false, oursDesign = false;
  for (size_t i = 0; i < theirs.ops.size(); ++i) {
    if (baseIds.count(theirs.ops[i].id) || both.count(i)) continue;
    theirsDesign = theirsDesign || design(theirs.ops[i]);
    for (auto& [target, field] : op_effects(theirs.ops[i].data)) changed[target].emplace_back(field, &theirs.ops[i]);
  }
  std::set<std::tuple<std::string, std::string, std::string, std::string>> seen;
  for (size_t i : p.mine) {
    oursDesign = oursDesign || design(ours.ops[i]);
    for (const auto& [target, field] : op_effects(ours.ops[i].data)) {
      const auto it = changed.find(target);
      if (it == changed.end()) continue;
      for (const auto& [other, op] : it->second)
        if ((field == other || field == "*" || other == "*") && !same_effect(ours.ops[i].data, field, op->data, other, target)) {
          MergeConflict c{target, field == "*" ? other : field, ours.ops[i].id, op->id};
          if (seen.emplace(c.target, c.field, c.ours, c.theirs).second) p.conflicts.push_back(std::move(c));
        }
    }
  }
  p.design = theirsDesign && oursDesign;
  return p;
}

void apply_merge(Document& ours, Document& theirs, const MergePlan& plan, const std::vector<std::string>& theirs_bodies) {
  if (!plan.error.empty()) throw Error("cannot merge: " + plan.error);
  for (size_t i : plan.mine)
    if (i >= ours.ops.size()) throw Error("cannot merge: the plan is out of date");
  ours.arrange_bodies(theirs_bodies, theirs, true);
  std::vector<Op> log = std::move(theirs.ops);
  theirs.ops.clear();
  log.reserve(log.size() + plan.mine.size());
  for (size_t i : plan.mine) log.push_back(std::move(ours.ops[i]));
  ours.ops = std::move(log);
  ours.dirty = true;
}

bool changes_design(const Document& base, const Document& version) {
  std::unordered_set<std::string_view> old;
  for (const auto& o : base.ops) old.insert(o.id);
  std::unordered_map<std::string_view, const std::string*> types;
  for (const auto& o : version.ops) types.emplace(o.id, &o.type);
  for (const auto& o : version.ops) {
    if (old.count(o.id)) continue;
    if (design_type(o.type)) return true;
    if (o.type != "edit" && o.type != "delete") continue;
    const auto it = types.find(o.data.value("target", ""));
    if (it != types.end() && design_type(*it->second)) return true;
  }
  return false;
}

RestorePlan plan_restore(const Document& current, const Document& version) {
  RestorePlan p;
  if (version.header.uuid != current.header.uuid) {
    p.problem = RestorePlan::Problem::other_document;
    return p;
  }
  std::unordered_map<std::string_view, const Op*> at;
  for (const auto& o : current.ops) at.emplace(o.id, &o);
  std::unordered_set<std::string_view> kept;
  for (const auto& o : version.ops) {
    const auto it = at.find(o.id);
    const bool same = it != at.end() && (!o.raw.empty() && !it->second->raw.empty() ? o.raw == it->second->raw : o.data == it->second->data);
    if (!same) {
      p.problem = RestorePlan::Problem::not_ancestor;
      p.op = o.id;
      return p;
    }
    kept.insert(o.id);
  }
  std::unordered_set<std::string_view> later;
  for (const auto& o : current.ops)
    if (!kept.count(o.id)) later.insert(o.id);
  p.later = later.size();
  if (!p.later) {
    p.problem = RestorePlan::Problem::current;
    return p;
  }
  for (const auto& o : current.ops) {
    if (!later.count(o.id)) continue;
    if ((o.type == "delete" || o.type == "edit") && later.count(o.data.value("target", ""))) continue;  // gone with its target
    p.tombstones.push_back(o.id);
  }
  for (const auto& b : version.bodies())
    if (!current.has_body(b.key)) p.bodies.push_back(b.key);
  return p;
}

void apply_restore(Document& current, Document& version, const RestorePlan& plan, const std::string& author) {
  if (plan.problem != RestorePlan::Problem::none) throw Error("cannot restore this version as new changes");
  if (!plan.bodies.empty()) {
    std::vector<std::string> keys = current.body_keys();
    keys.insert(keys.end(), plan.bodies.begin(), plan.bodies.end());
    current.arrange_bodies(keys, version, true);
  }
  for (const auto& id : plan.tombstones) current.append(json{{"op", "delete"}, {"target", id}}, author);
  current.dirty = true;
}

// ---------------------------------------------------------------- the git driver (tools/opad_merge.py, rule for rule)
namespace {
// Python's str.strip(): ASCII whitespace, the separators 0x1c-0x1f and the Unicode spaces (the text is valid UTF-8).
std::string_view py_strip(std::string_view s) {
  static constexpr std::string_view wide[] = {
      "\xc2\x85", "\xc2\xa0", "\xe1\x9a\x80", "\xe2\x80\x80", "\xe2\x80\x81", "\xe2\x80\x82", "\xe2\x80\x83",
      "\xe2\x80\x84", "\xe2\x80\x85", "\xe2\x80\x86", "\xe2\x80\x87", "\xe2\x80\x88", "\xe2\x80\x89", "\xe2\x80\x8a",
      "\xe2\x80\xa8", "\xe2\x80\xa9", "\xe2\x80\xaf", "\xe2\x81\x9f", "\xe3\x80\x80"};
  auto space = [](std::string_view t, bool front) -> size_t {
    if (t.empty()) return 0;
    const unsigned char c = static_cast<unsigned char>(front ? t.front() : t.back());
    if (c == ' ' || (c >= '\t' && c <= '\r') || (c >= 0x1c && c <= 0x1f)) return 1;
    for (std::string_view w : wide)
      if (t.size() >= w.size() && (front ? t.substr(0, w.size()) : t.substr(t.size() - w.size())) == w) return w.size();
    return 0;
  };
  while (const size_t n = space(s, true)) s.remove_prefix(n);
  while (const size_t n = space(s, false)) s.remove_suffix(n);
  return s;
}

// Python's int() of a body's line count: spaces around, a sign, digits with single underscores between them.
bool py_int(std::string_view s, long long& value) {
  s = py_strip(s);
  const bool negative = !s.empty() && s[0] == '-';
  if (!s.empty() && (s[0] == '-' || s[0] == '+')) s.remove_prefix(1);
  auto digit = [](char c) { return c >= '0' && c <= '9'; };
  if (s.empty() || !digit(s.front()) || !digit(s.back())) return false;
  value = 0;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '_' && digit(s[i + 1])) continue;
    if (!digit(s[i])) return false;
    if (value < 1LL << 56) value = value * 10 + (s[i] - '0');  // past any file's line count: stays too long
  }
  if (negative) value = -value;
  return true;
}

bool valid_utf8(std::string_view s) {  // as Python decodes it: no overlong forms, surrogates or code points past U+10FFFF
  const auto* p = reinterpret_cast<const unsigned char*>(s.data());
  const auto* const e = p + s.size();
  while (p < e) {
    if (e - p >= 8) {
      uint64_t w;
      std::memcpy(&w, p, 8);
      if (!(w & 0x8080808080808080ull)) { p += 8; continue; }
    }
    const unsigned c = *p;
    if (c < 0x80) { ++p; continue; }
    const int n = c >= 0xc2 && c <= 0xdf ? 1 : c >= 0xe0 && c <= 0xef ? 2 : c >= 0xf0 && c <= 0xf4 ? 3 : 0;
    if (!n || e - p <= n) return false;
    unsigned cp = c & (0x3fu >> n);
    for (int k = 1; k <= n; ++k) {
      if ((p[k] & 0xc0) != 0x80) return false;
      cp = (cp << 6) | (p[k] & 0x3fu);
    }
    if ((n == 2 && (cp < 0x800 || (cp >= 0xd800 && cp <= 0xdfff))) || (n == 3 && (cp < 0x10000 || cp > 0x10ffff))) return false;
    p += n + 1;
  }
  return true;
}

void universal_newlines(std::string& text) {  // Python's text mode: CRLF and CR read as LF
  if (text.find('\r') == std::string::npos) return;
  size_t w = 0;
  for (size_t r = 0; r < text.size(); ++r) {
    if (text[r] != '\r') text[w++] = text[r];
    else if (r + 1 >= text.size() || text[r + 1] != '\n') text[w++] = '\n';
  }
  text.resize(w);
}

json py_json(std::string_view s) {  // json.loads: also refuses a byte order mark, which nlohmann skips
  if (s.substr(0, 3) == "\xef\xbb\xbf") throw Error("unexpected UTF-8 BOM");
  return json::parse(s.begin(), s.end());
}

// Python's == on decoded JSON: objects ignore key order, numbers compare by value, true == 1 and false == 0.
bool py_equal(const json& a, const json& b) {
  if ((a.is_number() || a.is_boolean()) && (b.is_number() || b.is_boolean())) {
    if (a.is_boolean() == b.is_boolean()) return a == b;
    const json& number = a.is_boolean() ? b : a;
    return number.get<double>() == ((a.is_boolean() ? a : b).get<bool>() ? 1.0 : 0.0);
  }
  if (a.type() != b.type()) return false;
  if (a.is_object()) {
    if (a.size() != b.size()) return false;
    for (auto it = a.begin(); it != a.end(); ++it) {
      const auto other = b.find(it.key());
      if (other == b.end() || !py_equal(it.value(), *other)) return false;
    }
    return true;
  }
  if (a.is_array()) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
      if (!py_equal(a[i], b[i])) return false;
    return true;
  }
  return a == b;
}

struct Lines {  // a cursor over the text's lines, each with its '\n' (the last may have none)
  std::string_view text;
  size_t pos = 0;
  bool more() const { return pos < text.size(); }
  std::string_view next() {
    const size_t nl = text.find('\n', pos);
    const size_t end = nl == std::string_view::npos ? text.size() : nl + 1;
    const std::string_view line = text.substr(pos, end - pos);
    pos = end;
    return line;
  }
};
std::string_view chomp(std::string_view s) {
  while (!s.empty() && s.back() == '\n') s.remove_suffix(1);
  return s;
}

struct Record {
  std::string id;
  std::string_view raw;  // as written, without its last '\n'
  json data;
};
bool same(const Record& a, const Record& b) { return a.raw == b.raw || py_equal(a.data, b.data); }

struct Version {
  int format = 0;
  json header;
  std::string_view head;                       // the header and '#ops' lines as written
  std::vector<Record> ops;                     // each id once, where it first appears
  std::unordered_map<std::string, size_t> at;  // id -> index in ops
  std::vector<std::pair<std::string_view, std::string_view>> bodies;  // key, entry ('#body' line and text), each key once
  std::unordered_set<std::string_view> keys;
};

// Body texts hashed so far, by key: the same text met again in another version is not hashed again.
using Verified = std::unordered_map<std::string_view, std::string_view>;

// One version as the driver reads it, refusing what it refuses in the order it does.
Version read_version(std::string_view text, Verified& verified) {
  if (!valid_utf8(text)) throw Error("not UTF-8 text");
  Version v;
  Lines lines{text};
  const std::string_view first = lines.next(), header = lines.next(), ops = lines.next(), format = py_strip(first);
  if (!lines.more() || (format != "#opad 1" && format != "#opad 2") || py_strip(ops) != "#ops") throw Error("unsupported OPAD header");
  v.format = format.back() - '0';
  v.header = py_json(header);
  v.head = text.substr(first.size(), header.size() + ops.size());
  for (;;) {
    if (!lines.more()) throw Error("missing body store");
    const size_t start = lines.pos;
    std::string_view l = lines.next();
    const std::string_view s = py_strip(l);
    if (s == "#bodies") break;
    if (s.empty() || l[0] == '#') throw Error("unexpected metadata in operation log");  // never dropped silently
    int depth = 0;
    bool quoted = false, escaped = false;
    for (;;) {
      for (const char c : l) {
        if (escaped) escaped = false;
        else if (quoted && c == '\\') escaped = true;
        else if (c == '"') quoted = !quoted;
        else if (!quoted) depth += (c == '{' || c == '[') - (c == '}' || c == ']');
      }
      if (depth <= 0 || !lines.more()) break;
      l = lines.next();
    }
    Record r;
    r.raw = chomp(text.substr(start, lines.pos - start));
    r.data = py_json(r.raw);
    const auto id = r.data.is_object() ? r.data.find("id") : r.data.end();
    if (id == r.data.end() || !id->is_string()) throw Error("operation requires an ID");
    r.id = id->get<std::string>();
    if (const auto [it, fresh] = v.at.emplace(r.id, v.ops.size()); !fresh) {
      if (!same(v.ops[it->second], r)) throw Error("conflicting operation ID " + r.id);
      continue;
    }
    v.ops.push_back(std::move(r));
  }
  // Bodies: read up to the first malformed entry, then the hashes of those read (in parallel) before that error.
  std::vector<std::pair<std::string_view, std::string_view>> hash;  // key, text
  Verified pending;
  std::string failure;
  while (lines.more()) {
    const size_t start = lines.pos;
    const std::string_view l = lines.next();
    if (py_strip(l).empty()) continue;
    std::string_view rest = chomp(l), fields[4];
    size_t n = 0;
    for (size_t sp; n < 3 && (sp = rest.find(' ')) != std::string_view::npos; rest.remove_prefix(sp + 1)) fields[n++] = rest.substr(0, sp);
    fields[n++] = rest;
    if (n != 4 || fields[0] != "#body") { failure = "invalid body header"; break; }
    long long count = 0;
    if (!py_int(fields[2], count)) { failure = "invalid body length"; break; }
    Lines end = lines;
    long long got = 0;
    for (; got < count && end.more(); ++got) end.next();
    if (count < 1 || got < count) { failure = "invalid body length"; break; }
    try {
      py_json(fields[3]);
    } catch (const std::exception& e) {
      failure = e.what();
      break;
    }
    const std::string_view key = fields[1], body = text.substr(lines.pos, end.pos - lines.pos);
    const auto known = verified.find(key);
    if (known == verified.end() || known->second != body) {
      const auto [it, fresh] = pending.emplace(key, body);
      if (fresh || it->second != body) hash.emplace_back(key, body);
    }
    if (v.keys.insert(key).second) v.bodies.emplace_back(key, text.substr(start, end.pos - start));
    lines = end;
  }
  std::vector<char> ok(hash.size());
  OSD_Parallel::For(0, int(hash.size()), [&](int i) { ok[size_t(i)] = sha256_hex(hash[size_t(i)].second) == hash[size_t(i)].first; });
  if (std::find(ok.begin(), ok.end(), 0) != ok.end()) throw Error("body hash mismatch");
  for (const auto& [key, body] : hash) verified.emplace(key, body);
  if (!failure.empty()) throw Error(failure);
  return v;
}

// ---- parts lists' item numbers settled on both sides (TODO 11 UI-84): opad_merge.py's numbers_of and merge_numbers
const char* py_type(const json& v) {
  return v.is_null() ? "NoneType" : v.is_boolean() ? "bool" : v.is_number_integer() ? "int" : v.is_number() ? "float" : v.is_string() ? "str"
       : v.is_array() ? "list" : "dict";
}
bool py_truthy(const json& v) {
  if (v.is_null()) return false;
  if (v.is_boolean()) return v.get<bool>();
  if (v.is_number()) return v.get<double>() != 0;
  return !v.empty();  // strings, lists, dicts
}
std::string py_str(const json& v) {  // str() of a ts or a part, as an f-string writes it
  if (v.is_string()) return v.get<std::string>();
  if (v.is_null()) return "None";
  if (v.is_boolean()) return v.get<bool>() ? "True" : "False";
  return v.dump();
}
// `"numbers" in op.get("set", {})`
bool sets_numbers(const json& op) {
  if (!op.contains("set")) return false;
  const json& set = op["set"];
  if (set.is_object()) return set.contains("numbers");
  if (set.is_string()) return set.get<std::string>().find("numbers") != std::string::npos;
  if (set.is_array()) return std::any_of(set.begin(), set.end(), [](const json& e) { return e.is_string() && e.get<std::string>() == "numbers"; });
  throw Error(std::string("argument of type '") + py_type(set) + "' is not iterable");
}
bool numbers_edit(const json& op, const std::string& target) {
  return op.contains("op") && op["op"] == "edit" && op.contains("target") && op["target"] == target && sets_numbers(op);
}
// A parts list's item numbers in a version: its record's, then each edit of them in log order; by number.
std::map<long long, json> numbers_of(const Version& v, const std::string& target) {
  const json& record = v.ops[v.at.at(target)].data;
  json numbers = record.contains("numbers") ? record["numbers"] : json::array();
  for (const auto& r : v.ops) {
    if (!numbers_edit(r.data, target)) continue;
    const json& set = r.data["set"];
    if (!set.is_object()) throw Error(set.is_array() ? "list indices must be integers or slices, not str" : "string indices must be integers, not 'str'");
    numbers = py_truthy(set["numbers"]) ? set["numbers"] : json::array();
  }
  std::map<long long, json> out;
  if (numbers.is_object() || numbers.is_string()) return out;  // its keys or characters: no entries
  if (!numbers.is_array()) throw Error(std::string("'") + py_type(numbers) + "' object is not iterable");
  for (const auto& e : numbers) {
    const auto n = e.is_object() ? e.find("n") : e.end();
    if (n == e.end() || !(n->is_number_integer() || n->is_boolean())) continue;
    const long long number = n->is_boolean() ? (n->get<bool>() ? 1 : 0) : n->get<long long>();
    if (number > 0) out[number] = e;
  }
  return out;
}
// Number by number, a side's change wins over the base; a number both gave to different new parts stays with ours and
// theirs' part is left unsettled (the list numbers it after the highest). Two changes of one number, or one part under
// two numbers, need review. `theirs`: theirs' numbers.
std::vector<json> merge_numbers(const Version& vb, const Version& vo, const Version& vt, const std::string& target, std::map<long long, json>& theirs) {
  const std::map<long long, json> b = numbers_of(vb, target), o = numbers_of(vo, target);
  theirs = numbers_of(vt, target);
  auto find = [](const std::map<long long, json>& m, long long n) -> const json* {
    const auto it = m.find(n);
    return it == m.end() ? nullptr : &it->second;
  };
  auto equal = [](const json* x, const json* y) { return x && y ? py_equal(*x, *y) : x == y; };
  std::set<long long> all;
  for (const std::map<long long, json>* m : {&b, &o, const_cast<const std::map<long long, json>*>(&theirs)})
    for (const auto& [n, e] : *m) all.insert(n);
  std::map<long long, json> merged;
  std::set<long long> theirsNew;
  for (const long long n : all) {
    const json *was = find(b, n), *left = find(o, n), *right = find(theirs, n), *value = nullptr;
    if (equal(left, right) || equal(right, was)) value = left;
    else if (equal(left, was)) {
      value = right;
      if (!was) theirsNew.insert(n);
    } else if (!was) value = left;
    else throw Error("item " + std::to_string(n) + " of parts list " + target + " changed on both sides; manual review required");
    if (value) merged[n] = *value;
  }
  for (const char* kind : {"identity", "node"}) {
    std::vector<long long> order;
    for (const auto& [n, e] : merged) order.push_back(n);
    std::stable_sort(order.begin(), order.end(), [&](long long x, long long y) { return theirsNew.count(x) < theirsNew.count(y); });
    std::map<std::string, long long> seen;  // a part by Python's equality: 1, 1.0 and True alike, "1" apart
    for (const long long n : order) {
      const json& entry = merged.at(n);
      const json part = entry.contains(kind) ? entry[kind] : json();
      if (!py_truthy(part)) continue;
      if (part.is_array() || part.is_object()) throw Error(std::string("unhashable type: '") + py_type(part) + "'");
      char number[40];
      std::snprintf(number, sizeof number, "%.17g", part.is_boolean() ? (part.get<bool>() ? 1.0 : 0.0) : part.is_number() ? part.get<double>() : 0.0);
      const std::string key = part.is_string() ? "s" + part.get<std::string>() : std::string("n") + number;
      if (const auto s = seen.find(key); s != seen.end()) {
        if (!theirsNew.count(n))
          throw Error("part " + py_str(part) + " numbered " + std::to_string(s->second) + " and " + std::to_string(n) + " in parts list " + target +
                      "; manual review required");
        merged.erase(n);
      } else {
        seen.emplace(key, n);
      }
    }
  }
  std::vector<json> out;
  for (auto& [n, e] : merged) out.push_back(std::move(e));
  return out;
}
// str(uuid.UUID(hex=sha256(text)[:32], version=4)), as the Python driver names the records it writes.
std::string digest_uuid(const std::string& text) {
  std::string hex = sha256_hex(text).substr(0, 32);
  hex[12] = '4';
  const int variant = hex[16] >= 'a' ? hex[16] - 'a' + 10 : hex[16] - '0';
  hex[16] = "89ab"[variant & 3];
  return hex.substr(0, 8) + "-" + hex.substr(8, 4) + "-" + hex.substr(12, 4) + "-" + hex.substr(16, 4) + "-" + hex.substr(20);
}

// The edit the merge writes for a parts list whose numbers both sides settled (none when theirs' last edit says it all):
// its id is made of the list's and the edits' ids, as the Python driver makes it (a version 4 UUID from their SHA-256).
std::string numbers_record(const Version& vb, const Version& vo, const Version& vt, const std::string& target) {
  std::map<long long, json> theirs;
  const std::vector<json> numbers = merge_numbers(vb, vo, vt, target, theirs);
  bool same = numbers.size() == theirs.size();
  size_t i = 0;
  for (auto it = theirs.begin(); same && it != theirs.end(); ++it) same = py_equal(numbers[i++], it->second);
  if (same) return {};
  std::vector<std::string> ids;
  std::string ts;
  bool any = false;
  for (const Version* v : {&vo, &vt})
    for (const auto& r : v->ops)
      if (!vb.at.count(r.id) && numbers_edit(r.data, target)) {
        ids.push_back(r.id);
        const std::string t = r.data.contains("ts") ? py_str(r.data["ts"]) : std::string();
        if (!any || t > ts) ts = t;
        any = true;
      }
  std::sort(ids.begin(), ids.end());
  std::string joined = target;
  for (const auto& id : ids) joined += "|" + id;
  if (!any) throw Error("max() iterable argument is empty");
  const std::string id = digest_uuid(joined);
  json list = json::array();
  for (const auto& e : numbers) list.push_back(e);
  return json{{"op", "edit"}, {"id", id}, {"ts", ts}, {"by", "merge"}, {"target", target}, {"set", {{"numbers", std::move(list)}}}}.dump();
}

// ---- sketch dimension numbers (d<N>, document-wide) both sides gave to new dimensions: opad_merge.py's
// renumber_dimensions, rule for rule. Ours keep theirs; theirs' take the next free numbers, and an edit per sketch, feature
// or parameter of theirs (after the merged log) renumbers its dimensions and rewrites the expressions naming them.
bool dim_ident(unsigned char c) { return c < 128 && (std::isalnum(c) || c == '_'); }
struct DimToken {
  size_t start, end;
  long long number;
};
std::vector<DimToken> dimension_tokens(const std::string& t) {
  std::vector<DimToken> out;
  const size_t n = t.size();
  size_t i = 0;
  while (i < n) {
    if (t[i] != 'd' || (i > 0 && (dim_ident(t[i - 1]) || t[i - 1] == '.'))) {
      ++i;
      continue;
    }
    size_t j = i + 1;
    while (j < n && t[j] >= '0' && t[j] <= '9') ++j;
    if (j == i + 1 || (j < n && dim_ident(t[j])) || t[i + 1] == '0' || j - i > 10) {
      i = std::max(j, i + 1);
      continue;
    }
    const long long number = std::stoll(t.substr(i + 1, j - i - 1));
    if (number <= 2000000000) out.push_back({i, j, number});
    i = j;
  }
  return out;
}
bool looks_like_reference(const std::string& t) {
  auto hex = [&](size_t from, size_t count) {
    for (size_t k = from; k < from + count; ++k)
      if (!std::isxdigit(static_cast<unsigned char>(t[k]))) return false;
    return true;
  };
  for (size_t i = 0; i + 13 < t.size(); ++i)
    if (hex(i, 8) && t[i + 8] == '-' && hex(i + 9, 4) && t[i + 13] == '-') return true;
  return false;
}
using DimRenames = std::map<long long, long long>;
std::string rename_dimensions(const std::string& t, const DimRenames& renames) {
  if (renames.empty() || looks_like_reference(t)) return t;
  std::string out;
  size_t last = 0;
  for (const auto& tok : dimension_tokens(t)) {
    const auto it = renames.find(tok.number);
    if (it == renames.end()) continue;
    out += t.substr(last, tok.start - last) + "d" + std::to_string(it->second);
    last = tok.end;
  }
  return out + t.substr(last);
}
json rename_strings(const json& v, const DimRenames& renames) {
  if (v.is_string()) return rename_dimensions(v.get<std::string>(), renames);
  if (v.is_array()) {
    json out = json::array();
    for (const auto& x : v) out.push_back(rename_strings(x, renames));
    return out;
  }
  if (v.is_object()) {
    json out = json::object();
    for (const auto& [k, x] : v.items()) out[k] = rename_strings(x, renames);
    return out;
  }
  return v;
}
void named_numbers(const json& v, std::set<long long>& out) {
  if (v.is_string()) {
    if (!looks_like_reference(v.get<std::string>()))
      for (const auto& tok : dimension_tokens(v.get<std::string>())) out.insert(tok.number);
  } else if (v.is_array()) {
    for (const auto& x : v) named_numbers(x, out);
  } else if (v.is_object()) {
    for (const auto& [k, x] : v.items())
      if (k != "images") named_numbers(x, out);
  }
}
bool dimension_rec(const json& rec) {
  static const std::set<std::string> types = {"distance", "hdistance", "vdistance", "radius", "diameter", "angle", "arc_length", "offset", "major_radius", "minor_radius"};
  if (!rec.is_object()) return false;
  if (const auto d = rec.find("deleted"); d != rec.end() && py_truthy(*d)) return false;
  const auto t = rec.find("type");
  return t != rec.end() && t->is_string() && types.count(t->get<std::string>());
}
long long rec_num(const json& rec) {
  const auto n = rec.find("num");
  return n != rec.end() && n->is_number_integer() && n->get<long long>() > 0 ? n->get<long long>() : 0;
}
long long rec_id(const json& rec) {
  const auto n = rec.find("id");
  return n != rec.end() && n->is_number_integer() ? n->get<long long>() : 0;
}
template <class F> void geometry_lists(const json& g, F f) {
  if (!g.is_object()) return;
  for (const char* key : {"constraints", "more_constraints"})
    if (const auto it = g.find(key); it != g.end() && it->is_array()) f(*it);
}
// (sketch, record) of each dimension record an op writes.
template <class F> void dimension_records(const json& op, F f) {
  std::vector<std::pair<std::string, const json*>> geometries;
  const std::string kind = op.contains("op") && op["op"].is_string() ? op["op"].get<std::string>() : "";
  const std::string id = op.contains("id") && op["id"].is_string() ? op["id"].get<std::string>() : "";
  if (kind == "sketch") {
    if (op.contains("geometry")) geometries.emplace_back(id, &op["geometry"]);
    if (op.contains("result") && op["result"].is_object() && op["result"].contains("geometry")) geometries.emplace_back(id, &op["result"]["geometry"]);
  } else if (kind == "edit" && op.contains("set") && op["set"].is_object()) {
    const std::string target = op.contains("target") && op["target"].is_string() ? op["target"].get<std::string>() : "";
    for (const char* key : {"geometry", "geometry_delta"})
      if (op["set"].contains(key)) geometries.emplace_back(target, &op["set"][key]);
  } else if (kind == "regen" && op.contains("results") && op["results"].is_object()) {
    for (const auto& [target, result] : op["results"].items())
      if (result.is_object() && result.contains("geometry")) geometries.emplace_back(target, &result["geometry"]);
  }
  for (const auto& [sketch, g] : geometries)
    geometry_lists(*g, [&](const json& list) {
      for (const auto& rec : list)
        if (dimension_rec(rec)) f(sketch, rec);
    });
}
json set_rec_num(const json& rec, long long num) {
  json out = rec;
  if (out.contains("num")) {
    out["num"] = num;
    return out;
  }
  out = json::object();
  bool placed = false;
  for (const auto& [k, v] : rec.items()) {
    if (k == "value" && !placed) {
      out["num"] = num;
      placed = true;
    }
    out[k] = v;
  }
  if (!placed) out["num"] = num;
  return out;
}
// A sketch's constraint records as a version's log leaves them: by id, and the more_constraints list.
void sketch_state(const Version& v, const std::string& target, std::map<long long, json>& records, json& more) {
  auto reset = [&](const json& g, const json* given) {
    records.clear();
    if (g.is_object() && g.contains("constraints") && g["constraints"].is_array())
      for (const auto& r : g["constraints"])
        if (r.is_object()) records[rec_id(r)] = r;
    const json* source = g.is_object() && g.contains("more_constraints") ? &g : given;
    more = source && source->is_object() && source->contains("more_constraints") && (*source)["more_constraints"].is_array() ? (*source)["more_constraints"] : json::array();
  };
  for (const auto& r : v.ops) {
    const json& op = r.data;
    const std::string kind = op.contains("op") && op["op"].is_string() ? op["op"].get<std::string>() : "";
    if (r.id == target && kind == "sketch") {
      static const json none;
      const json& given = op.contains("geometry") ? op["geometry"] : none;
      if (op.contains("result") && op["result"].is_object() && op["result"].contains("geometry") && op["result"]["geometry"].is_object())
        reset(op["result"]["geometry"], &given);
      else
        reset(given, nullptr);
    } else if (kind == "edit" && op.contains("target") && op["target"] == target && op.contains("set") && op["set"].is_object()) {
      const json& set = op["set"];
      if (set.contains("geometry")) reset(set["geometry"], nullptr);
      if (set.contains("geometry_delta") && set["geometry_delta"].is_object()) {
        const json& delta = set["geometry_delta"];
        if (delta.contains("constraints") && delta["constraints"].is_array())
          for (const auto& rec : delta["constraints"]) {
            if (!rec.is_object()) continue;
            if (rec.contains("deleted") && py_truthy(rec["deleted"])) records.erase(rec_id(rec));
            else records[rec_id(rec)] = rec;
          }
        if (delta.contains("more_constraints") && delta["more_constraints"].is_array()) more = delta["more_constraints"];
      }
    } else if (kind == "regen" && op.contains("results") && op["results"].is_object() && op["results"].contains(target)) {
      const json& result = op["results"][target];
      if (result.is_object() && result.contains("geometry") && result["geometry"].is_object()) {
        const json kept = {{"more_constraints", more}};
        reset(result["geometry"], &kept);
      }
    }
  }
}
// A feature's or parameter's fields as a version's log leaves them (an edit's null removes one).
json latest_fields(const Version& v, const std::string& target, const std::vector<std::string>& keys) {
  json fields = json::object();
  for (const auto& r : v.ops) {
    const json& op = r.data;
    if (r.id == target) {
      fields = json::object();
      for (const auto& k : keys)
        if (op.contains(k)) fields[k] = op[k];
    } else if (op.contains("op") && op["op"] == "edit" && op.contains("target") && op["target"] == target && op.contains("set") && op["set"].is_object()) {
      for (const auto& k : keys)
        if (op["set"].contains(k)) {
          if (op["set"][k].is_null()) fields.erase(k);
          else fields[k] = op["set"][k];
        }
    }
  }
  return fields;
}
std::vector<std::string> renumber_dimensions(const Version& vb, const Version& vo, const Version& vt) {
  using Key = std::pair<std::string, long long>;
  auto new_numbers = [&](const Version& side, const Version& other) {
    std::map<long long, std::set<Key>> numbers;
    for (const auto& r : side.ops) {
      if (vb.at.count(r.id) || other.at.count(r.id)) continue;
      dimension_records(r.data, [&](const std::string& sketch, const json& rec) {
        if (const long long n = rec_num(rec)) numbers[n].insert({sketch, rec_id(rec)});
      });
    }
    return numbers;
  };
  const auto mine = new_numbers(vo, vt), yours = new_numbers(vt, vo);
  std::vector<long long> collided;
  for (const auto& [n, owners] : yours)
    if (const auto it = mine.find(n); it != mine.end() && it->second != owners) collided.push_back(n);
  if (collided.empty()) return {};
  long long top = 0;
  std::set<long long> named;
  for (const Version* v : {&vb, &vo, &vt})
    for (const auto& r : v->ops) {
      dimension_records(r.data, [&](const std::string&, const json& rec) { top = std::max(top, rec_num(rec)); });
      named_numbers(r.data, named);
    }
  if (!named.empty()) top = std::max(top, *named.rbegin());
  DimRenames renames;
  std::map<Key, long long> owners;
  for (const long long n : collided) {
    renames[n] = ++top;
    for (const auto& owner : yours.at(n))
      if (!mine.at(n).count(owner)) owners[owner] = top;
  }
  std::vector<std::string> theirs_new, targets, ids;
  std::string ts;
  bool any_ts = false;
  for (const auto& r : vt.ops) {
    if (vb.at.count(r.id) || vo.at.count(r.id)) continue;
    theirs_new.push_back(r.id);
    const std::string t = r.data.contains("ts") ? py_str(r.data["ts"]) : std::string();
    if (!any_ts || t > ts) ts = t;
    any_ts = true;
    const std::string kind = r.data.contains("op") && r.data["op"].is_string() ? r.data["op"].get<std::string>() : "";
    std::string target;
    if (kind == "sketch" || kind == "feature" || kind == "param") target = r.id;
    else if (kind == "edit" && r.data.contains("target") && r.data["target"].is_string()) target = r.data["target"].get<std::string>();
    if (!target.empty() && std::find(targets.begin(), targets.end(), target) == targets.end() && vt.at.count(target)) targets.push_back(target);
  }
  ids = theirs_new;
  std::sort(ids.begin(), ids.end());
  std::vector<std::string> out;
  for (const auto& target : targets) {
    const json& record = vt.ops[vt.at.at(target)].data;
    const std::string kind = record.contains("op") && record["op"].is_string() ? record["op"].get<std::string>() : "";
    json change = json::object();
    if (kind == "sketch") {
      std::map<long long, json> records;
      json more;
      sketch_state(vt, target, records, more);
      auto renumbered = [&](const json& rec) {
        json r = rec;
        if (dimension_rec(r))
          if (const auto it = owners.find({target, rec_id(r)}); it != owners.end()) r = set_rec_num(r, it->second);
        if (r.contains("expr") && r["expr"].is_string()) r["expr"] = rename_dimensions(r["expr"].get<std::string>(), renames);
        return r;
      };
      json changed = json::array(), delta = json::object();
      for (const auto& [id, rec] : records)
        if (json now = renumbered(rec); !py_equal(now, rec)) changed.push_back(std::move(now));
      if (!changed.empty()) delta["constraints"] = std::move(changed);
      json now = json::array();
      for (const auto& rec : more) now.push_back(rec.is_object() ? renumbered(rec) : rec);
      if (!py_equal(now, more)) delta["more_constraints"] = std::move(now);
      if (!delta.empty()) change["geometry_delta"] = std::move(delta);
    } else if (kind == "feature") {
      const json fields = latest_fields(vt, target, {"inputs", "suppress_if"});  // kept: items() of a temporary dangles
      for (const auto& [k, value] : fields.items())
        if (json now = rename_strings(value, renames); !py_equal(now, value)) change[k] = std::move(now);
    } else if (kind == "param") {
      const json fields = latest_fields(vt, target, {"expr"});
      if (fields.contains("expr") && fields["expr"].is_string())
        if (const std::string now = rename_dimensions(fields["expr"].get<std::string>(), renames); now != fields["expr"].get<std::string>()) change["expr"] = now;
    }
    if (change.empty()) continue;
    std::string text = "dimensions|" + target;
    for (const auto& id : ids) text += "|" + id;
    out.push_back(json{{"op", "edit"}, {"id", digest_uuid(text)}, {"ts", ts}, {"by", "merge"}, {"target", target}, {"set", std::move(change)}}.dump());
  }
  return out;
}

void write_merge(const std::filesystem::path& p, const FileMerge& m) {  // as write_text_file: a whole new file or none
  std::filesystem::path tmp = p;
  tmp += ".tmp";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    m.write(out);
    if (!out.flush()) throw Error("cannot write file: " + tmp.string());
  }
  std::error_code ec;
  std::filesystem::rename(tmp, p, ec);
  if (ec) {
    std::filesystem::remove(p, ec);
    std::filesystem::rename(tmp, p, ec);
    if (ec) throw Error("cannot replace file: " + p.string() + ": " + ec.message());
  }
}
}  // namespace

std::string FileMerge::text() const {
  std::string out;
  size_t size = 0;
  for (const auto& p : pieces) size += p.size();
  out.reserve(size);
  for (const auto& p : pieces) out += p;
  return out;
}

void FileMerge::write(std::ostream& out) const {
  for (const auto& p : pieces) out.write(p.data(), std::streamsize(p.size()));
}

FileMerge merge_files(std::string base, std::string ours, std::string theirs, bool keep_conflicts) {
  FileMerge m;
  for (std::string* text : {&base, &ours, &theirs}) universal_newlines(*text);
  const auto o = std::make_shared<const std::string>(std::move(ours)), t = std::make_shared<const std::string>(std::move(theirs));
  try {
    Verified verified;
    const Version vb = read_version(base, verified), vo = read_version(*o, verified), vt = read_version(*t, verified);
    if (!py_equal(vb.header, vo.header) || !py_equal(vb.header, vt.header)) throw Error("document header changed; manual review required");
    std::unordered_set<std::string> removed;  // base ops a side deleted for good (no tombstone): gone from the merge
    for (const Version* v : {&vo, &vt}) {
      for (const auto& r : vb.ops) {
        const auto it = v->at.find(r.id);
        if (it == v->at.end()) removed.insert(r.id);
        else if (!same(r, v->ops[it->second])) throw Error("history was rewritten; manual review required");
      }
      for (const auto& key : vb.keys)
        if (!v->keys.count(key)) throw Error("body store was pruned; manual review required");
      std::vector<std::string_view> kept;  // operation order is what regeneration and tombstones depend on
      for (const auto& r : vb.ops)
        if (v->at.count(r.id)) kept.push_back(r.id);
      size_t next = 0;
      for (const auto& r : v->ops)
        if (vb.at.count(r.id) && kept[next++] != r.id) throw Error("operation history was reordered");
    }
    for (const auto& r : vo.ops)
      if (const auto it = vt.at.find(r.id); it != vt.at.end() && !vb.at.count(r.id) && !same(r, vt.ops[it->second]))
        throw Error("conflicting operation ID " + r.id);
    // What one side deleted, the other changed (an edit, a delete record, a regeneration of it): for review.
    auto deletedAgainst = [&](const Version& side, const Version& other) {
      for (const auto& r : other.ops) {
        if (vb.at.count(r.id) || side.at.count(r.id)) continue;  // new on the other side only
        for (const auto& [target, field] : op_effects(r.data))
          if (vb.at.count(target) && !side.at.count(target))
            throw Error("operation " + target + " was deleted on one side and changed on the other; manual review required");
      }
    };
    deletedAgainst(vo, vt);
    deletedAgainst(vt, vo);
    // What the new ops of one side only change, against the other's.
    std::map<std::string, std::vector<std::pair<std::string, const Record*>>> changed;  // target -> field, theirs' op
    for (const auto& r : vt.ops)
      if (!vb.at.count(r.id) && !vo.at.count(r.id))
        for (auto& [target, field] : op_effects(r.data)) changed[target].emplace_back(std::move(field), &r);
    // Parts lists whose item numbers were settled on both sides merge number by number (numbers_record).
    std::set<std::string> settled;
    for (const auto& r : vo.ops) {
      if (vb.at.count(r.id) || vt.at.count(r.id)) continue;
      for (const auto& [target, field] : op_effects(r.data)) {
        const auto it = changed.find(target);
        const auto record = vb.at.find(target);
        if (field != "numbers" || it == changed.end() || record == vb.at.end()) continue;
        const json& list = vb.ops[record->second].data;
        if (std::any_of(it->second.begin(), it->second.end(), [](const auto& c) { return c.first == "numbers"; }) && list.contains("op") &&
            list["op"] == "sheet_item" && list.contains("kind") && list["kind"] == "parts_list")
          settled.insert(target);
      }
    }
    // Kept for review (the in-app resolver): a list whose numbers do not merge (one number changed on both sides, one part
    // under two numbers) is not settled, so its edits are listed as an ordinary conflict to take as mine or theirs.
    std::map<std::string, std::string> records;
    if (keep_conflicts)
      for (auto it = settled.begin(); it != settled.end();) {
        try {
          records[*it] = numbers_record(vb, vo, vt, *it);
          ++it;
        } catch (const std::exception&) {
          it = settled.erase(it);
        }
      }
    std::string concurrent;
    std::set<std::tuple<std::string, std::string, std::string, std::string>> seen;
    for (const auto& r : vo.ops) {
      if (vb.at.count(r.id) || vt.at.count(r.id)) continue;
      for (const auto& [target, field] : op_effects(r.data)) {
        const auto it = changed.find(target);
        if (it == changed.end()) continue;
        for (const auto& [other, op] : it->second)
          if ((field == other || field == "*" || other == "*") && !same_effect(r.data, field, op->data, other, target) &&
              !(field == "numbers" && other == "numbers" && settled.count(target))) {
            if (concurrent.empty()) concurrent = "concurrent changes to " + target + "/" + field + "; manual review required";
            MergeConflict c{target, field == "*" ? other : field, r.id, op->id};
            if (seen.emplace(c.target, c.field, c.ours, c.theirs).second) m.conflicts.push_back(std::move(c));
          }
      }
    }
    if (!concurrent.empty() && !keep_conflicts) throw Error(concurrent);
    std::vector<std::shared_ptr<const std::string>> synthesized;  // their records, after the merged log
    for (const auto& target : settled)
      if (std::string record = keep_conflicts ? std::move(records[target]) : numbers_record(vb, vo, vt, target); !record.empty())
        synthesized.push_back(std::make_shared<const std::string>(std::move(record)));
    for (auto& record : renumber_dimensions(vb, vo, vt)) synthesized.push_back(std::make_shared<const std::string>(std::move(record)));
    std::vector<const Record*> merged;
    merged.reserve(vo.ops.size() + vt.ops.size());
    for (const auto& r : vo.ops)
      if (!removed.count(r.id)) merged.push_back(&r);
    std::vector<const Record*> theirs;  // theirs' ops the merge keeps, in their order
    for (const auto& r : vt.ops) {
      if (removed.count(r.id)) continue;
      theirs.push_back(&r);
      const auto it = vo.at.find(r.id);
      if (it == vo.at.end()) merged.push_back(&r);
      else if (!same(vo.ops[it->second], r)) throw Error("conflicting operation ID " + r.id);
    }
    size_t next = 0;
    for (const Record* r : merged)
      if (vt.at.count(r->id) && theirs[next++]->id != r->id) throw Error("branch operation order conflicts; manual review required");
    static constexpr std::string_view format[] = {"#opad 1\n", "#opad 2\n"};
    m.pieces.push_back(format[std::max({vb.format, vo.format, vt.format}) - 1]);
    m.pieces.push_back(vo.head);
    for (const Record* r : merged) {
      m.pieces.push_back(r->raw);
      m.pieces.push_back("\n");
    }
    m.texts = {o, t};
    std::unordered_set<std::string> written;
    for (const auto& record : synthesized) {
      const std::string id = json::parse(*record)["id"].get<std::string>();
      if (vo.at.count(id) || vt.at.count(id) || !written.insert(id).second) continue;  // already in the log (setdefault)
      m.pieces.push_back(*record);
      m.pieces.push_back("\n");
      m.texts.push_back(record);
    }
    m.pieces.push_back("#bodies\n");
    for (const auto& [key, entry] : vo.bodies) m.pieces.push_back(entry);
    for (const auto& [key, entry] : vt.bodies)
      if (!vo.keys.count(key)) m.pieces.push_back(entry);
  } catch (const std::exception& e) {
    m.error = e.what();
    m.pieces.clear();
  }
  return m;
}

std::string resolve_merge(std::string merged, const std::vector<MergeConflict>& conflicts, const std::vector<bool>& mine, const std::string& author) {
  Document d = Document::parse_index(std::move(merged));
  std::set<std::string> added;
  auto tombstone = [&](std::string op) {
    if (added.insert("delete " + op).second) d.append(json{{"op", "delete"}, {"target", std::move(op)}}, author);
  };
  for (size_t i = 0; i < conflicts.size(); ++i) {
    const MergeConflict& c = conflicts[i];
    const Op* ours = d.find_op(c.ours);
    const Op* theirs = d.find_op(c.theirs);
    if (!ours || !theirs) throw Error("the merge holds no operation " + (ours ? c.theirs : c.ours));
    const bool oursDelete = ours->type == "delete", theirsDelete = theirs->type == "delete";
    if (i < mine.size() && mine[i]) {
      if (theirsDelete) tombstone(theirs->id);
      else if (!oursDelete && added.insert("copy " + ours->id).second) {
        json copy = ours->data;  // before append: it moves the log
        for (const char* k : {"id", "ts", "by"}) copy.erase(k);
        d.append(std::move(copy), author);
      }
    } else if (oursDelete && !theirsDelete) {
      tombstone(ours->id);
    }
  }
  return d.serialize();
}

int merge_driver(const std::vector<std::filesystem::path>& args) {
  try {
    if (args.size() != 3 && args.size() != 4) throw Error("usage: merge-driver <base> <ours> <theirs> [<name>] (git's %O %A %B %P)");
    // The files OPAD keeps beside the documents (opad/repo_readme.hpp; .gitattributes sends them here too): a preview
    // picture keeps ours, which the merge's commit draws again; README.md merges around OPAD's blocks.
    std::string name = args.size() == 4 ? path_to_utf8(args[3]) : std::string();
    std::replace(name.begin(), name.end(), '\\', '/');
    if (name.rfind(std::string(readme::kPreviewDir) + "/", 0) == 0) return 0;
    if (name == readme::kFile) {
      std::string merged;
      if (!readme::merge_readme(read_text_file(args[0]), read_text_file(args[1]), read_text_file(args[2]), merged))
        throw Error("README.md was changed on both sides outside OPAD's blocks");
      std::ofstream f(args[1], std::ios::binary | std::ios::trunc);
      f.write(merged.data(), std::streamsize(merged.size()));
      if (!f) throw Error("cannot write README.md");
      return 0;
    }
    std::string base = read_text_file(args[0]), ours = read_text_file(args[1]), theirs = read_text_file(args[2]);
    const FileMerge m = merge_files(std::move(base), std::move(ours), std::move(theirs));
    if (!m.error.empty()) throw Error(m.error);
    write_merge(args[1], m);
    return 0;
  } catch (const std::exception& e) {
    const auto name = args.size() == 4 ? args[3].u8string() : std::u8string();
    const std::string in = name.empty() ? std::string() : " in " + std::string(reinterpret_cast<const char*>(name.data()), name.size());
    std::fprintf(stderr, "OPAD merge conflict%s: %s\n", in.c_str(), e.what());
    return 1;
  }
}

}  // namespace opad
