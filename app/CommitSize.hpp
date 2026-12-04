#pragma once
// Files too big for a hosting service, checked before they go into a commit (Qt Core only: the panel's Commit dialog,
// and the agents' git_commit in opad and opad-cli). GitHub refuses any file over 100 MB (opad::docsize::kHostLimit) and a
// commit that holds one cannot be pushed there until history is rewritten; from 50 MB on (kWarnLimit, git::pushWarnings'
// threshold) it is worth a word. Files Git LFS stores are pointers in the history and never count. An .opad over the warning
// size says what Reduce file size (opad/doc_size.hpp) would save.
#include <QList>
#include <QString>
#include <QStringList>

#include "Git.hpp"
#include "opad/json.hpp"

namespace commitsize {

struct File {
  QString path;        // relative to the repository's top
  qint64 bytes = 0;    // what goes into the history
  qint64 saves = 0;    // an .opad: what optimizing would take out (0: nothing, or not an .opad)
  bool over() const;   // over the hosting limit
};

// The staged blobs (after git add) of `paths` (empty: everything staged) that differ from HEAD, at or over the warning size,
// biggest first. Worker thread.
QList<File> staged(const git::Context& c, const QString& top, const QStringList& paths, const git::RunOptions& o = {});
// The same for work-tree files about to be added (folders walked), skipping those Git LFS takes. Worker thread.
QList<File> worktree(const git::Context& c, const QString& top, const QStringList& paths, const git::RunOptions& o = {});
// What optimizing the .opad `file` would save (bytes), read in index mode. Worker thread.
qint64 opadSavings(const QString& file);
// One sentence for a file: its size, the limit, what to do.
QString sentence(const File& f);
// For agents: {"path", "bytes", "size", "over_limit", "optimize_saves"?, "text"}.
opad::json toJson(const File& f);

}  // namespace commitsize
