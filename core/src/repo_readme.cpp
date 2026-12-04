// README.md and preview pictures for documents under version control (opad/repo_readme.hpp).
#include "opad/repo_readme.hpp"

#include <Bnd_Box.hxx>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>

#include "opad/assets.hpp"
#include "opad/design/feature.hpp"
#include "opad/geometry.hpp"
#include "opad/util.hpp"

namespace opad::readme {
namespace fs = std::filesystem;

namespace {

constexpr int kCellsX = 64, kCellsY = 40;
constexpr const char* kKeyword = "opad-preview";
constexpr const char* kVersion = "1";  // the drawing's settings: a new value redraws every picture once

std::string read_file(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  if (!f) return {};
  std::ostringstream s;
  s << f.rdbuf();
  return s.str();
}

void write_file(const fs::path& p, const std::string& bytes) {
  if (p.has_parent_path()) fs::create_directories(p.parent_path());
  const fs::path part = p.string() + ".part";
  {
    std::ofstream f(part, std::ios::binary | std::ios::trunc);
    if (!f) throw Error("cannot write " + path_to_utf8(p));
    f.write(bytes.data(), std::streamsize(bytes.size()));
    if (!f) throw Error("cannot write " + path_to_utf8(p));
  }
  std::error_code e;
  fs::rename(part, p, e);
  if (e) {
    fs::remove(part, e);
    throw Error("cannot write " + path_to_utf8(p));
  }
}

std::string generic(const fs::path& p) {
  std::string s = path_to_utf8(p);
  std::replace(s.begin(), s.end(), '\\', '/');
  return s;
}

std::string file_name(const std::string& rel) {
  const auto slash = rel.rfind('/');
  return slash == std::string::npos ? rel : rel.substr(slash + 1);
}

std::string hex(const std::vector<uint8_t>& v) {
  static const char* d = "0123456789abcdef";
  std::string s;
  s.reserve(v.size() * 2);
  for (uint8_t b : v) s += d[b >> 4], s += d[b & 15];
  return s;
}

std::vector<uint8_t> unhex(const std::string& s) {
  auto val = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
  std::vector<uint8_t> out;
  for (size_t k = 0; k + 1 < s.size(); k += 2) {
    const int a = val(s[k]), b = val(s[k + 1]);
    if (a < 0 || b < 0) return {};
    out.push_back(uint8_t(a * 16 + b));
  }
  return out;
}

// "key=value" fields of the picture's text.
std::string field(const std::string& text, const std::string& key) {
  std::istringstream in(text);
  std::string word;
  while (in >> word)
    if (word.rfind(key + "=", 0) == 0) return word.substr(key.size() + 1);
  return {};
}

std::string pretty_kind(const std::string& kind) {
  if (const design::FeatureSpec* spec = design::feature_spec(kind); spec && !spec->label.empty()) return spec->label;
  std::string s = kind;
  std::replace(s.begin(), s.end(), '_', ' ');
  if (!s.empty()) s[0] = char(std::toupper(static_cast<unsigned char>(s[0])));
  return s;
}

std::string representation_word(const std::string& r) {
  if (r == "mesh") return "mesh";
  if (r == "points") return "point cloud";
  if (r == "drawing2d") return "drawing";
  return "solid";
}

std::string plural(size_t n, const char* one, const char* many) { return std::to_string(n) + " " + (n == 1 ? one : many); }

// A length in the document's units, three significant digits ("120", "4.5", "0.75").
std::string length_text(double mm, const std::string& units) {
  double f = 1;
  if (units == "cm") f = 10;
  else if (units == "m") f = 1000;
  else if (units == "in") f = 25.4;
  else if (units == "ft") f = 304.8;
  const double v = mm / f;
  char buf[32];
  const double a = std::fabs(v);
  std::snprintf(buf, sizeof buf, a >= 100 ? "%.0f" : a >= 10 ? "%.1f" : "%.2f", v);
  std::string s = buf;
  if (s.find('.') != std::string::npos) {
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
  }
  return s;
}

std::string md_escape(const std::string& s) {  // a name in running text: no markup, no line breaks
  std::string out;
  for (char c : s) {
    if (c == '\n' || c == '\r') c = ' ';
    if (std::string("\\`*_[]<>|#").find(c) != std::string::npos) out += '\\';
    out += c;
  }
  return out;
}

std::string begin_marker(const std::string& rel, const std::string& uuid) {
  return "<!-- >>> OPAD: " + rel + " (" + uuid + ") is kept up to date by OPAD at each commit; write your own text outside this block -->";
}
std::string end_marker(const std::string& rel) { return "<!-- <<< OPAD: " + rel + " -->"; }

struct Span {
  size_t begin = std::string::npos, end = std::string::npos;  // [begin, end): the block's lines, its line break included
};

// The block of `rel` in `text` (LF-normalised).
Span find_block(const std::string& text, const std::string& rel) {
  const std::string head = "<!-- >>> OPAD: " + rel + " (";
  const std::string tail = end_marker(rel);
  size_t at = 0;
  while ((at = text.find(head, at)) != std::string::npos) {
    if (at == 0 || text[at - 1] == '\n') {
      const size_t stop = text.find(tail, at);
      if (stop == std::string::npos) return {};
      size_t end = stop + tail.size();
      if (end < text.size() && text[end] == '\n') ++end;
      return {at, end};
    }
    at += head.size();
  }
  return {};
}

// The inputs' digest: the ops, the bodies and the linked files as they are now, and how the picture is drawn.
std::string inputs_digest(const Document& doc, const Options& o) {
  std::string s = std::string("v") + kVersion + " " + std::to_string(o.width) + "x" + std::to_string(o.height) + "\n";
  for (const auto& op : doc.ops) s += op.id + "\n";
  s += std::to_string(doc.body_count()) + "\n";
  for (const auto& p : linked_files(doc)) {
    std::error_code e;
    const auto size = fs::file_size(p, e);
    const auto time = fs::last_write_time(p, e);
    s += path_to_utf8(p) + " " + std::to_string(e ? 0 : size) + " " + std::to_string(e ? 0 : static_cast<long long>(time.time_since_epoch().count())) + "\n";
  }
  return sha256_hex(s).substr(0, 32);
}

}  // namespace

std::string preview_path(const std::string& documentRel) {
  std::string stem = documentRel;
  if (stem.size() > 5 && stem.compare(stem.size() - 5, 5, ".opad") == 0) stem.resize(stem.size() - 5);
  return std::string(kPreviewDir) + "/" + stem + ".png";
}

std::vector<uint8_t> fingerprint(const Image& img) {
  std::vector<uint8_t> out(size_t(kCellsX) * kCellsY, 255);
  if (img.width <= 0 || img.height <= 0) return out;
  for (int cy = 0; cy < kCellsY; ++cy)
    for (int cx = 0; cx < kCellsX; ++cx) {
      const int x0 = cx * img.width / kCellsX, x1 = std::max(x0 + 1, (cx + 1) * img.width / kCellsX);
      const int y0 = cy * img.height / kCellsY, y1 = std::max(y0 + 1, (cy + 1) * img.height / kCellsY);
      double sum = 0;
      int n = 0;
      for (int y = y0; y < std::min(y1, img.height); ++y)
        for (int x = x0; x < std::min(x1, img.width); ++x) {
          const uint8_t* p = img.px(x, y);
          sum += 0.299 * p[0] + 0.587 * p[1] + 0.114 * p[2];
          ++n;
        }
      out[size_t(cy) * kCellsX + cx] = uint8_t(std::lround(n ? sum / n : 255));
    }
  return out;
}

bool looks_different(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
  if (a.size() != b.size() || a.empty()) return true;
  int worst = 0, moved = 0;
  double total = 0;
  for (size_t k = 0; k < a.size(); ++k) {
    const int d = std::abs(int(a[k]) - int(b[k]));
    worst = std::max(worst, d);
    moved += d > 6;
    total += d;
  }
  // One cell clearly changed, a few a little, or a faint change spread wide (a colour, the framing): visible. Another
  // machine's rounding moves edge pixels one way or the other, a level or two per cell.
  return worst > 12 || moved >= 4 || total / double(a.size()) > 0.4;
}

std::string encode_png_text(const Image& img, const std::vector<std::pair<std::string, std::string>>& text) { return encode_png(img, text); }

std::string png_text(const std::string& png, const std::string& keyword) {
  if (png.size() < 8 || png.compare(0, 8, "\x89PNG\r\n\x1a\n") != 0) return {};
  size_t at = 8;
  while (at + 8 <= png.size()) {
    const uint32_t len = (uint32_t(uint8_t(png[at])) << 24) | (uint32_t(uint8_t(png[at + 1])) << 16) | (uint32_t(uint8_t(png[at + 2])) << 8) |
                         uint32_t(uint8_t(png[at + 3]));
    const std::string type = png.substr(at + 4, 4);
    if (at + 12 + size_t(len) > png.size()) return {};
    if (type == "tEXt") {
      const std::string data = png.substr(at + 8, len);
      const auto zero = data.find('\0');
      if (zero != std::string::npos && data.compare(0, zero, keyword) == 0) return data.substr(zero + 1);
    }
    if (type == "IDAT" || type == "IEND") return {};  // OPAD writes its text before the data
    at += 12 + size_t(len);
  }
  return {};
}

std::vector<BlockInfo> blocks_in(const std::string& readme) {
  std::vector<BlockInfo> out;
  const std::string head = "<!-- >>> OPAD: ";
  size_t at = 0;
  while ((at = readme.find(head, at)) != std::string::npos) {
    const size_t start = at + head.size();
    const size_t eol = readme.find('\n', start);
    const std::string line = readme.substr(start, eol == std::string::npos ? std::string::npos : eol - start);
    const auto open = line.find(" (");
    const auto close = open == std::string::npos ? std::string::npos : line.find(')', open);
    if (close != std::string::npos) out.push_back({line.substr(0, open), line.substr(open + 2, close - open - 2)});
    at = start;
  }
  return out;
}

std::string default_template() {
  return "## {name}\n"
         "\n"
         "{picture}\n"
         "\n"
         "{about}\n"
         "\n"
         "{summary}\n"
         "\n"
         "{features}\n"
         "\n"
         "{bodies}\n"
         "\n"
         "{linked}\n";
}

std::map<std::string, std::string> block_fields(const Document& doc, const Scene& scene, const std::string& rel, const std::string& preview,
                                                const std::vector<std::string>& linked, const json& size_mm) {
  std::map<std::string, std::string> f;
  const std::string name = file_name(rel);
  f["name"] = md_escape(name);
  f["path"] = rel;
  f["uuid"] = doc.header.uuid;
  f["picture"] = preview.empty() ? std::string() : "![" + md_escape(name) + "](" + preview + ")";
  f["picture_path"] = preview;
  // The document's own title and description (Properties), when it has them.
  const std::string title = scene.properties.is_object() ? scene.properties.value("title", std::string()) : std::string();
  const std::string description = scene.properties.is_object() ? scene.properties.value("description", std::string()) : std::string();
  f["title"] = md_escape(title);
  f["description"] = md_escape(description);
  {
    std::string about;
    if (!title.empty()) about += "**" + md_escape(title) + "**";
    if (!title.empty() && !description.empty()) about += ": ";
    about += md_escape(description);
    f["about"] = about;
  }
  // One sentence of what it holds.
  std::vector<std::string> bodies;
  size_t components = 0;
  for (const auto& [id, n] : scene.nodes)
    if (n.kind == Node::Kind::Component) ++components;
  for (const auto& root : scene.roots)
    for (const auto& b : scene.bodies_under(root))
      if (const Node* n = scene.node(b); n && !n->body_missing) bodies.push_back(b);
  std::string size;
  if (size_mm.is_array() && size_mm.size() == 3)
    size = length_text(size_mm[0].get<double>(), scene.units) + " x " + length_text(size_mm[1].get<double>(), scene.units) + " x " +
           length_text(size_mm[2].get<double>(), scene.units) + " " + scene.units;
  f["size"] = size;
  std::string sentence;
  if (bodies.empty()) {
    sentence = "Nothing to show yet.";
  } else {
    sentence = plural(bodies.size(), "body", "bodies");
    if (components > 1) sentence += " in " + plural(components, "component", "components");  // one: an import's own root
    if (!size.empty()) sentence += ", about " + size;
    sentence += ".";
  }
  std::vector<std::string> counts;
  if (!scene.sketches.empty()) counts.push_back(plural(scene.sketches.size(), "sketch", "sketches"));
  if (!scene.params.empty()) counts.push_back(plural(scene.params.size(), "parameter", "parameters"));
  if (!scene.joints.empty()) counts.push_back(plural(scene.joints.size(), "joint", "joints"));
  if (!scene.sheets.empty()) counts.push_back(plural(scene.sheets.size(), "drawing sheet", "drawing sheets"));
  if (!scene.studies.empty()) counts.push_back(plural(scene.studies.size(), "simulation study", "simulation studies"));
  for (size_t k = 0; k < counts.size(); ++k) sentence += (k == 0 ? " " : k + 1 == counts.size() ? " and " : ", ") + counts[k];
  if (!counts.empty()) sentence += ".";
  f["summary"] = sentence;
  // How it was made: the features by kind, most used first.
  std::string features;
  if (!scene.features.empty()) {
    std::vector<std::pair<std::string, int>> kinds;
    for (const auto& feature : scene.features) {
      const std::string label = pretty_kind(feature.kind);
      auto it = std::find_if(kinds.begin(), kinds.end(), [&](const auto& k) { return k.first == label; });
      if (it == kinds.end()) kinds.push_back({label, 1});
      else ++it->second;
    }
    std::stable_sort(kinds.begin(), kinds.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    features = plural(scene.features.size(), "feature", "features") + ": ";
    for (size_t k = 0; k < kinds.size(); ++k) features += (k ? ", " : "") + md_escape(kinds[k].first) + (kinds[k].second > 1 ? " x" + std::to_string(kinds[k].second) : "");
    features += ".";
  }
  f["features"] = features;
  // The bodies by name (alike ones counted once), the first dozen.
  std::string table;
  if (!bodies.empty()) {
    struct Row {
      std::string name, kind, material;
      int count = 0;
      bool linked = false;
    };
    std::vector<Row> rows;
    for (const auto& b : bodies) {
      const Node* n = scene.node(b);
      const std::string material = n->properties.is_object() ? n->properties.value("material", std::string()) : std::string();
      Row r{n->name.empty() ? std::string("(unnamed)") : n->name, representation_word(n->representation), material, 1, n->linked};
      auto it = std::find_if(rows.begin(), rows.end(), [&](const Row& x) { return x.name == r.name && x.kind == r.kind && x.material == r.material; });
      if (it == rows.end()) rows.push_back(r);
      else ++it->count;
    }
    constexpr size_t kShown = 12;
    const bool materials = std::any_of(rows.begin(), rows.end(), [](const Row& r) { return !r.material.empty(); });
    table = std::string("| Body | Kind |") + (materials ? " Material |" : "") + "\n";
    table += std::string("| --- | --- |") + (materials ? " --- |" : "") + "\n";
    for (size_t k = 0; k < std::min(rows.size(), kShown); ++k) {
      const Row& r = rows[k];
      table += "| " + md_escape(r.name) + (r.count > 1 ? " x" + std::to_string(r.count) : "") + " | " + r.kind + (r.linked ? ", linked" : "") + " |";
      if (materials) table += " " + md_escape(r.material) + " |";
      table += "\n";
    }
    if (rows.size() > kShown) table += "\n... and " + plural(rows.size() - kShown, "more kind of body", "more kinds of body") + ".\n";
    while (!table.empty() && table.back() == '\n') table.pop_back();
  }
  f["bodies"] = table;
  std::string files;
  if (!linked.empty()) {
    files = "Linked files: ";
    for (size_t k = 0; k < linked.size(); ++k) files += (k ? ", " : "") + std::string("`") + linked[k] + "`";
    files += ".";
  }
  f["linked"] = files;
  return f;
}

std::string fill_template(const std::string& tmpl, const std::map<std::string, std::string>& fields) {
  std::string out;
  for (size_t at = 0; at < tmpl.size();) {
    if (tmpl[at] == '{') {
      const size_t close = tmpl.find('}', at);
      if (close != std::string::npos) {
        const auto it = fields.find(tmpl.substr(at + 1, close - at - 1));
        if (it != fields.end()) {
          out += it->second;
          at = close + 1;
          continue;
        }
      }
    }
    if (tmpl[at] != '\r') out += tmpl[at];
    ++at;
  }
  // Empty fields leave no gaps: lines of blanks only become empty, runs of empty lines one, none at either end.
  std::istringstream in(out);
  std::string line, result;
  bool gap = false;
  while (std::getline(in, line)) {
    if (line.find_first_not_of(" \t") == std::string::npos) {
      gap = !result.empty();
      continue;
    }
    if (gap) result += "\n";
    gap = false;
    result += line + "\n";
  }
  return result;
}

std::string block_text(const Document& doc, const Scene& scene, const std::string& rel, const std::string& preview,
                       const std::vector<std::string>& linked, const json& size_mm, const std::string& tmpl) {
  // The markers stay OPAD's whatever the template says: they are how the block is found again.
  const std::string body = fill_template(tmpl.empty() ? default_template() : tmpl, block_fields(doc, scene, rel, preview, linked, size_mm));
  return begin_marker(rel, doc.header.uuid) + "\n" + body + end_marker(rel) + "\n";
}

std::string merge_block(const std::string& existing, const std::string& rel, const std::string& renamedFrom, const std::string& block,
                        const std::string& title) {
  const bool crlf = existing.find("\r\n") != std::string::npos;
  std::string text;
  text.reserve(existing.size());
  for (char c : existing)
    if (c != '\r') text += c;
  Span span = find_block(text, rel);
  if (span.begin == std::string::npos && !renamedFrom.empty()) span = find_block(text, renamedFrom);
  if (span.begin != std::string::npos) {
    text.replace(span.begin, span.end - span.begin, block);
  } else if (text.empty()) {
    text = (title.empty() ? std::string() : "# " + title + "\n\n") + block;
  } else {
    while (!text.empty() && text.back() == '\n') text.pop_back();
    text += "\n\n" + block;
  }
  if (!crlf) return text;
  std::string out;
  out.reserve(text.size() + text.size() / 20);
  for (char c : text) {
    if (c == '\n') out += '\r';
    out += c;
  }
  return out;
}

namespace {

std::string lf(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  for (char c : text)
    if (c != '\r') out += c;
  return out;
}

std::map<std::string, std::string> blocks_of(const std::string& text) {
  std::map<std::string, std::string> out;
  for (const auto& b : blocks_in(text)) {
    const Span span = find_block(text, b.path);
    if (span.begin != std::string::npos) out[b.path] = text.substr(span.begin, span.end - span.begin);
  }
  return out;
}

// The block of `path` out of `text`, with one empty line after it (as merge_block leaves one before the next).
std::string without_block(std::string text, const std::string& path) {
  const Span span = find_block(text, path);
  if (span.begin == std::string::npos) return text;
  text.erase(span.begin, span.end - span.begin);
  // The empty line that parted it from the next one goes too; at the end, one line break stays.
  const bool emptyBefore = span.begin == 0 || (span.begin >= 2 && text[span.begin - 2] == '\n');
  if (emptyBefore && span.begin < text.size() && text[span.begin] == '\n') text.erase(span.begin, 1);
  while (text.size() >= 2 && text[text.size() - 1] == '\n' && text[text.size() - 2] == '\n') text.pop_back();
  if (text == "\n") text.clear();
  return text;
}

// The user's part: every OPAD block out, runs of empty lines as one, none at the ends.
std::string skeleton(std::string text) {
  for (const auto& b : blocks_in(text)) text = without_block(text, b.path);
  std::string out;
  std::istringstream in(text);
  std::string line;
  bool gap = false;
  while (std::getline(in, line)) {
    if (line.find_first_not_of(" \t") == std::string::npos) {
      gap = !out.empty();
      continue;
    }
    if (gap) out += "\n";
    gap = false;
    out += line + "\n";
  }
  return out;
}

}  // namespace

bool merge_readme(const std::string& base, const std::string& ours, const std::string& theirs, std::string& out) {
  const bool crlf = ours.find("\r\n") != std::string::npos;
  const std::string o = lf(base), a = lf(ours), b = lf(theirs);
  const auto bo = blocks_of(o), ba = blocks_of(a), bb = blocks_of(b);
  const std::string so = skeleton(o), sa = skeleton(a), sb = skeleton(b);
  // The user's text decides which side to start from; OPAD's blocks never conflict (the commit writes them again).
  bool fromOurs = true;
  if (sb == so || sb == sa) fromOurs = true;
  else if (sa == so) fromOurs = false;
  else return false;  // both changed the text around the blocks: git's conflict, ours kept
  const auto& mine = fromOurs ? ba : bb;
  const auto& other = fromOurs ? bb : ba;
  std::string text = fromOurs ? a : b;
  if (!fromOurs)  // ours' blocks where both have one
    for (const auto& [path, block] : ba)
      if (bb.count(path)) text = merge_block(text, path, {}, block, {});
  for (const auto& [path, block] : other)  // the other side added a document
    if (!mine.count(path) && !bo.count(path)) text = merge_block(text, path, {}, block, {});
  for (const auto& [path, block] : bo)  // the other side removed one this side kept
    if (mine.count(path) && !other.count(path)) text = without_block(text, path);
  if (crlf) {
    std::string withCr;
    for (char c : text) {
      if (c == '\n') withCr += '\r';
      withCr += c;
    }
    text = withCr;
  }
  out = text;
  return true;
}

Result refresh(const fs::path& top, const fs::path& document, const Options& o) {
  auto check = [&] {
    if (o.cancelled && o.cancelled()) throw Error("cancelled");
  };
  Result r;
  const fs::path topAbs = fs::absolute(top).lexically_normal();
  const fs::path docAbs = fs::absolute(document).lexically_normal();
  const std::string rel = generic(docAbs.lexically_relative(topAbs));
  if (rel.empty() || rel.rfind("..", 0) == 0) throw Error("the document is not inside the repository");
  Document doc = Document::load_index(docAbs);
  Scene scene = resolve(doc);
  check();
  const fs::path readmeFile = topAbs / kFile;
  const std::string existing = o.base ? *o.base : read_file(readmeFile);
  // A renamed or moved document: the block of a file that is gone and had the same uuid.
  std::string renamedFrom;
  bool own = false;
  for (const auto& b : blocks_in(existing)) {
    if (b.path == rel) own = true;
    else if (renamedFrom.empty() && b.uuid == doc.header.uuid && !doc.header.uuid.empty() && !fs::exists(topAbs / path_from_utf8(b.path)))
      renamedFrom = b.path;
  }
  if (own) renamedFrom.clear();
  // The picture.
  bool visible = false, drawing = true;
  Bnd_Box box;
  for (const auto& id : scene.all_bodies()) {
    const Node* n = scene.node(id);
    if (!scene.effectively_visible(id) || n->body_missing || n->opacity <= 0) continue;
    visible = true;
    drawing = drawing && n->representation == "drawing2d";
    box.Add(node_world_bbox(doc, scene, id));
  }
  const std::string picture = preview_path(rel);
  const fs::path pictureFile = topAbs / path_from_utf8(picture);
  if (!renamedFrom.empty() && !o.dry_run) {  // the old name's picture moves along (same bytes: git records a rename)
    const fs::path old = topAbs / path_from_utf8(preview_path(renamedFrom));
    std::error_code e;
    if (fs::exists(old, e) && !fs::exists(pictureFile, e)) {
      fs::create_directories(pictureFile.parent_path(), e);
      fs::rename(old, pictureFile, e);
      if (!e) {
        r.removed.push_back(preview_path(renamedFrom));
        r.written.push_back(picture);
      }
    }
  }
  std::string before = read_file(pictureFile);
  if (before.empty() && o.dry_run && !renamedFrom.empty()) before = read_file(topAbs / path_from_utf8(preview_path(renamedFrom)));
  const std::string text = png_text(before, kKeyword);
  json sizeMm;
  if (!field(text, "size").empty()) {  // the size the picture was drawn at, kept while it is not drawn again
    std::istringstream s(field(text, "size"));
    double x = 0, y = 0, z = 0;
    char sep = 0;
    if (s >> x >> sep >> y >> sep >> z) sizeMm = {x, y, z};
  }
  if (!visible || box.IsVoid()) {
    r.note = "nothing to show";
    if (!before.empty() && !o.dry_run) {
      std::error_code e;
      fs::remove(pictureFile, e);
      if (!e) r.removed.push_back(picture), r.preview_changed = true;
    }
    sizeMm = nullptr;
  } else {
    r.preview = picture;
    const std::string digest = inputs_digest(doc, o);
    if (o.dry_run) {
      // Nothing drawn: the link as the commit will write it, the size the picture was last drawn at.
    } else if (o.render && (before.empty() || field(text, "digest") != digest)) {
      check();
      try {
        RenderOptions opt;
        opt.width = o.width;
        opt.height = o.height;
        opt.camera = Camera::preset(drawing ? "top" : "iso");
        opt.edges = !drawing;
        opt.edge_lines = drawing;
        opt.smooth = true;
        opt.tolerance = std::clamp(std::sqrt(box.SquareExtent()) * 0.001, 0.005, 50.0);
        json receipt;
        const Image img = render_scene(doc, scene, opt, &receipt);
        r.rendered = true;
        check();
        if (receipt.contains("bounds_mm")) {
          const json& b = receipt["bounds_mm"];
          sizeMm = {b[1][0].get<double>() - b[0][0].get<double>(), b[1][1].get<double>() - b[0][1].get<double>(),
                    b[1][2].get<double>() - b[0][2].get<double>()};
        }
        const std::vector<uint8_t> print = fingerprint(img);
        const bool changed = before.empty() || looks_different(print, unhex(field(text, "fingerprint")));
        char size[96] = "";
        if (sizeMm.is_array()) std::snprintf(size, sizeof size, "%.6g,%.6g,%.6g", sizeMm[0].get<double>(), sizeMm[1].get<double>(), sizeMm[2].get<double>());
        // Not visibly changed: the picture stays as committed (no new blob), only its digest is not refreshed either, so
        // the next commit compares again; that costs a drawing, never a picture in the history.
        if (changed) {
          const std::string meta = std::string("v=") + kVersion + " digest=" + digest + " size=" + size + " fingerprint=" + hex(print);
          write_file(pictureFile, encode_png_text(img, {{kKeyword, meta}}));
          r.preview_changed = true;
          if (std::find(r.written.begin(), r.written.end(), picture) == r.written.end()) r.written.push_back(picture);
        }
      } catch (const Error& e) {
        if (std::string(e.what()) == "cancelled") throw;
        r.note = std::string("the preview could not be drawn: ") + e.what();
        if (before.empty()) r.preview.clear();
      } catch (const std::exception& e) {
        r.note = std::string("the preview could not be drawn: ") + e.what();
        if (before.empty()) r.preview.clear();
      }
    } else if (before.empty()) {
      r.preview.clear();  // not drawn (Options::render false) and none yet: no link to a missing file
    }
  }
  check();
  // The text.
  std::vector<std::string> linked;
  for (const auto& p : linked_files(doc)) {
    const fs::path abs = p.is_absolute() ? p : (docAbs.parent_path() / p);
    const fs::path relPath = abs.lexically_normal().lexically_relative(topAbs);
    const std::string s = generic(relPath);
    linked.push_back(!s.empty() && s.rfind("..", 0) != 0 ? s : file_name(generic(p)));
  }
  const std::string block = block_text(doc, scene, rel, r.preview, linked, sizeMm, o.template_text);
  const std::string title = generic(topAbs.filename());
  const std::string merged = merge_block(existing, rel, renamedFrom, block, title.empty() ? path_to_utf8(docAbs.stem()) : title);
  r.readme_text = merged;
  if (o.dry_run) {
    r.readme_changed = merged != existing;
    return r;
  }
  if (merged != existing) {
    write_file(readmeFile, merged);
    r.readme_changed = true;
    r.written.push_back(kFile);
  }
  return r;
}

bool write_readme(const fs::path& top, const std::string& text) {
  const fs::path file = fs::absolute(top).lexically_normal() / kFile;
  if (read_file(file) == text) return false;
  write_file(file, text);
  return true;
}

}  // namespace opad::readme
