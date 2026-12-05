#pragma once
#include <atomic>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include "json.hpp"
#include "util.hpp"

namespace opad {

constexpr int kFormatVersion = 2; // multiline sketch records; version 1 remains readable

struct Header {
  int format = kFormatVersion;
  std::string uuid;
  std::string units = "mm";
  std::string created;
  std::string generator;
  json to_json() const;
  static Header from_json(const json& j);
};

// One line of the operation log. `raw` is the exact text persisted in the file (empty until first save);
// on save, persisted ops are written back verbatim so earlier lines never change (F7).
struct Op {
  std::string id;
  std::string type;
  json data;
  std::string raw;
};

// One immutable, content-addressed body-store entry (F3/F4). key = SHA-256 hex of `brep`.
struct BodyEntry {
  std::string key;
  json meta;         // name, color, units, source, ...
  std::string brep;  // OCCT ASCII BREP, LF line endings, trailing newline
  // Index mode (Document::parse_index): the entry's lines in the text the document was read from, neither copied nor
  // verified when read; `brep` stays empty. text() is the BREP either way, as stored (sizes, saving, outlines).
  std::string_view indexed;
  std::string_view text() const { return indexed.empty() ? std::string_view(brep) : indexed; }
  // The BREP for using it (a shape, a copy into another store): an index-mode entry is hashed against its key on the
  // first call only (any thread) and throws on this and every later call when it does not match. Other entries were
  // verified when read.
  std::string_view checked_text() const;
  struct Check {  // 0 not hashed yet, 1 matches the key, 2 does not
    mutable std::atomic<unsigned char> state{0};
    Check() = default;
    Check(const Check& o) noexcept : state(o.state.load()) {}  // noexcept: vector growth moves entries, never copies their BREP
    Check& operator=(const Check& o) noexcept { state = o.state.load(); return *this; }
  } check;
  bool external = false;  // a linked asset's body (assets.hpp): its shape comes from the file, never from the store
};
static_assert(std::is_nothrow_move_constructible_v<BodyEntry> && std::is_nothrow_move_assignable_v<BodyEntry>);

// An op taken out of the log for good (Document::remove_ops) and where it stood, so it can be put back (undo).
struct RemovedOp {
  size_t index = 0;  // its place in the log before anything was removed
  Op op;             // persisted text intact
  bool persisted = false;  // it was in the file read or last saved
};

// A body entry taken out of the store (Document::take_bodies) and where it stood.
struct RemovedBody {
  size_t index = 0;  // its place in the store before anything was taken
  BodyEntry entry;
};

struct ShapeCache;  // opaque; defined in geometry.cpp
std::shared_ptr<ShapeCache> make_shape_cache();

class Document {
 public:
  Document();
  static Document create(const std::string& units = "mm");
  // `skip_body(key)` true leaves that body entry out, unread and unverified (a version compared with one already
  // in memory needs only the bodies it does not have).
  using BodyFilter = std::function<bool(const std::string& key)>;
  // `progress` (optional) gets the fraction read and parsed, by bytes, and returns false to cancel (Error "cancelled").
  using Progress = std::function<bool(double)>;
  static Document load(const std::filesystem::path& path, const BodyFilter& skip_body = {}, const Progress& progress = {});
  static Document parse(const std::string& text, const std::filesystem::path& origin = {}, const BodyFilter& skip_body = {},
                        const Progress& progress = {});
  // Index mode, for reading a version rather than editing it (diff, compare, textconv, history): body entries are
  // listed with their meta but their BREP is neither copied nor hashed (git or the session that wrote it verified it).
  // The document keeps the text; a body's BREP is read from there when it is asked for and hashed the first time it is
  // used (BodyEntry::checked_text: a shape, a move into another store). Saves byte-identically.
  static Document load_index(const std::filesystem::path& path, const BodyFilter& skip_body = {});
  static Document parse_index(std::string text, const std::filesystem::path& origin = {}, const BodyFilter& skip_body = {});
  bool indexed() const { return source_ != nullptr; }

  std::string serialize() const;
  // An op's text as serialize() writes it: the persisted text, else the record made from its data (no trailing newline).
  static std::string op_text(const Op& op);
  // A body entry's lines as serialize() writes them, in bytes: its "#body" line and its BREP (0 for a linked asset's).
  static size_t entry_bytes(const BodyEntry& entry);
  void save();                                     // to `path`
  void save_as(const std::filesystem::path& path);

  // Validates the op, fills in id/ts/by when absent, appends and returns it.
  const Op& append(json op, const std::string& author = {});
  // Adds a body entry (no-op when the key already exists). Returns the key.
  std::string add_body(const std::string& brep, json meta);
  // The same with the key the caller computed (sha256_hex(brep), on a worker) and the text moved in: nothing hashed or
  // copied here, so a commit on the UI thread stays cheap however big the bodies (an embedded Engine: 2 s of hashing).
  std::string add_body(const std::string& key, std::string&& brep, json meta);
  // Viewer mode: a body that exists only as a live shape in the shape cache, with no BREP text. A document
  // holding such bodies cannot be serialised (see has_live_bodies).
  std::string add_live_body(const std::string& key, json meta);
  bool has_live_bodies() const;
  // A linked asset's body (assets.hpp): registered when the asset is read, never written by serialize(), so a saved
  // document refers to it by key only (an older build shows such a body as missing).
  std::string add_external_body(const std::string& key, json meta);
  // Ops already in the file (save writes them back verbatim); later ones may still be rewritten (rebase_asset_paths).
  size_t persisted_ops() const { return persisted_ops_; }
  void rewrite_op(size_t index, json data);  // an op not saved yet, same id and type; validated, its text made anew
  const BodyEntry* body(const std::string& key) const;
  bool has_body(const std::string& key) const { return bodies_index_.count(key) > 0; }
  std::vector<std::string> body_keys() const;
  size_t body_count() const { return bodies_.size(); }
  const std::vector<BodyEntry>& bodies() const { return bodies_; }
  // Rebuilds the body store as `keys` in that order, each kept from this store or moved out of `from` (verified when
  // that was parsed; an index-mode entry not checked yet is hashed here), then this store's other entries when
  // `keep_others`. Throws, changing nothing, when a key is in neither or a moved entry does not match its key.
  void arrange_bodies(const std::vector<std::string>& keys, Document& from, bool keep_others);

  // Removes body entries that no live (non-tombstoned) op references. Returns removed keys.
  std::vector<std::string> gc();
  // The body keys gc keeps: those the effective log's imports, feature results and sheet records name (and an issued
  // revision's log, and any key an op of a newer build mentions). `tombstoned_too`: as if no delete op had been made (the
  // bodies a Restore would need again).
  std::set<std::string> live_body_keys(bool tombstoned_too = false) const;
  // Takes the entries `keys` names out of the store and returns them with their places (BREP text moved, not copied);
  // unknown keys are skipped. put_bodies puts such a list back where it was (undo: the store's order, so a save after undo
  // writes the file as before); keys the store holds already are skipped.
  std::vector<RemovedBody> take_bodies(const std::vector<std::string>& keys);
  void put_bodies(std::vector<RemovedBody> removed);

  // Undo support: removes every op after the first `count` (returning them, persisted text intact) and puts
  // them back. A restored op serialises byte-identically, so undo + redo + save leaves the file unchanged.
  std::vector<Op> truncate_ops(size_t count);
  void restore_ops(std::vector<Op> removed);

  // Deleting ops for good, no tombstone: `ids` and every edit or delete aimed at a removed op (transitively) leave the
  // log. Nothing else is touched: what a later op says about them (a feature's input, a regen's result, a reference)
  // resolves as missing, which is the designer's to mend. Returns them first to last with their places; unknown ids are
  // skipped. reinsert_ops puts such a list back where it was (byte-identical on save).
  std::vector<RemovedOp> remove_ops(const std::vector<std::string>& ids);
  void reinsert_ops(std::vector<RemovedOp> removed);
  // What remove_ops(ids) would take out, in log order (no change).
  std::vector<std::string> removal_closure(const std::vector<std::string>& ids) const;

  const Op* find_op(const std::string& id) const;
  bool is_deleted(const std::string& op_id) const;

  Header header;
  std::vector<Op> ops;
  std::filesystem::path path;
  bool dirty = false;
  std::shared_ptr<ShapeCache> shape_cache;  // lazily filled by geometry.hpp helpers

  static void validate_op(const json& op);
  static const std::vector<std::string>& op_types();
  // False for an op type of a newer build. Such an op loads as an opaque record (UI-65): saved back byte for byte,
  // reported unresolved and never applied by replay, refused as an edit target; gc keeps the body keys it mentions.
  static bool known_type(const std::string& type);

 private:
  static Document parse_text(std::string_view text, const std::filesystem::path& origin, const BodyFilter& skip_body, bool index,
                             const Progress& progress = {});
  std::vector<BodyEntry> bodies_;
  std::unordered_map<std::string, size_t> bodies_index_;
  size_t persisted_ops_ = 0;
  std::shared_ptr<const std::string> source_;  // index mode: the text the entries' views point into
};

}  // namespace opad
