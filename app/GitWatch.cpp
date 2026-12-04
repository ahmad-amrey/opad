#include "GitWatch.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <fcntl.h>
#include <io.h>
#endif

#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPointer>
#include <QProcess>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTextDocumentFragment>
#include <QToolButton>
#include <QVBoxLayout>
#include <cstdio>
#include <memory>
#include <stdexcept>

#include "Banner.hpp"
#include "Icons.hpp"
#include "GitAgent.hpp"
#include "Jobs.hpp"
#include "OwnFolder.hpp"
#include "Theme.hpp"

namespace {
class Chip : public QWidget {
 public:
  explicit Chip(QWidget* parent) : QWidget(parent) {
    setObjectName("gitChip");
    setCursor(Qt::PointingHandCursor);
  }
  std::function<void()> clicked;
 protected:
  void mouseReleaseEvent(QMouseEvent* e) override {
    if (e->button() == Qt::LeftButton && rect().contains(e->position().toPoint()) && clicked) clicked();
  }
};

QString stateName(git::Repo::State s) {
  switch (s) {
    case git::Repo::State::None: return "reading";
    case git::Repo::State::GitMissing: return "missing";
    case git::Repo::State::NotRepo: return "none";
    case git::Repo::State::Untrusted: return "untrusted";
    case git::Repo::State::Failed: return "failed";
    case git::Repo::State::Ready: return "ready";
  }
  return {};
}
}  // namespace

GitWatch::GitWatch(JobRunner* jobs, QWidget* window, QWidget* viewport) : QObject(window), m_jobs(jobs), m_window(window), m_viewport(viewport) {
  auto* chip = new Chip(window);
  chip->clicked = [this] {
    QMenu* m = menu(m_chip);
    m->setAttribute(Qt::WA_DeleteOnClose);
    m->popup(m_chip->mapToGlobal(QPoint(0, -m->sizeHint().height())));
  };
  m_chip = chip;
  auto* row = new QHBoxLayout(chip);
  row->setContentsMargins(4, 0, 6, 0);
  row->setSpacing(4);
  m_icon = new QLabel(chip);
  m_text = new QLabel(chip);
  m_text->setTextFormat(Qt::RichText);
  row->addWidget(m_icon);
  row->addWidget(m_text);
  chip->hide();
  m_debounce.setSingleShot(true);
  connect(&m_debounce, &QTimer::timeout, this, [this] { refresh(std::exchange(m_probe, false)); });
  connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, [this](const QString& path) {
    schedule(path.endsWith("/config") || path.endsWith("/.gitattributes"));
  });
  connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this] { schedule(false); });
  // A terminal, another tool or the user's own git may have changed what the watched files do not show (a new parent
  // repository, the global config): look again when OPAD comes back to the front.
  connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState s) {
    if (s != Qt::ApplicationActive) return;
    const bool again = !m_activated.isValid() || m_activated.hasExpired(10000);  // a probe at most every 10 s of switching
    if (again) m_activated.start();
    schedule(again, 0);
  });
  connect(theme::notifier(), &theme::Notifier::changed, this, &GitWatch::render);
}

git::Context GitWatch::context() const {
  using S = git::Repo::State;
  git::Context c;
  c.program = m_program;
  c.dir = m_repo.state == S::Ready ? m_repo.top : QFileInfo(m_file).absolutePath();
  // Sign-in through the credential helper when there is one (it has windows of its own), else a dialog of OPAD's.
  if (m_repo.state != S::None && m_repo.state != S::GitMissing && m_repo.helper.isEmpty()) c.askpass = QCoreApplication::applicationFilePath();
  c.sshBatch = m_repo.sshCommand.isEmpty();
  return c;
}

void GitWatch::setFile(const QString& file) {
  if (file == m_file) {  // saved, reloaded: the document's state in git may have moved
    schedule(false, 0);
    return;
  }
  m_file = file;
  ++m_generation;
  m_repo = {};
  m_probe = false;
  m_debounce.stop();
  if (file.isEmpty()) {
    watch();
    render();
    emit changed();
    return;
  }
  render();
  refresh(true);
}

void GitWatch::schedule(bool probe, int ms) {
  if (m_file.isEmpty()) return;
  m_probe = m_probe || probe;
  if (!m_debounce.isActive() || ms < m_debounce.remainingTime()) m_debounce.start(ms);  // at most one read per 250 ms
}

void GitWatch::refresh(bool probe) {
  if (m_file.isEmpty()) return;
  if (m_running || m_busy) {  // one read at a time; none while a job of ours changes the repository
    m_again = true;
    m_probe = m_probe || probe;
    return;
  }
  using S = git::Repo::State;
  // A changed config or .gitattributes is not in the status: look at the repository again.
  if (m_repo.state != S::Ready || QFileInfo(m_repo.commonDir + "/config").lastModified() != m_configStamp ||
      QFileInfo(m_repo.top + "/.gitattributes").lastModified() != m_attributesStamp)
    probe = true;
  if (probe) m_program = git::findProgram();
  m_running = true;
  ++m_runs;
  git::Context c;
  c.program = m_program;
  c.dir = QFileInfo(m_file).absolutePath();
  auto out = std::make_shared<git::Repo>(m_repo);
  auto clock = std::make_shared<QElapsedTimer>();
  clock->start();
  const QString file = m_file;
  const unsigned generation = m_generation;
  m_jobs->quiet(tr("Reading git status"), [out, c, file, probe](Progress) {
    if (probe) *out = git::probe(c, file);
    else git::readStatus(c, *out);
  }, [self = QPointer<GitWatch>(this), out, generation, probe, clock](bool ok, const QString& error) {
    if (!self) return;
    self->m_running = false;
    if (generation == self->m_generation) {
      if (!ok) {
        out->state = S::Failed;
        out->error = error;
      }
      // A git command of someone else's half done (an init, a checkout) can fail a read: look once more before saying so.
      if (out->state == S::Failed && self->m_repo.state != S::Failed && !self->m_retried) {
        self->m_retried = true;
        self->schedule(true, 1000);
        if (std::exchange(self->m_again, false)) self->refresh(std::exchange(self->m_probe, false));
        return;
      }
      self->m_retried = out->state == S::Failed;
      self->m_repo = *out;
      const git::Repo& r = self->m_repo;
      if (r.state == S::Ready) {
        self->m_configStamp = QFileInfo(r.commonDir + "/config").lastModified();
        self->m_attributesStamp = QFileInfo(r.top + "/.gitattributes").lastModified();
      }
      if (trace::enabled())
        trace::log(QStringLiteral("git: %1 %2 %3 in %4 ms").arg(probe ? "probe" : "status", stateName(r.state), r.status.branch).arg(clock->elapsed()));
      self->watch();
      self->render();
      emit self->changed();
      if (r.driverStale() && !self->m_repaired.contains(r.top)) {  // OPAD moved or was updated somewhere else: point git at this one
        self->m_repaired.insert(r.top);
        const git::Context here = self->context();
        const git::Install install = git::Install::here();  // on the UI thread: it caches the program's path
        ++self->m_busy;
        self->m_jobs->quiet(tr("Repairing the OPAD merge driver"), [here, install](Progress) { git::configureDriver(here, install); },
                            [self](bool ok, const QString& error) {
                              if (!self) return;
                              --self->m_busy;
                              self->status(ok ? tr("The OPAD merge driver of this clone points at this OPAD again.") : tr("Could not repair the OPAD merge driver: %1").arg(error));
                              self->refresh(true);
                            });
      }
    }
    if (std::exchange(self->m_again, false)) self->refresh(std::exchange(self->m_probe, false));
  });
}

void GitWatch::watch() {
  QStringList want;
  auto add = [&want](const QString& path) {
    if (!path.isEmpty() && QFileInfo::exists(path) && !want.contains(path)) want << path;
  };
  if (!m_file.isEmpty()) add(QFileInfo(m_file).absolutePath());  // saves; a `git init` here
  const git::Repo& r = m_repo;
  if (r.state == git::Repo::State::Ready) {
    // Git replaces its files by renaming a .lock over them, which the folder watches see; the file watches add the
    // content changes some systems report only on the file.
    for (const QString& p : {r.gitDir, r.gitDir + "/HEAD", r.gitDir + "/index", r.commonDir, r.commonDir + "/config", r.commonDir + "/refs/heads",
                             r.top + "/.gitattributes"})
      add(p);
    if (!r.status.branch.startsWith('(')) add(QFileInfo(r.commonDir + "/refs/heads/" + r.status.branch).absolutePath());
    if (!r.status.upstream.isEmpty()) add(QFileInfo(r.commonDir + "/refs/remotes/" + r.status.upstream).absolutePath());
  }
  QStringList have = m_watcher.files() + m_watcher.directories();
  std::sort(want.begin(), want.end());
  std::sort(have.begin(), have.end());
  if (want == have) return;
  if (!have.isEmpty()) m_watcher.removePaths(have);
  if (!want.isEmpty()) m_watcher.addPaths(want);
}

void GitWatch::render() {
  m_chip->setVisible(!m_file.isEmpty());
  updateBanner();
  if (m_file.isEmpty()) return;
  using S = git::Repo::State;
  using D = git::Repo::Doc;
  using Y = git::Repo::Sync;
  const Tokens& t = theme::current();
  m_icon->setPixmap(icons::pixmap("git", t.fg2, 14, m_chip->devicePixelRatioF()));
  auto span = [](const QColor& c, const QString& s) { return QStringLiteral("<span style='color:%1'>%2</span>").arg(c.name(), s.toHtmlEscaped()); };
  const git::Repo& r = m_repo;
  QString text, doc;
  QStringList tip;
  switch (r.state) {
    case S::None: text = span(t.fg3, QStringLiteral("…")); break;
    case S::GitMissing:
      text = span(t.fg3, tr("git not found"));
      tip << tr("OPAD keeps versions with git and did not find it. Install Git (git-scm.com) and choose Refresh, or show OPAD a git program with Locate git…");
      if (!r.error.isEmpty()) tip << r.error;
      break;
    case S::NotRepo:
      text = span(t.fg3, tr("not in git"));
      tip << tr("This document is not in a git repository: Set up repository… makes one in its folder.");
      break;
    case S::Untrusted:
      text = span(t.amber, tr("git: folder not trusted"));
      tip << r.error;
      break;
    case S::Failed:
      text = span(t.red, tr("git error"));
      tip << r.error;
      break;
    case S::Ready: {
      const git::Status& s = r.status;
      const QString branch = s.branch == "(detached)" ? tr("detached at %1").arg(s.oid.left(7)) : s.branch;
      QStringList parts{branch.toHtmlEscaped()};
      switch (r.doc()) {
        case D::Untracked: parts << span(t.amber, tr("untracked")); doc = "untracked"; break;
        case D::Added:
        case D::Modified: parts << span(t.amber, tr("uncommitted")); doc = "uncommitted"; break;
        case D::Conflict: parts << span(t.red, tr("conflict")); doc = "conflict"; break;
        case D::Ignored: parts << span(t.fg3, tr("ignored")); doc = "ignored"; break;
        default: doc = "clean"; break;
      }
      if (const int conflicts = s.count('u'); conflicts && r.doc() != D::Conflict) parts << span(t.red, tr("conflicts: %1").arg(conflicts));
      if (r.merging) parts << span(t.amber, tr("merging"));
      else if (r.rebasing) parts << span(t.amber, tr("rebasing"));
      switch (r.sync()) {
        case Y::Ahead: parts << tr("↑%1").arg(s.ahead); break;
        case Y::Behind: parts << tr("↓%1").arg(s.behind); break;
        case Y::Diverged: parts << tr("↑%1 ↓%2").arg(s.ahead).arg(s.behind); break;
        case Y::Gone: parts << span(t.fg3, tr("upstream gone")); break;
        default: break;
      }
      if (r.needsDriver()) parts << span(t.amber, tr("set up merging"));
      text = parts.join(QStringLiteral(" · "));
      tip << tr("Repository: %1").arg(QDir::toNativeSeparators(r.top));
      if (s.oid == "(initial)") tip << tr("Branch %1, no commits yet").arg(branch);
      else if (s.upstream.isEmpty()) tip << tr("Branch %1, not pushed anywhere yet").arg(branch);
      else if (!s.tracking) tip << tr("Branch %1; its upstream %2 is gone").arg(branch, s.upstream);
      else tip << tr("Branch %1 follows %2: %3 ahead, %4 behind").arg(branch, s.upstream).arg(s.ahead).arg(s.behind);
      const int others = int(s.entries.size()) - (doc == "clean" || doc == "ignored" ? 0 : 1);
      if (others > 0) tip << tr("Other changes in the repository: %1").arg(others);
      if (r.needsDriver()) tip << tr("This clone has no OPAD merge driver: merging .opad files would write conflict markers into them.");
      tip << (r.userName.trimmed().isEmpty() || r.userEmail.trimmed().isEmpty()
                  ? tr("No author yet: git needs a name and an email address before the first commit.")
                  : tr("Author: %1 <%2>").arg(r.userName, r.userEmail));
      tip << (r.lfsVersion.isEmpty() ? tr("git %1; Git LFS is not installed").arg(r.version) : tr("git %1, Git LFS %2").arg(r.version, r.lfsVersion));
      break;
    }
  }
  if (r.state != S::None) tip << tr("Click for git actions.");
  m_text->setText(text);
  m_chip->setToolTip(tip.join('\n'));
  m_chip->setProperty("state", r.state == S::Ready ? QStringLiteral("ready") : stateName(r.state));
  m_chip->setProperty("doc", doc);
  m_chip->setProperty("text", QTextDocumentFragment::fromHtml(text).toPlainText());
}

QMenu* GitWatch::menu(QWidget* parent) {
  using S = git::Repo::State;
  auto* m = new QMenu(parent);
  m->setObjectName("gitMenu");
  auto add = [this, m](const char* id, const QString& text, std::function<void()> fn) {
    QAction* a = m->addAction(text);
    a->setObjectName(QString::fromLatin1(id));
    connect(a, &QAction::triggered, this, fn);
  };
  if (m_extend) m_extend(m);
  using D = git::Repo::Doc;
  if (m_repo.doc() == D::Clean || m_repo.doc() == D::Modified || m_repo.doc() == D::Conflict)
    add("git.compare", tr("Compare with the last commit…"), [this] { emit compareRequested(); });
  if (m_repo.state == S::NotRepo) add("git.setup", tr("Set up repository…"), [this] { setUp(); });
  if (m_repo.state == S::Ready) add("git.setup", tr("Set up OPAD in this repository…"), [this] { setUp(); });
  if (m_repo.needsDriver() || m_repo.driverStale()) add("git.driver", tr("Set up OPAD merging for this clone"), [this] { setUpDriver(); });
  if (m_repo.state == S::Ready)
    add("git.identity", m_repo.userName.trimmed().isEmpty() ? tr("Your name for commits…") : tr("Author: %1…").arg(m_repo.userName), [this] { editIdentity(); });
  if (m_repo.state == S::Untrusted) add("git.trust", tr("Trust this folder…"), [this] { trustFolder(); });
  if (!m->isEmpty()) m->addSeparator();
  add("git.clone", tr("Clone repository…"), [this] { cloneRepository(); });
  add("git.locate", tr("Locate git…"), [this] { locateGit(); });
  add("git.refresh", tr("Refresh"), [this] {
    git::forgetTools();
    refresh(true);
  });
  return m;
}

void GitWatch::status(const QString& text) {
  if (auto* w = qobject_cast<QMainWindow*>(m_window)) w->statusBar()->showMessage(text, 8000);
  if (trace::enabled()) trace::log("git: " + text);
}

void GitWatch::failed(const QString& title, const QString& text) {
  m_lastFailure = title + ": " + text;
  if (trace::enabled()) trace::log("git: " + m_lastFailure);
  auto* box = new QMessageBox(QMessageBox::Warning, title, text, QMessageBox::Ok, m_window);
  box->setAttribute(Qt::WA_DeleteOnClose);
  box->open();
}

Job* GitWatch::command(const QString& title, const QStringList& args, std::function<void(const git::Result&)> done, git::RunOptions o) {
  auto result = std::make_shared<git::Result>();
  const git::Context c = context();
#ifdef _WIN32
  if (!c.askpass.isEmpty()) AllowSetForegroundWindow(ASFW_ANY);  // the sign-in dialog, another process, comes to the front
#endif
  ++m_busy;
  return m_jobs->async(title, [result, c, args, o](Progress p) mutable {
    o.cancelled = [p] { return p.cancelled(); };
    o.progress = [p](const QString& phase, int percent) { p.setPhase(phase, percent); };
    *result = git::run(c, args, o);
  }, [self = QPointer<GitWatch>(this), result, done](bool ok, const QString& error) {
    if (!self) return;
    --self->m_busy;
    git::Result r;
    if (ok) r = *result;  // after a Cancel the worker may still be writing it (it ends git within 50 ms)
    else {
      r.started = true;
      r.cancelled = error == "cancelled";
      r.err = error.toUtf8();
    }
    if (done) done(r);
    self->refresh(true);
  });
}

Job* GitWatch::job(const QString& title, std::function<void(const git::Context&, const git::RunOptions&)> work, std::function<void(bool, const QString&)> done) {
  const git::Context c = context();
#ifdef _WIN32
  if (!c.askpass.isEmpty()) AllowSetForegroundWindow(ASFW_ANY);
#endif
  ++m_busy;
  return m_jobs->async(title, [c, work = std::move(work)](Progress p) {
    git::RunOptions o;
    o.cancelled = [p] { return p.cancelled(); };
    o.progress = [p](const QString& phase, int percent) { p.setPhase(phase, percent); };
    work(c, o);
  }, [self = QPointer<GitWatch>(this), done = std::move(done)](bool ok, const QString& error) {
    if (!self) return;
    --self->m_busy;
    if (done) done(ok, error);
    self->refresh(true);
  });
}

void GitWatch::setUp() {
  using S = git::Repo::State;
  if (m_file.isEmpty() || (m_repo.state != S::NotRepo && m_repo.state != S::Ready)) return;
  if (m_repo.state == S::NotRepo && m_mover) {  // a new repository takes the whole folder: the document's own, or ask
    const ownfolder::Plan plan = ownfolder::plan(m_file);
    if (plan.needed) return askOwnFolder(m_file, plan.others, plan.file);
  }
  setUpDialog();
}

// "Create the repository in its own folder?": a repository in a shared folder would see every other file in it (and a later
// git add . would take them in). Move: the document goes into a new folder beside it (the mover saves it there, so linked files'
// paths follow it; the other files stay as they are), then the Set up repository dialog for that folder. Use this folder:
// the dialog for the folder as it is. Cancel: nothing.
void GitWatch::askOwnFolder(const QString& file, const QStringList& others, const QString& target) {
  const QFileInfo doc(file);
  // Names kept left to right inside a right-to-left sentence (Arabic). LRE .. PDF,
  // as property values are.
  auto ltr = [](const QString& text) { return QChar(0x202A) + text + QChar(0x202C); };
  auto* box = new QMessageBox(QMessageBox::Question, tr("Set up version control"), tr("Create the repository in its own folder?"), QMessageBox::NoButton, m_window);
  box->setObjectName("gitOwnFolder");
  box->setAttribute(Qt::WA_DeleteOnClose);
  QStringList named;
  for (const QString& name : others.mid(0, 3)) named << name;
  const QString list = others.size() > 3 ? tr("%1 and %n more", nullptr, int(others.size() - 3)).arg(named.join(QStringLiteral(", "))) : named.join(QStringLiteral(", "));
  QString text = tr("%1 shares its folder with other files (%2), and a repository takes in the whole folder. OPAD can move %1 into a new "
                    "folder “%3” next to it and start version control there; the other files stay where they are.")
                     .arg(ltr(doc.fileName()), ltr(list), ltr(QFileInfo(QFileInfo(target).absolutePath()).fileName()));
  if (m_unsaved && m_unsaved()) text += QStringLiteral("\n\n") + tr("Its unsaved changes are saved with it.");
  box->setInformativeText(text);
  QPushButton* move = box->addButton(tr("Move into its own folder (recommended)"), QMessageBox::AcceptRole);
  move->setObjectName("gitOwnFolderMove");
  QPushButton* here = box->addButton(tr("Use this folder"), QMessageBox::ActionRole);
  here->setObjectName("gitOwnFolderHere");
  QPushButton* cancel = box->addButton(QMessageBox::Cancel);
  cancel->setObjectName("gitOwnFolderCancel");
  box->setDefaultButton(move);
  box->setEscapeButton(cancel);
  // Its linked files would be left outside the new folder (a clone would miss them, and they get the trust question): copied
  // in (Pack: assets/ beside it, relinked by relative paths; copies, so other documents using them keep working).
  QPointer<QCheckBox> copy;
  if (const int linked = m_linked ? m_linked() : 0; linked > 0) {
    copy = new QCheckBox(tr("Also copy its %n linked file(s) into the new folder (recommended for version control)", nullptr, linked), box);
    copy->setObjectName("gitOwnFolderCopy");
    copy->setChecked(true);
    box->setCheckBox(copy);
  }
  connect(box, &QMessageBox::buttonClicked, this, [this, box, move, here, file, target, copy](QAbstractButton* clicked) {
    if (clicked == here) return setUpDialog();
    if (clicked != move || QFileInfo(m_file) != QFileInfo(file)) return;  // Cancel, or another document by now
    ++m_busy;
    m_mover(target, copy && copy->isChecked(), [self = QPointer<GitWatch>(this), target](bool ok, const QString& error) {
      if (!self) return;
      --self->m_busy;
      if (!ok) return self->failed(tr("Could not move the document"), error);
      self->status(tr("Moved to %1").arg(QDir::toNativeSeparators(target)));
      // The document's path changed (setFile from the window's pathChanged): the dialog asks about the new folder once its
      // state is read, which says it is not a repository yet.
      if (QFileInfo(self->m_file) != QFileInfo(target)) self->setFile(target);
      self->setUpDialog();
    });
  });
  box->open();
}

void GitWatch::setUpDialog() {
  using S = git::Repo::State;
  if (m_file.isEmpty()) return;
  const bool fresh = m_repo.state != S::Ready;
  auto* d = new QDialog(m_window);
  d->setObjectName("gitSetup");
  d->setAttribute(Qt::WA_DeleteOnClose);
  d->setWindowTitle(tr("Set up version control"));
  auto* col = new QVBoxLayout(d);
  auto folder = std::make_shared<QString>(fresh ? QFileInfo(m_file).absolutePath() : m_repo.top);
  auto* where = new QLabel(d);
  where->setObjectName("gitSetupWhere");
  where->setWordWrap(true);
  const QString branch = QSettings().value("git/initialBranch", QStringLiteral("main")).toString().trimmed();  // Preferences > Version control
  auto describe = [where, folder, fresh, branch] {
    where->setText(!fresh ? tr("The git repository in %1.").arg(QDir::toNativeSeparators(*folder))
                   : branch == "main" || branch.isEmpty() ? tr("A new git repository in %1, branch main.").arg(QDir::toNativeSeparators(*folder))
                                                          : tr("A new git repository in %1, branch %2.").arg(QDir::toNativeSeparators(*folder), branch));
  };
  describe();
  auto reread = std::make_shared<std::function<void()>>();  // the folder's .gitignore read again (set below)
  auto* top = new QHBoxLayout;
  top->addWidget(where, 1);
  if (fresh) {
    auto* change = new QPushButton(tr("Change…"), d);
    change->setObjectName("gitSetupFolder");
    top->addWidget(change);
    connect(change, &QPushButton::clicked, d, [this, d, folder, describe, reread] {
      const QString f = QFileDialog::getExistingDirectory(d, tr("Repository folder"), *folder);
      if (f.isEmpty()) return;
      if (QDir(f).relativeFilePath(m_file).startsWith("..")) {
        failed(tr("Set up version control"), tr("The document must be inside the repository's folder."));
        return;
      }
      *folder = f;
      describe();
      if (*reread) (*reread)();
    });
  }
  col->addLayout(top);
  auto box = [d, col](const char* id, const QString& text, bool enabled) {
    auto* c = new QCheckBox(text, d);
    c->setObjectName(QString::fromLatin1(id));
    c->setChecked(enabled);
    c->setEnabled(enabled);
    col->addWidget(c);
    return c;
  };
  const bool lfs = !m_repo.lfsVersion.isEmpty();
  QCheckBox* attributes = box("attributes", tr("Merge and diff .opad files with OPAD (.gitattributes)"), true);
  QCheckBox* assets = box("lfs", lfs ? tr("Keep big files under assets/ in Git LFS") : tr("Keep big files under assets/ in Git LFS (Git LFS is not installed)"), lfs);
  // .gitignore: offered checked, its rule groups collapsed under Customise. An existing file is never replaced: OPAD's block
  // goes into it (git::ignoreText), and the summary says what that adds or takes away.
  auto existing = std::make_shared<QString>();
  auto* ignoreRow = new QHBoxLayout;
  auto* ignore = new QCheckBox(d);
  ignore->setObjectName("ignore");
  ignore->setChecked(true);
  ignoreRow->addWidget(ignore, 1);
  auto* customise = new QToolButton(d);
  customise->setObjectName("gitIgnoreCustomise");
  customise->setText(tr("Customise"));
  customise->setCheckable(true);
  customise->setAutoRaise(true);
  customise->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  customise->setArrowType(Qt::RightArrow);
  ignoreRow->addWidget(customise);
  col->addLayout(ignoreRow);
  auto* summary = new QLabel(d);
  summary->setObjectName("gitIgnoreSummary");
  summary->setProperty("role", "secondary");
  summary->setWordWrap(true);
  summary->setContentsMargins(24, 0, 0, 0);
  col->addWidget(summary);
  auto* details = new QWidget(d);
  details->setObjectName("gitIgnoreGroups");
  auto* list = new QVBoxLayout(details);
  list->setContentsMargins(24, 0, 0, 0);
  std::vector<std::pair<QString, QCheckBox*>> groups;
  for (const git::IgnoreGroup& g : git::ignoreGroups()) {
    static const char* const labels = "Git";  // the groups' labels: git::ignoreGroups (QT_TRANSLATE_NOOP)
    auto* c = new QCheckBox(QCoreApplication::translate(labels, g.label), details);
    c->setObjectName("ignore." + g.id);
    auto* patterns = new QLabel(g.patterns.join("   "), details);
    patterns->setObjectName("secondary");
    patterns->setWordWrap(true);
    patterns->setTextInteractionFlags(Qt::TextSelectableByMouse);
    patterns->setContentsMargins(24, 0, 0, 4);
    list->addWidget(c);
    list->addWidget(patterns);
    groups.emplace_back(g.id, c);
  }
  auto* previewLabel = new QLabel(tr("What changes in .gitignore:"), details);
  list->addWidget(previewLabel);
  auto* preview = new QPlainTextEdit(details);
  preview->setObjectName("gitIgnorePreview");
  preview->setReadOnly(true);
  preview->setLineWrapMode(QPlainTextEdit::NoWrap);
  preview->setMaximumHeight(120);
  list->addWidget(preview);
  auto* assetsNote = new QLabel(tr("Files the document links (a STEP, an image, a drawing) stay tracked whatever their type: OPAD keeps a line for each in "
                                   ".gitignore as they are added, moved or packed."),
                                details);
  assetsNote->setObjectName("secondary");
  assetsNote->setWordWrap(true);
  list->addWidget(assetsNote);
  details->setVisible(false);
  col->addWidget(details);
  auto chosen = [groups] {
    QStringList out;
    for (const auto& [id, c] : groups)
      if (c->isChecked()) out << id;
    return out;
  };
  auto updateIgnore = [ignore, summary, preview, details, existing, chosen] {
    const QStringList picked = chosen();
    const git::IgnoreChange change = git::ignoreChange(*existing, picked);
    QStringList lines;
    for (const QString& l : change.added) lines << "+ " + l;
    for (const QString& l : change.removed) lines << QStringLiteral("− ") + l;
    preview->setPlainText(lines.isEmpty() ? tr("(nothing: it has these lines already)") : lines.join('\n'));
    details->setEnabled(ignore->isChecked());
    if (!ignore->isChecked()) summary->setText(tr("No .gitignore lines: exports and temporary saves show as new files to commit."));
    else if (existing->isEmpty()) summary->setText(picked.isEmpty() ? tr("No groups chosen: no .gitignore is written.")
                                                                    : tr("Exports (STEP, STL, PDF…), temporary saves and system clutter stay out of the history; "
                                                                         "files the document links stay tracked."));
    else if (change.added.isEmpty() && change.removed.isEmpty()) summary->setText(tr("The folder's .gitignore has OPAD's lines already: it stays as it is."));
    else if (change.removed.isEmpty()) summary->setText(tr("Adds %n line(s) to the folder's .gitignore in a marked OPAD block; its own lines stay as they are.", nullptr, int(change.added.size())));
    else summary->setText(tr("Changes OPAD's block in the folder's .gitignore (%1 added, %2 taken away); its own lines stay as they are.")
                              .arg(change.added.size()).arg(change.removed.size()));
  };
  // The folder's .gitignore as it is (small; the folder may change with Change…): the label, the groups' ticks (those of
  // OPAD's block in it, else the defaults), the summary.
  auto readIgnore = [this, ignore, existing, groups, folder, fresh, updateIgnore] {
    QFile f(QDir(fresh ? *folder : m_repo.top).filePath(".gitignore"));
    *existing = f.size() < (4 << 20) && f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
    ignore->setText(existing->isEmpty() ? tr("Add a .gitignore (recommended)") : tr("Add OPAD's lines to the folder's .gitignore (recommended)"));
    bool found = false;
    const QStringList had = git::ignoreGroupsIn(*existing, &found);
    for (const auto& [id, c] : groups) {
      const QSignalBlocker quiet(c);
      c->setChecked(found ? had.contains(id) : git::defaultIgnoreGroups().contains(id));
    }
    updateIgnore();
  };
  readIgnore();
  *reread = readIgnore;
  connect(ignore, &QCheckBox::toggled, d, updateIgnore);
  for (const auto& [id, c] : groups) connect(c, &QCheckBox::toggled, d, updateIgnore);
  connect(customise, &QToolButton::toggled, d, [d, details, customise](bool open) {
    details->setVisible(open);
    customise->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
    d->adjustSize();
  });
  QCheckBox* driver = box("driver", tr("Use this OPAD as the merge and diff driver (this clone's settings)"), true);
  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, d);
  auto* run = new QPushButton(tr("Set up"), d);
  run->setObjectName("primary");  // before the box lays it out: that polishes it
  run->setProperty("action", "gitSetupRun");
  run->setDefault(true);
  buttons->addButton(run, QDialogButtonBox::AcceptRole);
  connect(buttons, &QDialogButtonBox::rejected, d, &QDialog::reject);
  connect(run, &QPushButton::clicked, d, [this, d, folder, attributes, assets, ignore, chosen, driver, branch] {
    git::SetupOptions o;
    if (git::validBranchName(branch)) o.branch = branch;
    o.attributes = attributes->isChecked();
    o.lfs = assets->isChecked();
    o.ignore = ignore->isChecked();
    o.ignoreGroups = chosen();
    o.driver = driver->isChecked();
    const QString chosen = *folder;
    d->accept();
    runSetUp(chosen, o);
  });
  col->addWidget(buttons);
  d->open();
}

void GitWatch::runSetUp(const QString& folder, const git::SetupOptions& o) {
  auto done = std::make_shared<QStringList>();
  const git::Context c = context();
  const git::Install in = git::Install::here();
  const QString document = m_file;  // its README block and picture are written now, committed with its first commit
  ++m_busy;
  m_jobs->async(tr("Setting up the repository"), [done, c, folder, in, o, document](Progress p) {
    git::RunOptions ro;
    ro.cancelled = [p] { return p.cancelled(); };
    ro.progress = [p](const QString& phase, int percent) { p.setPhase(phase, percent); };
    *done = git::setUp(c, folder, in, o, ro);
    if (document.isEmpty() || !QFileInfo(document).isFile()) return;
    git::Context here = c;
    here.dir = folder;
    const git::Result top = git::run(here, {"rev-parse", "--show-toplevel"});
    const QString root = top.ok() ? QString::fromUtf8(top.out).trimmed() : folder;
    const QString rel = QDir(root).relativeFilePath(QFileInfo(document).absoluteFilePath());
    if (rel.startsWith(QLatin1String(".."))) return;
    p.setPhase(tr("Writing README.md"), -1);
    QStringList notes;
    if (!gitagent::refreshReadme(here, root, {rel}, false, &notes, ro.cancelled).isEmpty()) *done << tr("README.md: the document's name, a preview picture and what it holds.");
    for (const QString& n : notes) *done << tr("README.md: %1").arg(n);
  }, [self = QPointer<GitWatch>(this), done, folder](bool ok, const QString& error) {
    if (!self) return;
    --self->m_busy;
    if (trace::enabled()) trace::log("git: set up: " + done->join(" | "));
    if (ok) self->status(tr("Version control is set up in %1").arg(QDir::toNativeSeparators(folder)));
    else self->failed(tr("Could not set up version control"), error);
    self->refresh(true);
    if (ok) self->ensureIdentity();  // before the first commit
  });
}

void GitWatch::keepTracked(const QStringList& files) {
  using S = git::Repo::State;
  if (m_file.isEmpty() || m_repo.state != S::Ready || m_repo.top.isEmpty() || m_repo.rel.isEmpty()) return;
  if (m_trackJob) {  // the one running reads the files it was given: this set after it
    m_trackNext = files;
    m_trackAgain = true;
    return;
  }
  QStringList sorted = files;
  sorted.sort();
  const QString top = m_repo.top, doc = m_repo.rel;
  auto stamp = [top] {
    const QFileInfo f(QDir(top).filePath(".gitignore"));
    return f.exists() ? f.lastModified().toString(Qt::ISODateWithMs) + '/' + QString::number(f.size()) : QString();
  };
  const QString key = top + '\n' + doc + '\n' + sorted.join('\n');
  if (key == m_trackedKey && stamp() == m_trackedStamp) return;  // nothing new: no job (a refresh comes after every save)
  m_trackedKey = key;
  m_trackJob = true;
  ++m_trackRuns;
  auto wrote = std::make_shared<bool>(false);
  m_jobs->quiet(tr("Keeping linked files tracked"), [top, doc, sorted, wrote](Progress) { *wrote = git::updateTracked(top, doc, sorted); },
                [self = QPointer<GitWatch>(this), stamp, wrote](bool ok, const QString& error) {
                  if (!self) return;
                  self->m_trackJob = false;
                  self->m_trackedStamp = stamp();
                  if (!ok) self->m_trackedKey.clear();  // tried again at the next refresh
                  if (trace::enabled()) trace::log(QStringLiteral("git: linked files kept tracked: %1").arg(ok ? (*wrote ? "written" : "unchanged") : error));
                  if (*wrote) self->schedule(false, 0);  // the status without the files now tracked as new
                  if (std::exchange(self->m_trackAgain, false)) self->keepTracked(self->m_trackNext);
                });
}

void GitWatch::setUpDriver() {
  const git::Context c = context();
  const bool lfs = !m_repo.lfsVersion.isEmpty() && !m_repo.lfsHooks;
  const QString top = m_repo.top;
  const git::Install install = git::Install::here();
  ++m_busy;
  m_driverJob = true;
  m_jobs->async(tr("Setting up the OPAD merge driver"), [c, lfs, top, install](Progress) {
    git::configureDriver(c, install);
    QFile attributes(top + "/.gitattributes");
    if (lfs && attributes.open(QIODevice::ReadOnly) && attributes.readAll().contains("filter=lfs")) git::check(c, {"lfs", "install", "--local"});
  }, [self = QPointer<GitWatch>(this)](bool ok, const QString& error) {
    if (!self) return;
    --self->m_busy;
    self->m_driverJob = false;
    if (ok) self->status(tr("This clone merges and diffs .opad files with this OPAD."));
    else self->failed(tr("Could not set up the OPAD merge driver"), error);
    self->refresh(true);
  });
}

// The driver config never travels with a clone: without it git merges .opad files as text and writes conflict markers
// into them, which OPAD refuses to open. Said once per repository and session (Later), and on the chip all along.
void GitWatch::updateBanner() {
  if (!m_viewport) return;
  const bool want = !m_file.isEmpty() && m_repo.needsDriver() && !m_later.contains(m_repo.top) && !m_driverJob;
  if (!want) {
    if (m_banner && m_banner->state() == "driver") m_banner->dismiss();
    return;
  }
  if (m_banner && m_banner->state() == "driver") return;
  if (!m_banner) {
    m_banner = new Banner(m_viewport);
    connect(m_banner, &Banner::closed, this, [this] {
      if (m_repo.state == git::Repo::State::Ready) m_later.insert(m_repo.top);
    });
  }
  m_banner->present("driver", Banner::Tone::Warning, tr("Set up OPAD merging for this clone"),
                    tr("Its .gitattributes merge .opad files with OPAD, but this clone's settings name no OPAD merge driver (they never travel "
                       "with a clone): a merge would write conflict markers into the documents."),
                    tr("Repository: %1").arg(QDir::toNativeSeparators(m_repo.top)));
  m_banner->addButton("gitDriver", tr("Set up merging"), [this] {
    m_banner->dismiss();
    setUpDriver();
  }, true);
}

void GitWatch::cloneRepository() {
  auto* d = new QDialog(m_window);
  d->setObjectName("gitClone");
  d->setAttribute(Qt::WA_DeleteOnClose);
  d->setWindowTitle(tr("Clone repository"));
  d->setMinimumWidth(560);
  auto* col = new QVBoxLayout(d);
  auto* why = new QLabel(tr("Copies a git repository to this computer and sets the copy up for OPAD: its .opad files merge and diff through "
                            "this OPAD, and files kept in Git LFS come down with it."),
                         d);
  why->setWordWrap(true);
  col->addWidget(why);
  auto* form = new QFormLayout;
  auto* url = new QLineEdit(d);
  url->setObjectName("url");
  url->setPlaceholderText(QStringLiteral("https://github.com/team/project.git"));
  QString start = QSettings().value("git/cloneFolder").toString();
  if (start.isEmpty()) start = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
  auto* parent = new QLineEdit(QDir::toNativeSeparators(start), d);
  parent->setObjectName("parent");
  auto* change = new QPushButton(tr("Change…"), d);
  change->setObjectName("gitCloneFolder");
  auto* row = new QHBoxLayout;
  row->addWidget(parent, 1);
  row->addWidget(change);
  auto* name = new QLineEdit(d);
  name->setObjectName("name");
  form->addRow(tr("Address"), url);
  form->addRow(tr("Into"), row);
  form->addRow(tr("Folder name"), name);
  col->addLayout(form);
  auto* where = new QLabel(d);
  where->setObjectName("where");
  where->setWordWrap(true);
  where->setTextFormat(Qt::PlainText);
  col->addWidget(where);
  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, d);
  auto* run = new QPushButton(tr("Clone"), d);
  run->setObjectName("primary");
  run->setProperty("action", "gitCloneRun");
  run->setDefault(true);
  buttons->addButton(run, QDialogButtonBox::AcceptRole);
  col->addWidget(buttons);
  auto target = [parent, name] { return QDir::cleanPath(QDir::fromNativeSeparators(parent->text().trimmed()) + '/' + name->text().trimmed()); };
  auto validate = [url, parent, name, where, run, target] {
    const QString into = QDir::fromNativeSeparators(parent->text().trimmed()), t = target();
    QString text;
    bool problem = true;
    if (url->text().trimmed().isEmpty()) text = tr("The repository's address: https://…, git@host:… or a folder.");
    else if (into.isEmpty() || !QDir::isAbsolutePath(into)) text = tr("Choose the folder to clone into.");
    else if (name->text().trimmed().isEmpty()) text = tr("Give the copy a folder name.");
    else if (QFileInfo(t).isFile() || (QFileInfo(t).isDir() && !QDir(t).isEmpty())) text = tr("%1 already exists and is not empty.").arg(QDir::toNativeSeparators(t));
    else {
      text = tr("The copy goes to %1.").arg(QDir::toNativeSeparators(t));
      problem = false;
    }
    const Tokens& tk = theme::current();
    where->setText(text);
    where->setStyleSheet(QStringLiteral("color: %1").arg(theme::css(problem && !url->text().trimmed().isEmpty() ? tk.red : tk.fg3)));
    where->setProperty("problem", problem);
    run->setEnabled(!problem);
  };
  auto named = std::make_shared<bool>(false);  // a name typed by hand: the address no longer picks it
  connect(url, &QLineEdit::textChanged, d, [url, name, named, validate] {
    if (!*named) {
      const QSignalBlocker quiet(name);
      name->setText(git::cloneName(url->text()));
    }
    validate();
  });
  connect(name, &QLineEdit::textEdited, d, [name, named] { *named = !name->text().trimmed().isEmpty(); });
  connect(name, &QLineEdit::textChanged, d, validate);
  connect(parent, &QLineEdit::textChanged, d, validate);
  connect(change, &QPushButton::clicked, d, [d, parent] {
    const QString f = QFileDialog::getExistingDirectory(d, tr("Clone into"), QDir::fromNativeSeparators(parent->text().trimmed()));
    if (!f.isEmpty()) parent->setText(QDir::toNativeSeparators(f));
  });
  connect(buttons, &QDialogButtonBox::rejected, d, &QDialog::reject);
  connect(run, &QPushButton::clicked, d, [this, d, url, parent, target] {
    const QString address = url->text().trimmed(), folder = target();
    QSettings().setValue("git/cloneFolder", QDir::fromNativeSeparators(parent->text().trimmed()));
    d->accept();
    runClone(address, folder);
  });
  validate();
  d->open();
  url->setFocus();
}

void GitWatch::runClone(const QString& url, const QString& folder) {
  const QString program = git::findProgram();  // file checks only
  if (program.isEmpty()) {
    failed(tr("Clone repository"), tr("git was not found. Install Git (git-scm.com), or show OPAD a git program with Locate git…"));
    return;
  }
  struct Out {
    QStringList done, documents;
    QString setUpError;
  };
  auto out = std::make_shared<Out>();
  const QString app = QCoreApplication::applicationFilePath();
  const git::Install install = git::Install::here();  // on the UI thread: it caches the program's path
#ifdef _WIN32
  AllowSetForegroundWindow(ASFW_ANY);  // a sign-in dialog, another process, comes to the front
#endif
  m_jobs->async(tr("Cloning %1").arg(QFileInfo(folder).fileName()), [out, url, folder, program, app, install](Progress p) {
    git::RunOptions o = git::RunOptions::network();
    o.cancelled = [p] { return p.cancelled(); };
    o.progress = [p](const QString& phase, int percent) { p.setPhase(phase, percent); };
    static const QRegularExpression userInfo(QStringLiteral("//[^/@\\s]+@"));  // a token in https://user:token@host
    p.setPhase(tr("Connecting to %1").arg(QString(url).replace(userInfo, QStringLiteral("//"))));
    const bool existed = QFileInfo::exists(folder);
    if (existed && !QDir(folder).isEmpty()) throw std::runtime_error(tr("%1 already exists and is not empty.").arg(QDir::toNativeSeparators(folder)).toStdString());
    const git::Context c = git::contextFor(program, QFileInfo(folder).absolutePath(), app);
    const git::Result r = git::clone(c, url, folder, o);
    if (!r.ok()) {
      if (r.cancelled || r.timedOut) {  // git cleans up after itself when it fails, not when it is stopped
        QDir(folder).removeRecursively();
        if (existed) QDir().mkpath(folder);
      }
      throw std::runtime_error(r.error().toStdString());
    }
    try {  // the copy is there either way: a set-up that fails is said, and the banner offers it again
      out->done = git::afterClone(c, folder, install, o);
    } catch (const std::exception& e) {
      out->setUpError = QString::fromUtf8(e.what());
    }
    out->documents = git::documentsIn(folder);
  }, [self = QPointer<GitWatch>(this), out, folder](bool ok, const QString& error) {
    if (!self) return;
    if (!ok) {
      if (error != "cancelled") self->failed(tr("Could not clone the repository"), error);
      return;
    }
    if (trace::enabled()) trace::log("git: clone: " + out->done.join(" | "));
    if (!out->setUpError.isEmpty()) self->failed(tr("Could not set up the clone for OPAD"), out->setUpError);
    const QString where = QDir::toNativeSeparators(folder);
    if (out->documents.size() == 1) {
      self->status(tr("Cloned into %1").arg(where));
      emit self->openRequested(out->documents.front());
    } else if (out->documents.isEmpty()) {
      self->status(tr("Cloned into %1; it holds no OPAD document yet.").arg(where));
    } else {
      self->status(tr("Cloned into %1").arg(where));
      self->chooseDocument(folder, out->documents);
    }
  });
}

void GitWatch::chooseDocument(const QString& folder, const QStringList& documents) {
  auto* d = new QDialog(m_window);
  d->setObjectName("gitCloneOpen");
  d->setAttribute(Qt::WA_DeleteOnClose);
  d->setWindowTitle(tr("Open a document of the clone"));
  d->setMinimumWidth(440);
  auto* col = new QVBoxLayout(d);
  auto* text = new QLabel(tr("%1 holds %2 OPAD documents.").arg(QDir::toNativeSeparators(folder)).arg(documents.size()), d);
  text->setWordWrap(true);
  col->addWidget(text);
  auto* list = new QListWidget(d);
  list->setObjectName("documents");
  for (const QString& f : documents) (new QListWidgetItem(QDir::toNativeSeparators(QDir(folder).relativeFilePath(f)), list))->setData(Qt::UserRole, f);
  list->setCurrentRow(0);
  col->addWidget(list);
  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, d);
  auto* run = new QPushButton(tr("Open"), d);
  run->setObjectName("primary");
  run->setProperty("action", "gitCloneOpenRun");
  run->setDefault(true);
  buttons->addButton(run, QDialogButtonBox::AcceptRole);
  col->addWidget(buttons);
  auto open = [this, d, list] {
    if (QListWidgetItem* item = list->currentItem()) {
      const QString file = item->data(Qt::UserRole).toString();
      d->accept();
      emit openRequested(file);
    }
  };
  connect(list, &QListWidget::itemActivated, d, open);
  connect(run, &QPushButton::clicked, d, open);
  connect(buttons, &QDialogButtonBox::rejected, d, &QDialog::reject);
  d->open();
}

void GitWatch::locateGit() {
#ifdef _WIN32
  const QString filter = tr("git (git.exe)");
#else
  const QString filter = tr("git (git)");
#endif
  const QString start = m_program.isEmpty() ? QCoreApplication::applicationDirPath() : QFileInfo(m_program).absolutePath();
  const QString path = QFileDialog::getOpenFileName(m_window, tr("Locate git"), start, filter);
  if (!path.isEmpty()) useProgram(path);
}

void GitWatch::useProgram(const QString& path) {
  auto version = std::make_shared<QString>(), error = std::make_shared<QString>();
  ++m_busy;
  m_jobs->async(tr("Checking %1").arg(QFileInfo(path).fileName()), [path, version, error](Progress) { *error = git::checkProgram(path, version.get()); },
                [self = QPointer<GitWatch>(this), path, version, error](bool ok, const QString& failure) {
                  if (!self) return;
                  --self->m_busy;
                  if (!ok || !error->isEmpty()) {
                    self->failed(tr("Locate git"), ok ? *error : failure);
                    return;
                  }
                  // Inside OPAD's folder it is kept relative to it, so a portable copy with its own git can move.
                  const QString relative = QDir(QCoreApplication::applicationDirPath()).relativeFilePath(path);
                  QSettings().setValue("git/path", relative.startsWith("..") || QDir::isAbsolutePath(relative) ? QDir::cleanPath(path) : relative);
                  self->status(tr("OPAD uses %1 (git %2).").arg(QDir::toNativeSeparators(path), *version));
                  git::forgetTools();
                  self->refresh(true);
                });
}

void GitWatch::trustFolder() {
  const QString folder = m_repo.unsafe.isEmpty() ? QFileInfo(m_file).absolutePath() : m_repo.unsafe;
  auto* box = new QMessageBox(QMessageBox::Question, tr("Trust this folder?"),
                              tr("Git refuses %1: it belongs to another user account, and a repository's settings and hooks can run commands as you. "
                                 "Trust it only if you know where it came from.")
                                  .arg(QDir::toNativeSeparators(folder)),
                              QMessageBox::Cancel, m_window);
  box->setObjectName("gitTrust");
  box->setAttribute(Qt::WA_DeleteOnClose);
  QPushButton* yes = box->addButton(tr("Trust"), QMessageBox::AcceptRole);
  connect(box, &QMessageBox::buttonClicked, this, [this, yes, folder](QAbstractButton* clicked) {
    if (clicked != yes) return;
    const git::Context c = context();
    ++m_busy;
    m_jobs->async(tr("Trusting %1").arg(QDir::toNativeSeparators(folder)), [c, folder](Progress) { git::trust(c, folder); },
                  [self = QPointer<GitWatch>(this)](bool ok, const QString& error) {
                    if (!self) return;
                    --self->m_busy;
                    if (!ok) self->failed(tr("Trust this folder"), error);
                    self->refresh(true);
                  });
  });
  box->open();
}

void GitWatch::ensureIdentity(std::function<void()> then) {
  if (!m_repo.userName.trimmed().isEmpty() && !m_repo.userEmail.trimmed().isEmpty()) {
    if (then) then();
    return;
  }
  editIdentity(std::move(then));
}

void GitWatch::editIdentity(std::function<void()> then) {
  auto* d = new QDialog(m_window);
  d->setObjectName("gitIdentity");
  d->setAttribute(Qt::WA_DeleteOnClose);
  d->setWindowTitle(tr("Author of your commits"));
  d->setMinimumWidth(440);
  auto* col = new QVBoxLayout(d);
  auto* why = new QLabel(tr("Git writes a name and an email address into every commit. They go into git's settings, not into the document, "
                            "and everyone who can read the repository sees them."),
                         d);
  why->setWordWrap(true);
  col->addWidget(why);
  auto* form = new QFormLayout;
  auto* name = new QLineEdit(m_repo.userName, d);
  name->setObjectName("name");
  name->setPlaceholderText(tr("Your name"));
  auto* email = new QLineEdit(m_repo.userEmail, d);
  email->setObjectName("email");
  email->setPlaceholderText(QStringLiteral("name@example.com"));
  form->addRow(tr("Name"), name);
  form->addRow(tr("Email"), email);
  col->addLayout(form);
  auto* everywhere = new QCheckBox(tr("For every repository on this computer"), d);
  everywhere->setObjectName("global");
  everywhere->setChecked(true);
  everywhere->setEnabled(m_repo.state == git::Repo::State::Ready);  // outside a repository there is only the global one
  col->addWidget(everywhere);
  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, d);
  auto* save = new QPushButton(tr("Save"), d);
  save->setObjectName("primary");
  save->setProperty("action", "gitIdentitySave");
  save->setDefault(true);
  buttons->addButton(save, QDialogButtonBox::AcceptRole);
  col->addWidget(buttons);
  auto valid = [name, email, save] { save->setEnabled(!name->text().trimmed().isEmpty() && email->text().contains('@')); };
  valid();
  connect(name, &QLineEdit::textChanged, d, valid);
  connect(email, &QLineEdit::textChanged, d, valid);
  connect(buttons, &QDialogButtonBox::rejected, d, &QDialog::reject);
  connect(save, &QPushButton::clicked, d, [this, d, name, email, everywhere, then] {
    const QString who = name->text().trimmed(), address = email->text().trimmed();
    const bool global = everywhere->isChecked();
    d->accept();
    const git::Context c = context();
    ++m_busy;
    m_jobs->async(tr("Saving the git author"), [c, who, address, global](Progress) { git::setIdentity(c, who, address, global); },
                  [self = QPointer<GitWatch>(this), who, address, then](bool ok, const QString& error) {
                    if (!self) return;
                    --self->m_busy;
                    if (ok) self->status(tr("Git writes %1 <%2> into your commits.").arg(who, address));
                    else self->failed(tr("Could not save the git author"), error);
                    self->refresh(true);
                    if (ok && then) then();
                  });
  });
  d->open();
}

bool GitWatch::isAskpass(int argc, char** argv) {
  if (argc >= 2 && std::string_view(argv[1]) == "--askpass") return true;
  return argc == 2 && qEnvironmentVariableIsSet("OPAD_ASKPASS") && !QFileInfo::exists(QString::fromLocal8Bit(argv[1]));
}

int GitWatch::askpassDialog(int argc, char** argv) {
  QString prompt = argc >= 2 ? QString::fromLocal8Bit(argv[argc - 1]) : QString();
#ifdef _WIN32
  int n = 0;  // the prompt as UTF-16: the narrow argv is in the ANSI code page
  if (LPWSTR* wide = CommandLineToArgvW(GetCommandLineW(), &n)) {
    if (n >= 2) prompt = QString::fromWCharArray(wide[n - 1]);
    LocalFree(wide);
  }
  _setmode(_fileno(stdout), _O_BINARY);
#endif
  if (prompt == "--askpass") prompt.clear();
  theme::apply(QSettings().value("ui/dark", true).toBool());
  static const QRegularExpression user(QStringLiteral("^Username for '(.+)': *$")), password(QStringLiteral("^Password for '(.+)': *$")),
      passphrase(QStringLiteral("^Enter passphrase for key '(.+)': *$"));
  QString text = prompt.trimmed();
  bool secret = text.contains("password", Qt::CaseInsensitive) || text.contains("passphrase", Qt::CaseInsensitive) ||
                text.contains("token", Qt::CaseInsensitive) || text.contains("PIN");
  if (const auto m = user.match(prompt); m.hasMatch()) text = tr("User name for %1").arg(m.captured(1));
  else if (const auto m = password.match(prompt); m.hasMatch()) text = tr("Password for %1").arg(m.captured(1));
  else if (const auto m = passphrase.match(prompt); m.hasMatch()) text = tr("Passphrase of the SSH key %1").arg(m.captured(1));
  if (text.endsWith(':')) text.chop(1);
  QDialog d;
  d.setObjectName("gitAskpass");
  d.setWindowTitle(tr("Git sign-in"));
  d.setWindowFlag(Qt::WindowStaysOnTopHint);
  auto* col = new QVBoxLayout(&d);
  auto* label = new QLabel(text, &d);
  label->setWordWrap(true);
  label->setTextFormat(Qt::PlainText);
  col->addWidget(label);
  auto* answer = new QLineEdit(&d);
  answer->setObjectName("answer");
  answer->setMinimumWidth(380);
  if (secret) answer->setEchoMode(QLineEdit::Password);
  col->addWidget(answer);
  auto* note = new QLabel(tr("git asks for this to reach the remote. OPAD hands it to git and keeps nothing; a credential helper such as Git "
                             "Credential Manager can remember it."),
                          &d);
  note->setObjectName("tertiary");
  note->setWordWrap(true);
  col->addWidget(note);
  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &d);
  auto* ok = new QPushButton(tr("Continue"), &d);
  ok->setObjectName("primary");
  ok->setDefault(true);
  buttons->addButton(ok, QDialogButtonBox::AcceptRole);
  col->addWidget(buttons);
  QObject::connect(buttons, &QDialogButtonBox::accepted, &d, &QDialog::accept);
  QObject::connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
  if (qEnvironmentVariableIsSet("OPAD_BENCH_ASKPASS")) {  // tests: answer by itself, in an offscreen window
    QTimer::singleShot(300, &d, [&d, answer, secret] {
      answer->setText(qEnvironmentVariable("OPAD_BENCH_ASKPASS"));
      if (const QString shot = qEnvironmentVariable("OPAD_BENCH_ASKPASS_SHOT"); !shot.isEmpty()) d.grab().save(shot);
      trace::log(secret ? QStringLiteral("askpass: password field") : QStringLiteral("askpass: text field"));
      d.accept();
    });
  }
  d.show();
  d.raise();
  d.activateWindow();
  if (d.exec() != QDialog::Accepted) return 1;
  const QByteArray out = answer->text().toUtf8() + '\n';
  std::fwrite(out.constData(), 1, size_t(out.size()), stdout);
  std::fflush(stdout);
  return 0;
}

// OPAD_BENCH_GIT=<prefix>, on a saved document in a folder of its own outside any repository (gui_benches gives git an
// empty global config): set up from the chip's dialog, then git run from outside as a terminal would (commit, edit,
// push to a bare remote, commit again, switch branch, break and drop the driver config) and the chip following each
// change by itself, with no read while nothing changes.
bool GitWatch::bench() {
  const QString prefix = qEnvironmentVariable("OPAD_BENCH_GIT");
  if (prefix.isEmpty()) return false;
  static bool started = false;  // the clone's document it opens loads and asks again: one bench
  if (std::exchange(started, true)) return true;
  QString cli = qEnvironmentVariable("OPAD_BENCH_CLI");
  if (cli.isEmpty()) cli = git::Install::here().cli;
  struct State {
    size_t step = 0;
    int wait = 0, ticks = 0, runs = 0, exit = 0;
    bool running = false;
    QString file, dir, error, git, clone, current;  // current: the outside command running
    QByteArray out;
    std::vector<QStringList> pending;
    std::shared_ptr<git::Result> result;
    std::function<void()> next;
    QElapsedTimer clock, since;
  };
  auto st = std::make_shared<State>();
  st->file = m_file;
  st->dir = QFileInfo(m_file).absolutePath();
  using S = git::Repo::State;
  using D = git::Repo::Doc;
  using Y = git::Repo::Sync;
  const git::Install here = git::Install::here();
  auto require = [](bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
  };
  auto pass = [](const QString& what) { trace::log("bench: git: " + what + " PASS"); };
  auto settled = [this] { return !m_running && !m_busy && !m_debounce.isActive() && m_repo.state != S::None; };
  auto text = [this] { return m_chip->property("text").toString(); };
  auto shot = [prefix](QWidget* w, const QString& suffix) { w->grab().save(prefix + suffix); };
  auto gitArgs = [this](const QStringList& args) {
    return QStringList{m_program, "-c", "user.name=OPAD Bench", "-c", "user.email=bench@example.com", "-c", "commit.gpgsign=false"} + args;
  };
  auto box = [cli, st](int x) {
    return QStringList{cli, "feature", st->file, "--kind", "box", "--inputs",
                       QStringLiteral(R"({"x":"%1 mm","length":"5 mm","width":"5 mm","height":"5 mm"})").arg(x)};
  };
  // Commands one after another, as typed in a terminal; the first failure stops the rest.
  auto external = [this, st](std::vector<QStringList> commands) {
    st->pending = std::move(commands);
    st->running = true;
    st->exit = 0;
    st->out.clear();
    st->next = [this, st] {
      if (st->pending.empty() || st->exit != 0) {
        st->running = false;
        return;
      }
      QStringList c = st->pending.front();
      st->pending.erase(st->pending.begin());
      QStringList shown = c;  // the program's name and its arguments, without the -c settings gitArgs puts first
      while (shown.size() > 2 && shown[1] == "-c") shown.remove(1, 2);
      st->current = QFileInfo(shown.front()).completeBaseName() + ' ' + shown.mid(1).join(' ');
      st->since.start();
      auto* p = new QProcess(this);
      p->setWorkingDirectory(st->dir);
      const bool mayFail = c.front().startsWith('?');
      if (mayFail) c.front().remove(0, 1);
      connect(p, &QProcess::finished, this, [st, p, c, mayFail](int code) {
        if (trace::enabled()) trace::log(QStringLiteral("git: outside, %1: %2 in %3 ms").arg(st->current).arg(code).arg(st->since.elapsed()));
        st->exit = mayFail ? 0 : code;
        st->out += p->readAllStandardOutput();
        if (st->exit) st->error = c.join(' ') + ": " + QString::fromUtf8(p->readAllStandardError());
        p->deleteLater();
        st->next();
      });
      connect(p, &QProcess::errorOccurred, this, [st, p, c](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        st->exit = -1;
        st->error = c.join(' ') + ": " + p->errorString();
        p->deleteLater();
        st->next();
      });
      const QString program = c.front();
      p->start(program, c.mid(1));
    };
    st->next();
  };
  auto commandResult = [this, st](const QString& title, const QStringList& args, git::RunOptions o = {}) {
    st->result.reset();
    st->clock.start();
    return command(title, args, [st](const git::Result& r) { st->result = std::make_shared<git::Result>(r); }, o);
  };
  auto finished = [st] {
    if (st->running) return false;
    if (st->exit != 0) throw std::runtime_error(st->error.toStdString());
    return true;
  };
  const std::vector<std::function<bool()>> steps = {
      [=, this] {  // UI-136: no git where OPAD looks
        if (!settled()) return false;
        st->git = git::findProgram();
        require(!st->git.isEmpty(), "git on this machine");
        qputenv("OPAD_GIT", QFile::encodeName(st->dir + "/no-git.exe"));
        refresh(true);
        return true;
      },
      [=, this] {
        if (!settled() || m_repo.state != S::GitMissing) return false;
        require(m_chip->property("state") == "missing" && text() == tr("git not found"), "the chip: git not found");
        std::unique_ptr<QMenu> m(menu(m_window));
        require(m->findChild<QAction*>("git.locate") && !m->findChild<QAction*>("git.setup"), "git not found: Locate git…, nothing to set up");
        shot(m_chip, ".chip-missing.png");
        pass("git not found");
        qunsetenv("OPAD_GIT");
        useProgram(st->dir + "/no-git.exe");  // a wrong pick
        return true;
      },
      [=, this] {
        if (!settled()) return false;
        require(QSettings().value("git/path").toString().isEmpty() && m_lastFailure.contains("no-git.exe"), "a wrong pick refused, with the reason");
        useProgram(st->git);
        return true;
      },
      [=, this] {
        if (!settled() || m_repo.state != S::NotRepo) return false;
        const QString kept = QDir(QCoreApplication::applicationDirPath()).absoluteFilePath(QSettings().value("git/path").toString());
        require(QFileInfo(kept).canonicalFilePath() == QFileInfo(st->git).canonicalFilePath(), "Locate git… keeps the git that runs");
        pass("Locate git… checks the program and keeps it");
        return true;
      },
      [=, this] {
        if (!settled()) return false;
        require(!st->file.isEmpty(), "a saved document");
        require(m_repo.state == S::NotRepo && m_chip->property("state") == "none" && text() == tr("not in git"), "outside git: not in git");
        std::unique_ptr<QMenu> m(menu(m_window));
        QAction* setup = m->findChild<QAction*>("git.setup");
        require(setup && setup->text() == tr("Set up repository…"), "the chip offers to set up a repository");
        pass("not in a repository");
        setup->trigger();
        auto* d = m_window->findChild<QDialog*>("gitSetup");
        require(d && d->isVisible(), "the set-up dialog");
        auto* lfs = d->findChild<QCheckBox*>("lfs");
        require(lfs && lfs->isEnabled() == !m_repo.lfsVersion.isEmpty() && lfs->isChecked() == lfs->isEnabled(), "Git LFS offered when installed");
        // The .gitignore offer: checked, its groups collapsed until Customise, then each group a tick with its patterns and
        // the preview following the ticks.
        auto* ignore = d->findChild<QCheckBox*>("ignore");
        auto* customise = d->findChild<QToolButton*>("gitIgnoreCustomise");
        auto* groups = d->findChild<QWidget*>("gitIgnoreGroups");
        auto* summary = d->findChild<QLabel*>("gitIgnoreSummary");
        auto* preview = d->findChild<QPlainTextEdit*>("gitIgnorePreview");
        require(ignore && ignore->isChecked() && ignore->text() == tr("Add a .gitignore (recommended)"), "Add a .gitignore (recommended), checked");
        require(customise && groups && summary && preview && !groups->isVisible() && summary->isVisible() && !summary->text().isEmpty(),
                "its groups collapsed, a summary shown");
        pass(".gitignore offered: " + summary->text());
        shot(d, ".setup.png");
        const int collapsed = d->height();
        customise->click();
        require(groups->isVisible() && d->height() > collapsed, "Customise opens the groups");
        for (const git::IgnoreGroup& g : git::ignoreGroups()) {
          auto* c = d->findChild<QCheckBox*>("ignore." + g.id);
          require(c && c->isVisible() && c->isChecked() == g.byDefault, "each group a tick, on as by default");
        }
        require(preview->toPlainText().contains("+ *.step") && preview->toPlainText().contains("+ *.opad.tmp") && preview->toPlainText().contains("+ *.png") &&
                    !preview->toPlainText().contains("*.frd"),
                "the preview lists the default groups' lines");
        d->findChild<QCheckBox*>("ignore.simulation")->setChecked(true);
        d->findChild<QCheckBox*>("ignore.images")->setChecked(false);
        require(preview->toPlainText().contains("+ *.frd") && !preview->toPlainText().contains("*.png"), "the preview follows the ticks");
        ignore->setChecked(false);
        require(!groups->isEnabled() && summary->text() != tr("Add a .gitignore (recommended)"), "unticked: the groups off");
        ignore->setChecked(true);
        require(groups->isEnabled(), "ticked again: the groups on");
        pass(".gitignore customised: simulation results on, rendered images off");
        shot(d, ".setup-customised.png");
        for (QPushButton* b : d->findChildren<QPushButton*>())
          if (b->property("action") == "gitSetupRun") b->click();
        return true;
      },
      [=, this] {  // UI-136: no author in git's settings yet: asked right after the set up
        auto* d = m_window->findChild<QDialog*>("gitIdentity");
        if (!d || !d->isVisible()) return false;
        require(m_repo.userName.isEmpty(), "no author before");
        auto* name = d->findChild<QLineEdit*>("name");
        auto* email = d->findChild<QLineEdit*>("email");
        QPushButton* save = nullptr;
        for (QPushButton* b : d->findChildren<QPushButton*>())
          if (b->property("action") == "gitIdentitySave") save = b;
        require(name && email && save && !save->isEnabled(), "the author dialog waits for a name and an address");
        name->setText("OPAD Bench");
        email->setText("bench@example.com");
        require(save->isEnabled(), "a name and an address: Save");
        shot(d, ".identity.png");
        save->click();
        return true;
      },
      [=, this] {
        if (!settled() || m_repo.userName != "OPAD Bench") return false;
        QFile global(qEnvironmentVariable("GIT_CONFIG_GLOBAL"));
        require(m_repo.userEmail == "bench@example.com" && global.open(QIODevice::ReadOnly) && global.readAll().contains("OPAD Bench"),
                "the author in git's global settings");
        pass("author asked after the set up");
        return true;
      },
      [=, this] {
        if (!settled() || m_repo.state != S::Ready) return false;
        QFile attributes(m_repo.top + "/.gitattributes"), ignore(m_repo.top + "/.gitignore");
        require(attributes.open(QIODevice::ReadOnly) && attributes.readAll().contains("*.opad text eol=lf merge=opad diff=opad"), ".gitattributes");
        require(ignore.open(QIODevice::ReadOnly), ".gitignore");
        const QString ignored = QString::fromUtf8(ignore.readAll());
        require(ignored.contains("*.opad.tmp\n") && ignored.contains("*.step\n") && ignored.contains("*.frd\n") && !ignored.contains("*.png") &&
                    git::ignoreGroupsIn(ignored) == QStringList({"models", "drawings", "opad", "system", "simulation"}),
                ".gitignore with the groups as customised");
        // An export beside the document: never in the status, never in the first commit.
        QFile exported(m_repo.top + "/exported.step");
        require(exported.open(QIODevice::WriteOnly) && exported.write("ISO-10303-21;\n") > 0, "an export written");
        exported.close();
        require(m_repo.managed && m_repo.driver == here.mergeDriver() && m_repo.textconv == here.textconv() && m_repo.difftool == here.difftool() && m_repo.wantsDriver,
                "the managed driver config (merge, textconv, difftool)");
        require(m_repo.lfsVersion.isEmpty() || m_repo.lfsHooks, "Git LFS hooks in the clone");
        require(m_repo.status.branch == "main" && m_repo.status.oid == "(initial)", "a fresh repository on main");
        require(m_repo.doc() == D::Untracked && text() == "main · " + tr("untracked"), "the chip: main · untracked");
        shot(m_chip, ".chip-untracked.png");
        pass("set up: a fresh repository on main, the document untracked");
        st->runs = m_runs;
        st->clock.start();
        external({gitArgs({"add", "-A"}), gitArgs({"commit", "-q", "-m", "first"})});
        return true;
      },
      [=, this] {
        if (!finished() || !settled() || m_repo.status.oid == "(initial)" || m_repo.doc() != D::Clean) return false;
        require(m_runs > st->runs && text() == "main", "the commit read by itself");
        require(m_repo.status.entries.empty(), "nothing left to commit: the export is ignored");
        require(git::run(context(), {"ls-files", "--error-unmatch", ".gitignore"}).ok() && !git::run(context(), {"ls-files", "--error-unmatch", "exported.step"}).ok(),
                "the first commit took the .gitignore, not the export");
        pass("the export ignored, the .gitignore committed");
        pass(QStringLiteral("commit from outside seen in %1 ms (%2 reads)").arg(st->clock.elapsed()).arg(m_runs - st->runs));
        st->runs = m_runs;
        st->ticks = 0;
        return true;
      },
      [=, this] {
        if (++st->ticks < 14) return false;  // 2 s
        require(m_runs == st->runs, "nothing reads git while nothing changes");
        pass("idle: git not run");
        // UI-136: no credential helper here, so git asks opad.exe (GIT_ASKPASS), which answers by itself offscreen.
        require(context().askpass == QCoreApplication::applicationFilePath() && context().sshBatch, "sign-in through OPAD, ssh in BatchMode");
        qputenv("QT_QPA_PLATFORM", "offscreen");
        qputenv("OPAD_BENCH_ASKPASS", "s3cret");
        qputenv("OPAD_BENCH_ASKPASS_SHOT", QFile::encodeName(prefix + ".askpass.png"));
        git::RunOptions o;
        o.input = "protocol=https\nhost=example.com\n\n";
        commandResult(QStringLiteral("git credential fill"), {"credential", "fill"}, o);
        return true;
      },
      [=, this] {
        if (!st->result) return false;
        for (const char* k : {"QT_QPA_PLATFORM", "OPAD_BENCH_ASKPASS", "OPAD_BENCH_ASKPASS_SHOT"}) qunsetenv(k);
        require(st->result->ok() && st->result->out.contains("username=s3cret\n") && st->result->out.contains("password=s3cret\n"),
                "git took the answers of the sign-in dialog");
        require(QFileInfo::exists(prefix + ".askpass.png"), "the sign-in dialog drawn");
        pass(QStringLiteral("sign-in through opad.exe --askpass (%1 ms)").arg(st->clock.elapsed()));
        Job* j = commandResult(QStringLiteral("bench nap"), {"-c", "alias.nap=!sleep 5", "nap"});
        QTimer::singleShot(300, j, [j] { j->cancel(); });  // the strip's Cancel
        return true;
      },
      [=, this] {
        if (!st->result) return false;
        require(st->result->cancelled && st->clock.elapsed() < 2000, "Cancel ends git");
        pass(QStringLiteral("Cancel ends git (%1 ms)").arg(st->clock.elapsed()));
        commandResult(QStringLiteral("git ls-remote"), {"ls-remote", "ssh://git@127.0.0.1:1/none.git"});
        return true;
      },
      [=, this] {
        if (!st->result) return false;
        require(!st->result->ok() && !st->result->timedOut && st->result->error() == git::explain("Connection refused"), "ssh fails at once, in a sentence");
        pass(QStringLiteral("ssh in BatchMode: \"%1\" (%2 ms)").arg(st->result->error()).arg(st->clock.elapsed()));
        external({box(40)});
        return true;
      },
      [=, this] {
        if (!finished() || !settled() || m_repo.doc() != D::Modified) return false;
        require(text() == "main · " + tr("uncommitted"), "the chip: main · uncommitted");
        shot(m_chip, ".chip-uncommitted.png");
        pass("edited: uncommitted");
        const QString remote = QDir(st->dir).absoluteFilePath("../git-bench-remote.git");
        external({gitArgs({"init", "-q", "--bare", remote}), gitArgs({"remote", "add", "origin", remote}), gitArgs({"commit", "-q", "-am", "second"}),
                  gitArgs({"push", "-q", "-u", "origin", "main"})});
        return true;
      },
      [=, this] {
        if (!finished() || !settled() || m_repo.sync() != Y::Synced || m_repo.doc() != D::Clean) return false;
        require(m_repo.status.upstream == "origin/main" && text() == "main", "following origin/main");
        pass("pushed: in step with origin/main");
        external({box(60), gitArgs({"commit", "-q", "-am", "third"})});
        return true;
      },
      [=, this] {
        if (!finished() || !settled() || m_repo.sync() != Y::Ahead || m_repo.doc() != D::Clean) return false;
        require(m_repo.status.ahead == 1 && text() == "main · " + tr("↑%1").arg(1), "the chip: main · ↑1");
        shot(m_chip, ".chip-ahead.png");
        pass("ahead of origin/main");
        external({gitArgs({"switch", "-q", "-c", "feature/x"})});
        return true;
      },
      [=, this] {
        if (!finished() || !settled() || m_repo.status.branch != "feature/x") return false;
        require(text() == "feature/x", "the chip names the branch");
        pass("branch switch seen");
        external({gitArgs({"config", "merge.opad.driver", "\"C:/nowhere/opad-cli.exe\" merge-driver %O %A %B %P"})});
        return true;
      },
      [=, this] {
        if (!finished() || !settled() || !m_repaired.contains(m_repo.top) || m_repo.driver != here.mergeDriver()) return false;
        pass("managed driver config repaired");
        external({gitArgs({"config", "--unset", "merge.opad.driver"}), gitArgs({"config", "--unset", "diff.opad.textconv"}),
                  gitArgs({"config", "--unset", "opad.managed"})});
        return true;
      },
      [=, this] {  // as in a fresh clone: the attributes want the driver, the config has none; the banner offers it
        if (!finished() || !settled() || !m_repo.needsDriver()) return false;
        require(text() == "feature/x · " + tr("set up merging"), "the chip: set up merging");
        require(m_banner && m_banner->state() == "driver" && !m_banner->isHidden(), "the Set up merging banner");
        QPushButton* b = m_banner->button("gitDriver");
        require(b, "the banner's Set up merging button");
        shot(m_banner, ".banner-driver.png");
        // Below the file-on-disk banner when both show (made first, it stays on top), back up when that one goes.
        Banner* disk = nullptr;
        for (Banner* other : m_viewport->findChildren<Banner*>(QString(), Qt::FindDirectChildrenOnly))
          if (other != m_banner) disk = other;
        require(disk && disk->state().isEmpty(), "the file-on-disk banner, idle");
        const int top = m_banner->y();
        disk->present("bench", Banner::Tone::Info, QStringLiteral("Disk"), QString());
        require(disk->y() == top && m_banner->y() > disk->geometry().bottom(), "two banners stacked");
        disk->dismiss();
        require(m_banner->y() == top, "back up when the other goes");
        b->click();
        require(m_banner->state().isEmpty(), "the banner goes at once");
        return true;
      },
      [=, this] {
        if (!settled() || m_repo.needsDriver() || !m_repo.managed) return false;
        require(m_repo.driver == here.mergeDriver() && text() == "feature/x" && m_banner->state().isEmpty(), "merging set up from the banner");
        pass("a clone without the driver: the banner sets it up");
        external({gitArgs({"config", "--unset", "merge.opad.driver"}), gitArgs({"config", "--unset", "diff.opad.textconv"}),
                  gitArgs({"config", "--unset", "opad.managed"})});
        return true;
      },
      [=, this] {
        if (!finished() || !settled() || !m_repo.needsDriver() || m_banner->state() != "driver") return false;
        auto* later = m_banner->findChild<QToolButton*>("bannerClose");
        require(later, "the banner's Later");
        later->click();
        require(m_banner->state().isEmpty() && m_later.contains(m_repo.top), "Later closes it for this repository");
        st->runs = m_runs;
        refresh(true);
        return true;
      },
      [=, this] {
        if (!settled() || m_runs == st->runs) return false;
        require(m_repo.needsDriver() && m_banner->state().isEmpty(), "after Later: no banner, the chip still says it");
        require(text() == "feature/x · " + tr("set up merging"), "the chip: set up merging");
        std::unique_ptr<QMenu> m(menu(m_window));
        QAction* driver = m->findChild<QAction*>("git.driver");
        require(driver, "the chip offers to set up merging");
        shot(m_chip, ".chip-driver.png");
        driver->trigger();
        return true;
      },
      [=, this] {
        if (!settled() || m_repo.needsDriver() || !m_repo.managed) return false;
        require(m_repo.driver == here.mergeDriver() && m_repo.textconv == here.textconv() && text() == "feature/x", "the driver set up again");
        pass("Later keeps the banner away; set up from the chip");
        auto write = [st](const char* text) {
          QFile notes(st->dir + "/notes.txt");
          return notes.open(QIODevice::WriteOnly) && notes.write(text) > 0;
        };
        require(write("feature\n"), "notes.txt");
        external({gitArgs({"add", "notes.txt"}), gitArgs({"commit", "-q", "-m", "notes on feature/x"}), gitArgs({"switch", "-q", "main"})});
        return true;
      },
      [=, this] {
        if (!finished() || !settled() || m_repo.status.branch != "main") return false;
        QFile notes(st->dir + "/notes.txt");
        require(notes.open(QIODevice::WriteOnly) && notes.write("main\n") > 0, "notes.txt");
        notes.close();
        QStringList merge = gitArgs({"merge", "-q", "--no-edit", "feature/x"});
        merge.front().prepend('?');  // stops on the conflict
        external({gitArgs({"add", "notes.txt"}), gitArgs({"commit", "-q", "-m", "notes on main"}), merge});
        return true;
      },
      [=, this] {
        if (!finished() || !settled() || !m_repo.merging || !m_repo.status.count('u')) return false;
        require(m_repo.doc() == D::Clean && text().startsWith("main · " + tr("conflicts: %1").arg(1) + " · " + tr("merging")), "the chip: conflicts, merging");
        shot(m_chip, ".chip-conflicts.png");
        pass("a merge stopped on a conflict");
        external({gitArgs({"merge", "--abort"})});
        return true;
      },
      [=, this] {
        if (!finished() || !settled() || m_repo.merging) return false;
        require(text().startsWith("main") && !m_repo.status.count('u'), "merge aborted: no conflicts");
        pass("merge aborted");
        return true;
      },
      [=, this] {  // UI-61 Clone: the remote into a folder of its own, set up for OPAD, its document opened
        if (!settled()) return false;
        std::unique_ptr<QMenu> m(menu(m_window));
        QAction* clone = m->findChild<QAction*>("git.clone");
        require(clone, "the chip offers Clone repository…");
        clone->trigger();
        auto* d = m_window->findChild<QDialog*>("gitClone");
        require(d && d->isVisible(), "the clone dialog");
        auto* url = d->findChild<QLineEdit*>("url");
        auto* parent = d->findChild<QLineEdit*>("parent");
        auto* name = d->findChild<QLineEdit*>("name");
        auto* where = d->findChild<QLabel*>("where");
        QPushButton* run = nullptr;
        for (QPushButton* b : d->findChildren<QPushButton*>())
          if (b->property("action") == "gitCloneRun") run = b;
        require(url && parent && name && where && run && !run->isEnabled(), "no address yet: nothing to clone");
        const QString remote = QDir::cleanPath(st->dir + "/../git-bench-remote.git"), root = QDir::cleanPath(st->dir + "/..");
        url->setText(QDir::toNativeSeparators(remote));
        require(name->text() == "git-bench-remote", "the folder name from the address");
        parent->setText(QDir::toNativeSeparators(root));
        name->setText(QFileInfo(st->dir).fileName());  // the document's own folder
        require(!run->isEnabled() && where->property("problem").toBool(), "a folder that is not empty refused");
        name->setText("git-bench-clone");
        require(run->isEnabled() && !where->property("problem").toBool(), "a new folder: Clone");
        shot(d, ".clone.png");
        st->clone = root + "/git-bench-clone";
        run->click();
        return true;
      },
      [=, this] {
        const QString folder = QFileInfo(st->clone).canonicalFilePath();
        if (!settled() || folder.isEmpty() || QFileInfo(m_file).canonicalPath() != folder || m_repo.state != S::Ready) return false;
        require(QSettings().value("git/cloneFolder").toString() == QFileInfo(st->clone).absolutePath(), "the folder kept for the next clone");
        require(m_repo.managed && m_repo.driver == here.mergeDriver() && m_repo.textconv == here.textconv() && m_repo.difftool == here.difftool() && !m_repo.needsDriver(),
                "the clone's driver config");
        require(m_repo.lfsVersion.isEmpty() || m_repo.lfsHooks, "Git LFS hooks in the clone");
        require(m_repo.status.branch == "main" && m_repo.status.upstream == "origin/main" && m_repo.sync() == Y::Synced && m_repo.doc() == D::Clean,
                "the clone: main, in step with origin/main, clean");
        require(m_banner->state().isEmpty() && text() == "main", "no Set up merging banner for it");
        pass("cloned, set up for OPAD and its document opened");
        chooseDocument(st->dir, {st->file, st->clone + "/model.opad"});  // a clone with several documents asks which
        return true;
      },
      [=, this] {
        auto* d = m_window->findChild<QDialog*>("gitCloneOpen");
        require(d && d->isVisible(), "the document chooser");
        auto* list = d->findChild<QListWidget*>("documents");
        require(list && list->count() == 2 && list->currentRow() == 0 && list->item(0)->text() == "model.opad", "the clone's documents, the first chosen");
        shot(d, ".clone-open.png");
        d->reject();
        pass("a clone with several documents: a chooser");
        return true;
      },
  };
  auto* timer = new QTimer(this);
  timer->setInterval(150);
  connect(timer, &QTimer::timeout, this, [this, st, steps, timer] {
    try {
      if (st->step >= steps.size()) {
        timer->stop();
        QCoreApplication::exit(0);
        return;
      }
      if (steps[st->step]()) {
        ++st->step;
        st->wait = 0;
      } else if (++st->wait > 400) {  // 60 s: say what it waited on
        QString why = QStringLiteral("timed out in step %1 (the chip: %2, %3 reads").arg(st->step).arg(m_chip->property("text").toString()).arg(m_runs);
        if (st->running) why += QStringLiteral("; still running: %1, for %2 ms").arg(st->current).arg(st->since.elapsed());
        throw std::runtime_error((why + ")").toStdString());
      }
    } catch (const std::exception& e) {
      timer->stop();
      trace::log(QStringLiteral("bench: git: FAIL %1").arg(QString::fromUtf8(e.what())));
      QCoreApplication::exit(2);
    }
  });
  timer->start();
  return true;
}
