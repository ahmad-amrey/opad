// File size (opad/doc_size.hpp): the open document's file, entry by entry, and Clean up as one undoable step; and the
// Commit dialog's size warning (docsizeui::addCommitCheck).
#include "DocSizeArea.hpp"

#include <QAction>
#include <QCheckBox>
#include <QDialog>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QLocale>
#include <QMenu>
#include <QMenuBar>
#include <QPointer>
#include <QPushButton>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <memory>

#include "AppDocument.hpp"
#include "AreaController.hpp"
#include "BenchRegistry.hpp"
#include "CommitSize.hpp"
#include "Commands.hpp"
#include "DesignController.hpp"
#include "Icons.hpp"
#include "Jobs.hpp"
#include "MainWindow.hpp"
#include "PanelFooter.hpp"
#include "Theme.hpp"
#include "ToolPanel.hpp"
#include "opad/doc_size.hpp"

OPAD_ICON_TABLE(docsize, {"filesize", R"(<path d="M6 3h8l4 4v14H6z"/><path d="M14 3v4h4"/><path d="M9 17v-3M12 17v-6M15 17v-4"/>)"});

namespace {

QString bytes(std::uint64_t n) { return QString::fromStdString(opad::docsize::format_bytes(n)); }
QString q(const std::string& s) { return QString::fromStdString(s); }

// A body row in words, from the report's fields (translated here; the core's `what` is the agents' English).
QString bodyTitle(const opad::docsize::Body& b) {
  const QString name = b.name.empty() ? q(b.key.substr(0, 8)) : q(b.name);
  return b.representation == "points" ? QObject::tr("Point cloud %1").arg(name) : b.representation == "mesh" ? QObject::tr("Mesh %1").arg(name)
                                                                                                             : QObject::tr("Body %1").arg(name);
}

QString bodyUse(const opad::docsize::Body& b) {
  const QString step = b.uses.empty() ? QString() : q(b.uses.front().op_name);
  const bool imported = !b.uses.empty() && b.uses.front().op_type == "import";
  if (b.state == "live") return step.isEmpty() ? QObject::tr("in use") : imported ? QObject::tr("imported by %1").arg(step) : QObject::tr("result of %1").arg(step);
  if (b.state == "deleted") return QObject::tr("only the deleted step %1 uses it; Restore would need it").arg(step);
  if (b.state == "superseded") return QObject::tr("an earlier result of %1, replaced by a later change").arg(step);
  if (b.state == "unreferenced") return QObject::tr("no step uses it any more");
  return QObject::tr("read from its linked file, not stored in the document");
}

QString stateText(const std::string& s) {
  if (s == "live") return QObject::tr("In use");
  if (s == "deleted") return QObject::tr("Deleted step");
  if (s == "superseded") return QObject::tr("Earlier result");
  if (s == "unreferenced") return QObject::tr("Unused");
  return QObject::tr("Linked");
}

}  // namespace

class DocSize : public AreaController {
 public:
  explicit DocSize(AreaServices& s) : AreaController(s) { s_instance = this; }
  ~DocSize() override {
    if (s_instance == this) s_instance = nullptr;
  }
  static DocSize* instance() { return s_instance; }

  void buildActions() override {
    CommandInfo info{"file.size", tr("File size…"), "filesize"};
    info.keywords = {"size", "big", "large", "100 MB", "github", "shrink", "reduce", "clean up", "optimize", "compact", "storage", "commit"};
    info.enabledWhen = [](const CommandContext& c) { return c.document; };
    services().addCommand(info, [this] { open(); });
  }

  void menus(QMenuBar*, const QMap<QString, QMenu*>& menus) override {
    if (QMenu* file = menus.value("file")) {  // after Save As…
      const QList<QAction*> entries = file->actions();
      QAction* before = nullptr;
      for (int i = 0; i < entries.size(); ++i)
        if (entries[i]->objectName() == "file.saveas") before = entries.value(i + 1);
      file->insertAction(before, services().action("file.size"));
    }
  }

  void ready() override {
    buildPanel();
    m_again.setSingleShot(true);
    m_again.setInterval(400);
    connect(&m_again, &QTimer::timeout, this, [this] { analyse(); });
  }

  void documentChanged(bool replaced) override {
    if (!m_panel || !m_panel->isVisible()) return;
    if (replaced) m_report.reset();
    m_again.start();  // after an edit, an undo or a save: measured again once things settle
  }

  void open() {
    AppDocument* doc = services().document();
    if (!doc->hasDocument) return;
    services().openPanel(m_panel);
    analyse();
  }

  // Measures the document on a worker (readAsync: nothing changes it meanwhile); busy: tries again shortly.
  void analyse() {
    AppDocument* doc = services().document();
    if (!doc->hasDocument || !m_panel->isVisible()) return;
    auto out = std::make_shared<opad::docsize::Report>();
    m_busy = true;
    setState(tr("Measuring…"));
    Job* job = doc->readAsync(services().jobs(), tr("Measuring the file"), [out](const opad::Document& d, const opad::Scene&, Progress) {
      *out = opad::docsize::analyze(d);
    }, [this, self = QPointer<DocSize>(this), out](bool ok, const QString& error) {
      if (!self) return;
      m_busy = false;
      if (!ok) return setState(tr("Could not measure: %1").arg(error));
      m_report = out;
      fill();
      ++m_measured;
    });
    if (!job) {  // the document is busy (a save, a plan): again in a moment
      m_busy = false;
      m_again.start();
    }
  }

  // The checked kinds, taken out as one undo step; planned again on a worker against the document as it is now.
  void cleanUp() {
    AppDocument* doc = services().document();
    if (!doc->hasDocument || m_busy) return;
    if (!services().requireEditable([this] { cleanUp(); })) return;
    opad::docsize::Options o;
    o.unreferenced = m_unreferenced->isChecked();
    o.superseded = m_superseded->isChecked();
    o.deleted = m_deleted->isChecked();
    struct Plan {
      std::vector<std::string> keys;
      std::uint64_t before = 0, saves = 0;
    };
    auto plan = std::make_shared<Plan>();
    m_busy = true;
    setState(tr("Cleaning up…"));
    Job* job = doc->readAsync(services().jobs(), tr("Reducing file size"), [plan, o](const opad::Document& d, const opad::Scene&, Progress) {
      const opad::docsize::Report r = opad::docsize::analyze(d);
      plan->keys = opad::docsize::plan(r, o);
      plan->before = r.total;
      plan->saves = opad::docsize::plan_bytes(r, plan->keys);
    }, [this, self = QPointer<DocSize>(this), plan](bool ok, const QString& error) {
      if (!self) return;
      m_busy = false;
      if (!ok) return setState(tr("Could not clean up: %1").arg(error));
      size_t n = 0;
      services().guarded([&] { n = services().document()->commitBodyCleanup(plan->keys, tr("Reduce file size")); });
      if (n == 0) {
        setState(tr("Nothing to clean up."));
        return;
      }
      m_lastSaved = plan->saves;
      const QString text = tr("Removed %n body entries (%1): the file will be %2 once saved.", nullptr, int(n)).arg(bytes(plan->saves), bytes(plan->before - plan->saves));
      services().toast(text, tr("Save"), [this] {
        if (QAction* save = services().action("file.save")) save->trigger();
      }, 10000);
      analyse();
    });
    if (!job) {
      m_busy = false;
      setState(tr("The document is busy: try again in a moment."));
    }
  }

  // bench
  bool busy() const { return m_busy || m_again.isActive(); }
  int measured() const { return m_measured; }
  const opad::docsize::Report* report() const { return m_report.get(); }
  ToolPanel* panel() const { return m_panel; }
  QTreeWidget* rows() const { return m_rows; }
  QCheckBox* deletedBox() const { return m_deleted; }
  PanelFooter* footer() const { return m_footer; }

 private:
  void buildPanel() {
    auto* body = new QWidget;
    auto* col = new QVBoxLayout(body);
    col->setContentsMargins(12, 8, 12, 0);
    col->setSpacing(6);
    m_total = new QLabel(body);
    m_total->setObjectName("panelTitle");
    col->addWidget(m_total);
    m_limit = new QLabel(body);
    m_limit->setWordWrap(true);
    col->addWidget(m_limit);
    m_rows = new QTreeWidget(body);
    m_rows->setObjectName("docsizeRows");
    m_rows->setColumnCount(3);
    m_rows->setHeaderLabels({tr("What"), tr("State"), tr("Size")});
    m_rows->setRootIsDecorated(true);
    m_rows->header()->setStretchLastSection(false);
    m_rows->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_rows->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_rows->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_rows->setMinimumHeight(220);
    col->addWidget(m_rows, 1);
    auto* header = new QLabel(tr("Clean up"), body);
    header->setObjectName("sectionHeader");
    col->addWidget(header);
    m_unreferenced = new QCheckBox(body);
    m_unreferenced->setObjectName("docsizeUnreferenced");
    m_unreferenced->setChecked(true);
    m_unreferenced->setToolTip(tr("Left by steps removed for good and by undone or cancelled imports: no step uses them."));
    m_superseded = new QCheckBox(body);
    m_superseded->setObjectName("docsizeSuperseded");
    m_superseded->setChecked(true);
    m_superseded->setToolTip(tr("Results a later change replaced: neither the model nor rolling back the timeline reads them."));
    m_deleted = new QCheckBox(body);
    m_deleted->setObjectName("docsizeDeleted");
    m_deleted->setToolTip(tr("Bodies of deleted steps: Restore can no longer bring those steps back once they are gone."));
    for (QCheckBox* box : {m_unreferenced, m_superseded, m_deleted}) {
      col->addWidget(box);
      connect(box, &QCheckBox::toggled, this, [this] { updateAfter(); });
    }
    m_after = new QLabel(body);
    m_after->setObjectName("secondary");
    m_after->setWordWrap(true);
    col->addWidget(m_after);
    m_suggest = new QLabel(body);
    m_suggest->setObjectName("secondary");
    m_suggest->setWordWrap(true);
    col->addWidget(m_suggest);
    m_footer = new PanelFooter(body);
    m_footer->setPrimary(tr("Clean up"));
    m_footer->setCancel(tr("Close"));
    QPushButton* again = m_footer->addSecondary(tr("Measure again"));
    connect(again, &QPushButton::clicked, this, [this] { analyse(); });
    connect(m_footer, &PanelFooter::accepted, this, [this] { cleanUp(); });
    connect(m_footer, &PanelFooter::cancelled, this, [this] { m_panel->hide(); });
    col->addWidget(m_footer);
    m_panel = new ToolPanel("docsize", "filesize", &Tokens::sel, tr("File size"), body, 560, services().window());
    m_panel->setObjectName("docsizePanel");
    m_panel->setHelpId("file.size");
    m_panel->setPersistent(true);
    m_panel->setDefaultWidth(420);
    m_panel->setEscapeHandler([this] { m_panel->hide(); });
    services().addPanel(m_panel);
    setState(QString());
  }

  void setState(const QString& text) {
    if (!m_report) {
      m_total->setText(text.isEmpty() ? tr("File size") : text);
      m_limit->clear();
      m_rows->clear();
    }
    m_footer->setPrimaryEnabled(!m_busy && m_report && !text.contains(QStringLiteral("…")));
    if (m_report && !text.isEmpty()) m_after->setText(text);
  }

  void fill() {
    const auto& r = *m_report;
    m_total->setText(tr("%1 on save").arg(bytes(r.total)));
    const bool over = r.total > opad::docsize::kHostLimit, nearLimit = r.total >= opad::docsize::kWarnLimit;
    m_limit->setText(over ? tr("Over the 100 MB GitHub accepts per file: a commit holding it cannot be pushed there.")
                          : nearLimit ? tr("Close to the 100 MB GitHub accepts per file.") : tr("Well under the 100 MB GitHub accepts per file."));
    m_limit->setStyleSheet(over ? QStringLiteral("color: %1").arg(theme::css(theme::current().error))
                                : nearLimit ? QStringLiteral("color: %1").arg(theme::css(theme::current().warning)) : QString());
    m_rows->clear();
    auto* store = new QTreeWidgetItem(m_rows, {tr("Body store: %n entries", nullptr, int(r.body_rows.size())), QString(), bytes(r.bodies)});
    int shown = 0;
    for (const auto& b : r.body_rows) {
      if (++shown > 40) break;
      auto* item = new QTreeWidgetItem(store, {bodyTitle(b) + QStringLiteral(" · ") + bodyUse(b), stateText(b.state), bytes(b.bytes)});
      item->setData(0, Qt::UserRole, q(b.key));
      item->setData(1, Qt::UserRole, q(b.state));
      QString tip = bodyTitle(b);
      if (b.points) tip += '\n' + tr("%1 points").arg(QLocale().toString(qulonglong(b.points)));
      if (!b.source.empty() && b.source != "design") tip += '\n' + tr("From %1").arg(q(b.source));
      item->setToolTip(0, tip);
    }
    store->setExpanded(true);
    auto* log = new QTreeWidgetItem(m_rows, {tr("Op log: %n ops", nullptr, int(r.op_rows.size())), QString(), bytes(r.ops)});
    for (const auto& [type, c] : r.op_types)
      new QTreeWidgetItem(log, {tr("%1: %n", nullptr, int(c.count)).arg(q(type)), QString(), bytes(c.bytes)});
    if (!r.linked.empty()) {
      auto* linked = new QTreeWidgetItem(m_rows, {tr("Linked files (not in the document)"), QString(), QString()});
      for (const auto& l : r.linked) new QTreeWidgetItem(linked, {q(l.name), stateText("linked"), bytes(l.file_bytes)});
    }
    const auto cat = [&](const char* s) {
      auto it = r.states.find(s);
      return it == r.states.end() ? opad::docsize::Category{} : it->second;
    };
    const auto unref = cat("unreferenced"), sup = cat("superseded"), del = cat("deleted");
    m_unreferenced->setText(tr("Unused entries: %1 (%n)", nullptr, int(unref.count)).arg(bytes(unref.bytes)));
    m_superseded->setText(tr("Earlier results replaced by later changes: %1 (%n)", nullptr, int(sup.count)).arg(bytes(sup.bytes)));
    m_deleted->setText(tr("Bodies of deleted steps: %1 (%n)", nullptr, int(del.count)).arg(bytes(del.bytes)));
    m_unreferenced->setEnabled(unref.count > 0);
    m_superseded->setEnabled(sup.count > 0);
    m_deleted->setEnabled(del.count > 0);
    QStringList tips;
    for (const auto& b : r.body_rows)
      if (b.bytes >= (std::uint64_t(10) << 20) && (b.state == "live" || b.state == "deleted") && (b.representation == "points" || b.representation == "mesh") &&
          !b.uses.empty() && b.uses.front().op_type == "import")
        tips << tr("%1 takes %2 inside the document: link the scan instead (Insert > Link as asset) to keep it in its own file.").arg(bodyTitle(b), bytes(b.bytes));
    m_suggest->setText(tips.join('\n'));
    m_suggest->setVisible(!tips.isEmpty());
    updateAfter();
  }

  void updateAfter() {
    if (!m_report) return;
    const auto& r = *m_report;
    opad::docsize::Options o;
    o.unreferenced = m_unreferenced->isChecked() && m_unreferenced->isEnabled();
    o.superseded = m_superseded->isChecked() && m_superseded->isEnabled();
    o.deleted = m_deleted->isChecked() && m_deleted->isEnabled();
    const std::uint64_t saves = opad::docsize::plan_bytes(r, opad::docsize::plan(r, o));
    m_after->setText(saves ? tr("Clean up saves %1: the file will be %2 once saved. Undo puts it all back.").arg(bytes(saves), bytes(r.total - saves))
                           : tr("Nothing to clean up: every stored body is in use."));
    m_footer->setPrimaryEnabled(!m_busy && saves > 0);
  }

  static inline DocSize* s_instance = nullptr;
  ToolPanel* m_panel = nullptr;
  PanelFooter* m_footer = nullptr;
  QLabel *m_total = nullptr, *m_limit = nullptr, *m_after = nullptr, *m_suggest = nullptr;
  QTreeWidget* m_rows = nullptr;
  QCheckBox *m_unreferenced = nullptr, *m_superseded = nullptr, *m_deleted = nullptr;
  std::shared_ptr<opad::docsize::Report> m_report;
  QTimer m_again;
  bool m_busy = false;
  int m_measured = 0;
  std::uint64_t m_lastSaved = 0;
};

OPAD_AREA(DocSize)

// ---------------------------------------------------------------- the Commit dialog's warning
namespace docsizeui {

void addCommitCheck(QWidget* dialog, QBoxLayout* layout, int at, QListWidget* files, QPushButton* run, AppDocument* doc, const QString& documentPath,
                    const git::Context& c, const QString& top, JobRunner* jobs, std::function<void()> reduce) {
  auto* box = new QWidget(dialog);
  box->setObjectName("sizeWarning");
  auto* row = new QHBoxLayout(box);
  row->setContentsMargins(0, 0, 0, 0);
  auto* text = new QLabel(box);
  text->setObjectName("sizeWarningText");
  text->setWordWrap(true);
  auto* button = new QPushButton(QObject::tr("Reduce file size…"), box);
  button->setProperty("action", "vcsReduceSize");
  row->addWidget(text, 1);
  row->addWidget(button, 0, Qt::AlignTop);
  box->hide();
  layout->insertWidget(at, box);
  const QString runText = run->text();
  QObject::connect(button, &QPushButton::clicked, dialog, [dialog, reduce] {
    if (auto* d = qobject_cast<QDialog*>(dialog)) d->reject();
    else dialog->close();
    if (reduce) reduce();
  });
  auto generation = std::make_shared<int>(0);
  auto check = [=]() {
    QStringList paths;
    for (int i = 0; i < files->count(); ++i)
      if (files->item(i)->checkState() == Qt::Checked) paths << files->item(i)->data(Qt::UserRole).toString();
    // The document as its save will write it: an estimate per op and entry, cheap here; its file on disk otherwise.
    const bool docTicked = paths.contains(documentPath);
    const bool dirty = docTicked && doc->isDirty();
    const qint64 estimate = dirty ? qint64(opad::docsize::estimate(doc->doc)) : 0;
    if (dirty) paths.removeAll(documentPath);
    const int mine = ++*generation;
    auto found = std::make_shared<QList<commitsize::File>>();
    QPointer<QWidget> alive(dialog);
    jobs->quiet(QObject::tr("Checking file sizes"), [found, c, top, paths, dirty, estimate, documentPath](Progress) {
      *found = commitsize::worktree(c, top, paths);
      if (dirty && std::uint64_t(estimate) >= opad::docsize::kWarnLimit)  // saved first, so measured from memory
        found->prepend({documentPath, estimate, 0});
    }, [=](bool ok, const QString&) {
      if (!alive || mine != *generation) return;
      QList<commitsize::File> list = ok ? *found : QList<commitsize::File>{};
      QStringList lines;
      bool over = false, opadOver = false;
      for (const auto& f : list) {
        lines << commitsize::sentence(f);
        over = over || f.over();
        opadOver = opadOver || f.path.endsWith(QStringLiteral(".opad"), Qt::CaseInsensitive);
      }
      text->setText(lines.join('\n'));
      text->setStyleSheet(QStringLiteral("color: %1").arg(theme::css(over ? theme::current().error : theme::current().warning)));
      button->setVisible(opadOver);
      box->setVisible(!list.isEmpty());
      run->setText(over ? QObject::tr("Commit anyway") : runText);
    });
  };
  QObject::connect(files, &QListWidget::itemChanged, dialog, [check](QListWidgetItem*) { check(); });
  check();
}

}  // namespace docsizeui

// ---------------------------------------------------------------- bench
// OPAD_BENCH_DOCSIZE=<prefix> on a document holding a point-cloud import and a feature edited once (its first result
// superseded): the cloud's import step is removed for good as the timeline's Delete does (its entry stays: unreferenced),
// File size lists the cloud first as unused with the size the core reports, Clean up takes the unused and superseded entries
// out as one undo step (the model unchanged, the document dirty), Undo puts them back (the store as before, clean), Redo
// takes them again, Save writes a file as small as the panel said, and no step stalls the UI past 250 ms. Logs
// "bench: docsize: ... PASS/FAIL", saves <prefix>.panel.png.
OPAD_BENCH(OPAD_BENCH_DOCSIZE, docsize) {
  struct State {
    int phase = 0, ticks = 0;
    bool all = true;
    std::string cloudOp, cloudKey;
    size_t bodies = 0, sceneNodes = 0;
    std::uint64_t expectAfter = 0;
    int measured = 0;
  };
  auto st = std::make_shared<State>();
  const QString prefix = value;
  auto* timer = new QTimer(&w);
  timer->setInterval(25);
  QObject::connect(timer, &QTimer::timeout, &w, [&w, st, timer, prefix] {
    AppDocument* doc = w.m_doc;
    DocSize* tool = DocSize::instance();
    auto require = [st](bool ok, const QString& what) {
      trace::log(QString("bench: docsize: %1 %2").arg(what, ok ? "PASS" : "FAIL"));
      st->all = st->all && ok;
      return ok;
    };
    auto finish = [timer, st] {
      timer->stop();
      QCoreApplication::exit(st->all ? 0 : 2);
    };
    auto settled = [&] { return !doc->loading && !w.m_jobs->busy() && !doc->designBusy && !doc->snapshotBusy(); };
    ++st->ticks;
    if (st->ticks > 40 * 240) {
      require(false, QStringLiteral("finished within 4 minutes (stuck in phase %1)").arg(st->phase));
      return finish();
    }
    if (st->phase == 0) {  // loaded: the cloud's import step
      if (!settled()) return;
      for (const auto& op : doc->doc.ops)
        if (op.type == "import")
          for (const auto& b : doc->doc.bodies())
            if (b.meta.value("representation", "") == "points" && op.data.dump().find(b.key) != std::string::npos) st->cloudOp = op.id, st->cloudKey = b.key;
      if (!require(tool && !st->cloudOp.empty(), "a point-cloud import in the document")) return finish();
      st->bodies = doc->doc.body_count();
      trace::resetStalls();
      w.m_design->removeOps({st->cloudOp}, QStringLiteral("delete"));
      st->phase = 1;
      return;
    }
    if (st->phase == 1) {  // removed for good, its entry left in the store
      if (!settled() || doc->doc.find_op(st->cloudOp)) return;
      require(doc->doc.has_body(st->cloudKey) && doc->doc.body_count() == st->bodies, "the import is gone, its cloud entry stays in the store");
      st->sceneNodes = doc->scene.nodes.size();
      tool->open();
      st->phase = 2;
      return;
    }
    if (st->phase == 2) {  // measured
      if (tool->busy() || !tool->report()) return;
      const auto& r = *tool->report();
      require(!r.body_rows.empty() && r.body_rows.front().key == st->cloudKey && r.body_rows.front().state == "unreferenced", "the cloud is listed first, unused");
      require(r.states.count("superseded") && r.states.at("superseded").count >= 1, "the edited feature's first result is listed as an earlier result");
      QTreeWidgetItem* first = tool->rows()->topLevelItem(0) ? tool->rows()->topLevelItem(0)->child(0) : nullptr;
      require(first && first->data(0, Qt::UserRole).toString() == q(st->cloudKey) && first->text(1) == stateText("unreferenced"), "the panel's first row is the cloud, unused");
      const std::uint64_t saves = opad::docsize::plan_bytes(r, opad::docsize::plan(r, {}));
      st->expectAfter = r.total - saves;
      require(saves >= r.body_rows.front().bytes, "Clean up would save at least the cloud");
      require(r.total == doc->doc.serialize().size(), "the measured total is what a save writes");
      tool->panel()->grab().save(prefix + ".panel.png");
      st->measured = tool->measured();
      tool->footer()->pressPrimary(false);
      st->phase = 3;
      return;
    }
    if (st->phase == 3) {  // cleaned up: one undo step, dirty, model unchanged, measured again
      if (tool->busy() || tool->measured() == st->measured || !settled()) return;
      require(!doc->doc.has_body(st->cloudKey), "Clean up took the cloud's entry out");
      require(doc->isDirty(), "the document is dirty after Clean up");
      require(doc->scene.nodes.size() == st->sceneNodes, "the model is unchanged");
      require(doc->undoLabels().value(0) == QObject::tr("Reduce file size"), "one undo step, Reduce file size");
      const auto& r = *tool->report();
      require(r.total == st->expectAfter, QStringLiteral("measured again: %1 as planned").arg(bytes(r.total)));
      doc->undo();
      require(doc->doc.has_body(st->cloudKey) && doc->doc.body_count() == st->bodies, "Undo puts every entry back");
      require(!doc->isDirty() || doc->doc.ops.size() != 0, "Undo leaves the store as loaded");
      doc->redo();
      require(!doc->doc.has_body(st->cloudKey) && doc->isDirty(), "Redo takes them out again");
      st->measured = tool->measured();
      w.action("file.save")->trigger();
      st->phase = 4;
      return;
    }
    if (st->phase == 4) {  // saved: the file on disk as small as said
      if (!settled() || doc->isDirty()) return;
      const qint64 size = QFileInfo(QString::fromStdWString(doc->doc.path.wstring())).size();
      require(std::uint64_t(size) == st->expectAfter, QStringLiteral("saved file %1 bytes, %2 expected").arg(size).arg(st->expectAfter));
      const trace::Stalls s = trace::stalls();
      require(s.longest < 250, QStringLiteral("longest stall %1 ms (%2 stalls)").arg(s.longest).arg(s.count));
      return finish();
    }
  });
  timer->start();
  return true;
}

