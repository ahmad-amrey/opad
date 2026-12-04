// README.md and preview pictures for documents under version control (opad/repo_readme.hpp): the block per document, the
// user's text kept, a picture written only when the design looks different, renames followed.
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "check.hpp"
#include "opad/commands.hpp"
#include "opad/drawing_io.hpp"
#include "opad/repo_readme.hpp"
#include "opad/scene.hpp"
#include "opad/util.hpp"

#define CHECK_MSG(expr, msg)   do {     if (!(expr)) throw check::Failure(std::string(__FILE__) + ":" + std::to_string(__LINE__) + " CHECK(" #expr ") " + std::string(msg));   } while (0)

namespace fs = std::filesystem;
using namespace opad;

namespace {

std::string slurp(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  std::ostringstream s;
  s << f.rdbuf();
  return s.str();
}

void spit(const fs::path& p, const std::string& text) {
  std::ofstream f(p, std::ios::binary);
  f << text;
}

bool has(const std::vector<std::string>& v, const std::string& s) { return std::find(v.begin(), v.end(), s) != v.end(); }

struct Repo {
  fs::path top;
  Repo() {
    top = fs::temp_directory_path() / ("opad-readme-" + new_uuid()) / "Gearbox";
    fs::create_directories(top);
  }
  ~Repo() {
    std::error_code e;
    fs::remove_all(top.parent_path(), e);
  }
  // A document holding one body read from a small STL (a box of `size` mm).
  fs::path document(const std::string& name, double size = 10) {
    const fs::path stl = top.parent_path() / (name + ".stl");
    const double s = size;
    std::ostringstream m;
    m << "solid t\n";
    const double v[8][3] = {{0, 0, 0}, {s, 0, 0}, {s, s, 0}, {0, s, 0}, {0, 0, s}, {s, 0, s}, {s, s, s}, {0, s, s}};
    const int f[12][3] = {{0, 2, 1}, {0, 3, 2}, {4, 5, 6}, {4, 6, 7}, {0, 1, 5}, {0, 5, 4}, {1, 2, 6}, {1, 6, 5}, {2, 3, 7}, {2, 7, 6}, {3, 0, 4}, {3, 4, 7}};
    for (const auto& t : f) {
      m << "facet normal 0 0 0\nouter loop\n";
      for (int k = 0; k < 3; ++k) m << "vertex " << v[t[k]][0] << " " << v[t[k]][1] << " " << v[t[k]][2] << "\n";
      m << "endloop\nendfacet\n";
    }
    m << "endsolid t\n";
    spit(stl, m.str());
    Document doc = Document::create();
    import_file(doc, stl, {});
    const fs::path file = top / (name + ".opad");
    doc.save_as(file);
    return file;
  }
};

std::string body_of(const fs::path& file) {
  const Document doc = Document::load(file);
  return resolve(doc).all_bodies().front();
}

void run(const fs::path& file, const std::string& command, const json& args) {
  Document doc = Document::load(file);
  commands::run(command, args, &doc);
  doc.save();
}

}  // namespace

TEST(fingerprint_tells_visible_changes_from_noise) {
  Image a;
  a.width = 800;  // the picture's size: a cell is 12.5 px square
  a.height = 500;
  a.rgb.assign(size_t(a.width) * a.height * 3, 255);
  for (int y = 150; y < 350; ++y)
    for (int x = 250; x < 550; ++x) {
      uint8_t* p = a.px(x, y);
      p[0] = p[1] = p[2] = 120;
    }
  Image noisy = a;  // a few edge pixels the other way
  for (int y = 150; y < 154; ++y) noisy.px(249, y)[0] = noisy.px(99, y)[1] = noisy.px(99, y)[2] = 120;
  Image moved = a;  // the shape grew by a strip
  for (int y = 150; y < 350; ++y)
    for (int x = 550; x < 566; ++x) moved.px(x, y)[0] = moved.px(x, y)[1] = moved.px(x, y)[2] = 120;
  Image tinted = a;  // another colour, same shape
  for (int y = 150; y < 350; ++y)
    for (int x = 250; x < 550; ++x) tinted.px(x, y)[0] = 200;
  const auto fa = readme::fingerprint(a);
  CHECK(fa.size() == 64u * 40u);
  CHECK(!readme::looks_different(fa, readme::fingerprint(a)));
  CHECK(!readme::looks_different(fa, readme::fingerprint(noisy)));
  CHECK(readme::looks_different(fa, readme::fingerprint(moved)));
  CHECK(readme::looks_different(fa, readme::fingerprint(tinted)));
  CHECK(readme::looks_different(fa, {}));  // no fingerprint (a picture drawn by hand): different
  // The PNG keeps its text before the picture's data.
  const std::string png = readme::encode_png_text(a, {{"opad-preview", "v=1 digest=abc"}, {"other", "x"}});
  CHECK(readme::png_text(png, "opad-preview") == "v=1 digest=abc");
  CHECK(readme::png_text(png, "other") == "x");
  CHECK(readme::png_text(png, "missing").empty());
  CHECK(readme::png_text(encode_png(a), "opad-preview").empty());
}

TEST(readme_block_and_picture_follow_the_document) {
  Repo repo;
  const fs::path part = repo.document("part");
  const fs::path readmeFile = repo.top / "README.md";
  const fs::path picture = repo.top / ".opad/previews/part.png";

  // Versioning starts: README.md made with the folder's name, the document's block, its picture.
  readme::Result r = readme::refresh(repo.top, part);
  CHECK(r.readme_changed && r.preview_changed && r.rendered);
  CHECK(has(r.written, "README.md") && has(r.written, ".opad/previews/part.png") && r.removed.empty());
  CHECK(r.preview == ".opad/previews/part.png" && r.note.empty());
  std::string text = slurp(readmeFile);
  CHECK_MSG(text.rfind("# Gearbox\n\n<!-- >>> OPAD: part.opad (", 0) == 0, text);
  CHECK(text.find("## part.opad\n") != std::string::npos);
  CHECK(text.find("![part.opad](.opad/previews/part.png)") != std::string::npos);
  CHECK_MSG(text.find("1 body, about 10 x 10 x 10 mm.") != std::string::npos, text);
  CHECK(text.find("<!-- <<< OPAD: part.opad -->") != std::string::npos);
  CHECK(fs::exists(picture));
  const std::string first = slurp(picture);
  CHECK(readme::png_text(first, "opad-preview").find("digest=") != std::string::npos);

  // Nothing changed: nothing drawn, nothing written.
  r = readme::refresh(repo.top, part);
  CHECK(!r.rendered && !r.readme_changed && !r.preview_changed && r.written.empty());

  // The user's own text around the block stays; a rename of the body changes the text, not the picture.
  spit(readmeFile, "Intro by hand.\n\n" + slurp(readmeFile) + "\nNotes by hand.\n");
  run(part, "rename", {{"target", body_of(part)}, {"name", "Housing"}});
  r = readme::refresh(repo.top, part);
  CHECK(r.rendered && r.readme_changed && !r.preview_changed);
  CHECK(has(r.written, "README.md") && !has(r.written, ".opad/previews/part.png"));
  CHECK(slurp(picture) == first);  // the same blob: the history gains no picture
  text = slurp(readmeFile);
  CHECK(text.rfind("Intro by hand.\n\n# Gearbox\n\n<!-- >>> OPAD: part.opad", 0) == 0);
  CHECK(text.find("\nNotes by hand.\n") != std::string::npos);
  CHECK(text.find("| Housing | mesh |") != std::string::npos);

  // A new colour shows: a new picture.
  run(part, "appearance", {{"target", body_of(part)}, {"color", {0.9, 0.1, 0.1}}});
  r = readme::refresh(repo.top, part);
  CHECK(r.rendered && r.preview_changed && has(r.written, ".opad/previews/part.png"));
  CHECK(slurp(picture) != first);

  // Renamed on disk: the block and its picture follow, the heading says the latest name.
  const fs::path bracket = repo.top / "bracket.opad";
  fs::rename(part, bracket);
  r = readme::refresh(repo.top, bracket);
  CHECK(has(r.removed, ".opad/previews/part.png") && has(r.written, ".opad/previews/bracket.png") && has(r.written, "README.md"));
  CHECK(!fs::exists(picture) && fs::exists(repo.top / ".opad/previews/bracket.png"));
  text = slurp(readmeFile);
  CHECK(text.find("## bracket.opad\n") != std::string::npos && text.find("part.opad") == std::string::npos);
  CHECK(readme::blocks_in(text).size() == 1 && readme::blocks_in(text)[0].path == "bracket.opad");

  // A second document gets a block of its own after the first; CRLF line endings stay.
  spit(readmeFile, [&] {
    std::string crlf;
    for (char c : slurp(readmeFile)) {
      if (c == '\n') crlf += '\r';
      crlf += c;
    }
    return crlf;
  }());
  fs::create_directories(repo.top / "sub");
  const fs::path cover = repo.document("cover", 40);
  fs::rename(cover, repo.top / "sub/cover.opad");
  r = readme::refresh(repo.top, repo.top / "sub/cover.opad");
  CHECK(has(r.written, ".opad/previews/sub/cover.png"));
  text = slurp(readmeFile);
  CHECK(text.find("\r\n## cover.opad\r\n") != std::string::npos && text.find("about 40 x 40 x 40 mm") != std::string::npos);
  const auto blocks = readme::blocks_in(text);
  CHECK(blocks.size() == 2 && blocks[0].path == "bracket.opad" && blocks[1].path == "sub/cover.opad");
  CHECK(text.find("\n\n") == std::string::npos);  // every line break is CRLF

  // A document outside the repository is refused.
  CHECK_THROWS(readme::refresh(repo.top / "sub", bracket));
}

TEST(template_and_dry_run) {
  Repo repo;
  const fs::path part = repo.document("part");
  // A layout of the user's: their own heading, unknown words kept, empty fields leave no gap.
  readme::Options o;
  o.template_text = "### Design {name}\n\n{about}\n\n{summary}\n{nonsense}\n";
  o.dry_run = true;
  readme::Result r = readme::refresh(repo.top, part, o);
  CHECK(r.written.empty() && !fs::exists(repo.top / "README.md") && !fs::exists(repo.top / ".opad"));  // nothing written
  CHECK_MSG(r.readme_text.find("### Design part.opad\n\n1 body.\n{nonsense}\n<!-- <<< OPAD: part.opad -->") != std::string::npos, r.readme_text);
  // The same, written; then the user's edit of the whole file replaces it.
  o.dry_run = false;
  r = readme::refresh(repo.top, part, o);
  CHECK(slurp(repo.top / "README.md") == r.readme_text && r.readme_text.find("about 10 x 10 x 10 mm") != std::string::npos);
  CHECK(readme::write_readme(repo.top, "Mine.\n"));
  CHECK(!readme::write_readme(repo.top, "Mine.\n"));
  CHECK(slurp(repo.top / "README.md") == "Mine.\n");
  // A dry run starts from given text when asked (documents previewed one after another).
  o.dry_run = true;
  o.base = std::string("Start.\n");
  r = readme::refresh(repo.top, part, o);
  CHECK(r.readme_text.rfind("Start.\n\n<!-- >>> OPAD: part.opad", 0) == 0);
  CHECK(readme::default_template().find("{picture}") != std::string::npos);
}

TEST(readme_merges_around_the_blocks) {
  auto block = [](const std::string& rel, const std::string& body) {
    return "<!-- >>> OPAD: " + rel + " (u-" + rel + ") written by OPAD -->\n## " + rel + "\n\n" + body + "\n<!-- <<< OPAD: " + rel + " -->\n";
  };
  const std::string base = "# Box\n\n" + block("a.opad", "1 body.");
  const std::string ours = "# Box\n\n" + block("a.opad", "2 bodies.");
  const std::string theirs = "Intro.\n\n# Box\n\n" + block("a.opad", "3 bodies.") + "\n" + block("b.opad", "1 body.") + "\nNotes.\n";
  std::string out;
  // Theirs changed the user's text and added a document: theirs' text, ours' block where both have one, theirs' new block.
  CHECK(readme::merge_readme(base, ours, theirs, out));
  CHECK_MSG(out == "Intro.\n\n# Box\n\n" + block("a.opad", "2 bodies.") + "\n" + block("b.opad", "1 body.") + "\nNotes.\n", out);
  // The other way round: ours' text stays as it is, theirs' new block appended.
  CHECK(readme::merge_readme(base, theirs, ours, out));
  CHECK_MSG(out == theirs, out);
  // A document theirs removed loses its block; ours' CRLF stays.
  const std::string two = "# Box\n\n" + block("a.opad", "1 body.") + "\n" + block("b.opad", "1 body.");
  std::string crlf;
  for (char c : "# Box\n\n" + block("a.opad", "2 bodies.") + "\n" + block("b.opad", "2 bodies.")) {
    if (c == '\n') crlf += '\r';
    crlf += c;
  }
  CHECK(readme::merge_readme(two, crlf, "# Box\n\n" + block("a.opad", "1 body."), out));
  CHECK_MSG(out.find("b.opad") == std::string::npos && out.find("2 bodies.\r\n") != std::string::npos, out);
  CHECK(out.find("\n\n") == std::string::npos && out.substr(out.size() - 2) == "\r\n");
  // Both changed the user's text: a conflict (git's own markers, ours left as it was).
  CHECK(!readme::merge_readme(base, "Mine.\n\n" + ours, "Yours.\n\n" + theirs, out));
}

CHECK_MAIN()
