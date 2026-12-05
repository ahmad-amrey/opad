#include "CommitSize.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QHash>
#include <algorithm>
#include <filesystem>

#include "opad/doc_size.hpp"

namespace commitsize {
namespace {

constexpr const char* kContext = "CommitSize";
QString tr(const char* text) { return QCoreApplication::translate(kContext, text); }

QString mb(qint64 bytes) { return QString::fromStdString(opad::docsize::format_bytes(std::uint64_t(std::max<qint64>(bytes, 0)))); }

bool isOpad(const QString& path) { return path.endsWith(QStringLiteral(".opad"), Qt::CaseInsensitive); }

void addSavings(const QString& top, QList<File>& files) {
  for (File& f : files)
    if (isOpad(f.path)) f.saves = opadSavings(top + '/' + f.path);
  std::sort(files.begin(), files.end(), [](const File& a, const File& b) { return a.bytes > b.bytes; });
}

}  // namespace

bool File::over() const { return std::uint64_t(bytes) > opad::docsize::kHostLimit; }

QList<File> staged(const git::Context& c, const QString& top, const QStringList& paths, const git::RunOptions& o) {
  QStringList names{"--literal-pathspecs", "diff", "--cached", "--name-only", "--no-renames", "-z", "--diff-filter=ACMRT"};
  if (!paths.isEmpty()) names << "--" << paths;
  const git::Result changed = git::run(c, names, o);
  if (!changed.ok()) return {};
  QStringList files;
  for (const QByteArray& p : changed.out.split('\0'))
    if (!p.isEmpty()) files << QString::fromUtf8(p);
  if (files.isEmpty()) return {};
  const git::Result index = git::run(c, QStringList{"--literal-pathspecs", "ls-files", "-s", "-z", "--"} + files, o);
  if (!index.ok()) return {};
  QHash<QByteArray, QString> byObject;  // "<mode> <object> <stage>\t<path>"
  QByteArray ids;
  for (const QByteArray& entry : index.out.split('\0')) {
    const qsizetype tab = entry.indexOf('\t');
    const QList<QByteArray> f = entry.left(tab).split(' ');
    if (tab < 0 || f.size() < 3 || f[0] == "160000") continue;  // a submodule's commit: no blob
    byObject.insert(f[1], QString::fromUtf8(entry.mid(tab + 1)));
    ids += f[1] + '\n';
  }
  if (ids.isEmpty()) return {};
  git::RunOptions batch = o;
  batch.input = ids;
  const git::Result sizes = git::run(c, {"cat-file", "--batch-check=%(objectname) %(objectsize)"}, batch);
  if (!sizes.ok()) return {};
  QList<File> out;
  for (const QByteArray& line : sizes.out.split('\n')) {
    const QList<QByteArray> f = line.split(' ');
    if (f.size() != 2) continue;
    const qint64 size = f[1].toLongLong();
    if (std::uint64_t(size) >= opad::docsize::kWarnLimit) out.push_back({byObject.value(f[0]), size, 0});
  }
  addSavings(top, out);
  return out;
}

QList<File> worktree(const git::Context& c, const QString& top, const QStringList& paths, const git::RunOptions& o) {
  QList<File> out;
  auto consider = [&](const QString& rel, qint64 size) {
    if (std::uint64_t(size) >= opad::docsize::kWarnLimit) out.push_back({rel, size, 0});
  };
  for (const QString& rel : paths) {
    const QFileInfo info(top + '/' + rel);
    if (info.isFile()) consider(rel, info.size());
    else if (info.isDir())  // an untracked folder as git status lists it: what is in it goes in too
      for (QDirIterator it(info.absoluteFilePath(), QDir::Files | QDir::Hidden, QDirIterator::Subdirectories); it.hasNext();) {
        it.next();
        if (it.fileInfo().size() >= qint64(opad::docsize::kWarnLimit)) consider(QDir(top).relativeFilePath(it.filePath()), it.fileInfo().size());
      }
  }
  if (out.isEmpty()) return out;
  QStringList big;
  for (const File& f : out) big << f.path;
  const git::Result attrs = git::run(c, QStringList{"--literal-pathspecs", "check-attr", "-z", "filter", "--"} + big, o);
  if (attrs.ok()) {  // "<path>\0filter\0<value>\0" per path: LFS keeps the file out of the history
    const QList<QByteArray> parts = attrs.out.split('\0');
    for (int i = 0; i + 2 < parts.size(); i += 3)
      if (parts[i + 2] == "lfs") {
        const QString path = QString::fromUtf8(parts[i]);
        out.erase(std::remove_if(out.begin(), out.end(), [&](const File& f) { return f.path == path; }), out.end());
      }
  }
  addSavings(top, out);
  return out;
}

qint64 opadSavings(const QString& file) {
  try {
    const opad::Document d = opad::Document::load_index(std::filesystem::path(file.toStdU16String()));
    const opad::docsize::Report r = opad::docsize::analyze(d);
    return qint64(opad::docsize::plan_bytes(r, opad::docsize::plan(r, {})));
  } catch (const std::exception&) {
    return 0;
  }
}

QString sentence(const File& f) {
  QString s = f.over() ? tr("%1 is %2: GitHub refuses files over 100 MB, so a commit holding it cannot be pushed there.")
                       : tr("%1 is %2, close to the 100 MB GitHub accepts per file.");
  s = s.arg(f.path, mb(f.bytes));
  if (f.saves > 0)
    s += ' ' + tr("Reduce file size takes out %1 nothing uses (%2 left).").arg(mb(f.saves), mb(f.bytes - f.saves));
  else if (f.over() && !isOpad(f.path))
    s += ' ' + tr("Keep it in Git LFS or out of the repository.");
  return s;
}

opad::json toJson(const File& f) {
  opad::json j = {{"path", f.path.toStdString()}, {"bytes", f.bytes}, {"size", mb(f.bytes).toStdString()}, {"over_limit", f.over()}};
  if (f.saves > 0) {
    j["optimize_saves"] = f.saves;
    j["text"] = (f.path + QStringLiteral(" is ") + mb(f.bytes) + QStringLiteral("; optimizing it removes ") + mb(f.saves) +
                 QStringLiteral(" of body entries nothing uses (the size tool lists them; the user's File > File size panel or opad-cli optimize on the closed file cleans them up).")).toStdString();
  } else {
    j["text"] = (f.path + QStringLiteral(" is ") + mb(f.bytes) + (f.over() ? QStringLiteral(": over the 100 MB GitHub accepts per file; Git LFS or leaving it out of the repository.")
                                                                           : QStringLiteral(": close to the 100 MB GitHub accepts per file."))).toStdString();
  }
  return j;
}

}  // namespace commitsize
