#pragma once
// What makes an .opad file big, and what of it can go (command `size`, `optimize`; the app's File size panel; the
// commit checks). The file is the op log plus the body store (document.hpp's layout); a body entry stays in the store
// once added, so a scan whose import was deleted for good (remove_ops keeps the entry for undo), the bodies an edit's
// regeneration replaced and those of a cancelled or undone step all ride along until the store is cleaned.
//
// Each body entry is in one state:
//   live          the current model uses it: an import's node, a feature's result, a sheet's geometry, an issued revision
//   deleted       only a tombstoned step uses it (a "delete" op): Restore needs it again, so it is kept unless asked
//   superseded    an earlier result of a feature (or an import's earlier nodes) that a later edit or regeneration replaced:
//                 nothing reads it, roll-back included (it resolves the effective log)
//   unreferenced  no op mentions its key at all (a step removed for good, an undone import, an old cancelled read)
//   linked        a linked asset's body: read from its file, never written into the document (0 bytes)
// Optimising takes out the superseded and unreferenced entries (and the deleted ones when asked); the op log is never
// touched (append-only). Undo in the app puts the entries back (Document::put_bodies).
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "document.hpp"

namespace opad::docsize {

// GitHub refuses any file over 100 MiB; the push check (git::pushWarnings) warns from 50 MiB on. The commit checks use both.
constexpr std::uint64_t kHostLimit = std::uint64_t(100) << 20;
constexpr std::uint64_t kWarnLimit = std::uint64_t(50) << 20;

struct Use {
  std::string op, op_type, op_name;  // the step
  std::string node, node_name;       // the body node it gives (an import's node, a feature result's body)
};

struct Body {
  std::string key, name, state;  // state as above
  std::uint64_t bytes = 0;       // what the entry takes in the file
  std::string representation;    // "points", "mesh" or empty (a solid)
  std::uint64_t points = 0;      // a point cloud's
  std::string source;            // the file it was read from, when known
  std::vector<Use> uses;         // the steps that use it (live / deleted) or used it (superseded)
  std::string what;              // in words, for people
};

struct OpRow {
  std::string id, type, name, state;  // state: live | deleted (a tombstoned step) | change (edit, regen, delete)
  std::uint64_t bytes = 0;
  std::string what;
};

struct Linked {
  std::string op, name, path, kind;
  std::uint64_t file_bytes = 0;  // as the asset recorded it
  int bodies = 0;
};

struct Category {
  std::size_t count = 0;
  std::uint64_t bytes = 0;
};

struct Report {
  std::uint64_t total = 0, header = 0, ops = 0, bodies = 0;  // total = what serialize() writes
  std::map<std::string, Category> op_types;
  std::map<std::string, Category> states;  // body entries per state
  std::vector<OpRow> op_rows;              // biggest first
  std::vector<Body> body_rows;             // biggest first
  std::vector<Linked> linked;
  json suggestions = json::array();        // {"kind": "link"|..., "op", "name", "bytes", "text"}
};

// Reads the document only (any thread, the caller holding it still): sizes are the serialised ones, no file is read.
Report analyze(const Document& doc);
// What a save would write, within a few bytes per entry, without reading the BREP texts (cheap enough for a click: per
// op and entry, never per byte).
std::uint64_t estimate(const Document& doc);

struct Options {
  bool unreferenced = true;
  bool superseded = true;
  bool deleted = false;  // the bodies of tombstoned steps: Restore can no longer bring them back
};

// The entries `opt` takes out, biggest first.
std::vector<std::string> plan(const Report& report, const Options& opt);
std::uint64_t plan_bytes(const Report& report, const std::vector<std::string>& keys);

// The report as JSON: `limit` rows of ops and bodies (biggest first; 0 = all), totals, per type and state, what optimising
// would save per category, linked assets and suggestions, and a `summary` sentence.
json to_json(const Report& report, std::size_t limit = 20);

// Takes out what `opt` says (dry_run: nothing) and reports {before, after, saved, removed: {state: {count, bytes}},
// entries: [...the biggest, in words], summary}. The caller saves.
json optimize(Document& doc, const Options& opt, bool dry_run = false, std::vector<RemovedBody>* removed = nullptr);

// "135.8 MB", "512 KB", "88 bytes" (decimal-ish, as people read file sizes: 1 MB = 1024 KiB here, as git and Explorer do).
std::string format_bytes(std::uint64_t bytes);

}  // namespace opad::docsize
