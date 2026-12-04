#pragma once
// A README for designs under version control: when a document's folder becomes a repository, and before each commit of
// the document, `refresh` keeps a block about it in <top>/README.md (its file name, a preview picture, a short summary of
// what it holds) and the picture itself in <top>/.opad/previews/. Plain C++ without Qt or git, so every front end that
// commits (the desktop app's Commit, the agents' git_commit and git_init, other front ends) calls the same code and stages
// what it returns.
//
// README.md: OPAD writes one marked block per document and never touches a line outside them (the user's own text):
//   <!-- >>> OPAD: parts/bracket.opad (uuid) ... -->
//   ## bracket.opad
//   ![bracket.opad](.opad/previews/parts/bracket.png)
//   3 bodies in 2 components, about 120 x 80 x 40 mm. ...
//   <!-- <<< OPAD: parts/bracket.opad -->
// A block is found by the document's path; a document renamed or moved takes over the block of its old path when that
// file is gone and the uuid matches, so the heading always shows the latest name (and its picture moves along: git sees a
// rename, no new picture). A new README starts with the folder's name as its title.
//
// The picture is redrawn only when the design looks different, so the history holds a new picture only for commits that
// changed what it shows: the rasteriser is deterministic, and the PNG carries (in a tEXt chunk) a 64 x 40 fingerprint of
// itself and a digest of what it was drawn from. Same digest: not drawn at all. Otherwise drawn and compared with the
// fingerprint: kept when no cell's brightness moved by more than a few levels (a hair of tessellation or rounding on
// another machine), written when the shape, colour, framing or anything else visible moved.
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "render.hpp"

namespace opad::readme {

inline constexpr const char* kFile = "README.md";
inline constexpr const char* kPreviewDir = ".opad/previews";

struct Options {
  int width = 800, height = 500;    // the picture
  bool render = true;               // false: the text only (the picture's link kept as it is)
  // The block's layout (the user's, setting git/readmeTemplate): Markdown with {fields} (block_fields); empty: the default.
  std::string template_text;
  // Nothing written, moved or drawn: Result::readme_text is README.md as the commit would make it (the Commit dialog shows it
  // for editing), with the picture's link and the size it was last drawn at.
  bool dry_run = false;
  // README.md's text to start from instead of the file (several documents previewed one after another); unset: the file.
  std::optional<std::string> base;
  std::function<bool()> cancelled;  // asked between the steps; throws Error("cancelled")
};

struct Result {
  // Relative to the top, '/' separated, UTF-8: what was written (stage these) and what was removed (a renamed document's
  // old picture, an emptied document's picture: stage their removal when git tracks them).
  std::vector<std::string> written, removed;
  std::string preview;  // the document's picture path (relative), whether written now or not; empty: none (nothing to show)
  bool readme_changed = false, preview_changed = false;
  bool rendered = false;  // drawn this time (else the digest matched, or Options::render was false)
  std::string note;       // why there is no picture, or what failed while drawing it (the text is written anyway)
  std::string readme_text;  // README.md as written (or, dry run, as it would be)
};

// Brings README.md's block for the document `document` (an .opad inside `top`, the repository's top folder) and its
// picture up to date. Reads the document from disk (index mode: save it first). Throws Error when it cannot read the
// document or write README.md; a picture that cannot be drawn is a note.
Result refresh(const std::filesystem::path& top, const std::filesystem::path& document, const Options& options = {});

// README.md replaced by `text` (the user's edit before a commit); whether it changed. Throws when it cannot be written.
bool write_readme(const std::filesystem::path& top, const std::string& text);

// git's merge of README.md (OPAD's merge driver takes it by its name, .gitattributes "/README.md merge=opad"): OPAD's
// blocks never conflict, ours kept where both have one (the merge's commit writes them again), a document the other side
// added gets its block, one it removed loses it; the user's text around them merges when only one side changed it. False:
// both changed that text (git's conflict, ours left as it was).
bool merge_readme(const std::string& base, const std::string& ours, const std::string& theirs, std::string& out);

// The pieces, for tests and other front ends.
// The block's default layout, and the fields a template may use: {name} (file name), {path}, {uuid}, {picture} (the image
// line), {picture_path}, {title}, {description}, {about} (title: description), {summary} (bodies, size, counts), {size},
// {features} (by kind), {bodies} (a table, the first dozen kinds), {linked} (the linked files). An unknown {word} stays as
// written; lines left empty collapse, so a field with nothing to say leaves no gap.
std::string default_template();
std::map<std::string, std::string> block_fields(const Document& doc, const Scene& scene, const std::string& documentRel, const std::string& preview,
                                                const std::vector<std::string>& linked, const json& size_mm);
std::string fill_template(const std::string& tmpl, const std::map<std::string, std::string>& fields);
std::string preview_path(const std::string& documentRel);  // "parts/bracket.opad" -> ".opad/previews/parts/bracket.png"
// The block's text (LF, markers included) for the document read from `doc` (resolved as `scene`); `size_mm` [x, y, z] of
// what the picture drew, null when unknown.
std::string block_text(const Document& doc, const Scene& scene, const std::string& documentRel, const std::string& preview,
                       const std::vector<std::string>& linked, const json& size_mm = nullptr, const std::string& tmpl = {});
// README.md's text with the document's block replaced or added (the old path's block taken over when `renamedFrom` is
// set); `title` heads a new README. Line endings follow the existing text (CRLF kept).
std::string merge_block(const std::string& existing, const std::string& documentRel, const std::string& renamedFrom,
                        const std::string& block, const std::string& title);
struct BlockInfo {
  std::string path, uuid;
};
std::vector<BlockInfo> blocks_in(const std::string& readme);  // the documents README.md has a block for, in order

// The picture's fingerprint: brightness per cell of a 64 x 40 grid (area averages), and whether two differ visibly.
std::vector<uint8_t> fingerprint(const Image& img);
bool looks_different(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b);
// A PNG with tEXt chunks (keyword, text), and the text of one chunk of a PNG file's bytes (empty: none).
std::string encode_png_text(const Image& img, const std::vector<std::pair<std::string, std::string>>& text);
std::string png_text(const std::string& png, const std::string& keyword);

}  // namespace opad::readme
