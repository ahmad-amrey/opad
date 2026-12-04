// Preferences (UI-110): the command (Ctrl+, in the Edit menu; the application menu on macOS) and the built-in pages.
// Every control applies as it changes, through the same calls as before (the viewport's setters, the actions of the
// status toggles, the units service, the recovery timer, the agent bridge), so a setting changed here and one changed
// where it lived before stay the same setting. The gear menu keeps the quick switches and leads here for the rest.
#include <QAction>
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QRadioButton>
#include <QSettings>
#include <QSpinBox>
#include <QVBoxLayout>

#include "AgentBridge.hpp"
#include "AppDocument.hpp"
#include "AreaController.hpp"
#include "BrowserOverlay.hpp"
#include "Commands.hpp"
#include "DesignController.hpp"
#include "FileAssociations.hpp"
#include "GitAgent.hpp"
#include "I18n.hpp"
#include "KicadBoards.hpp"
#include "Motion.hpp"
#include "Icons.hpp"
#include "Jobs.hpp"
#include "Preferences.hpp"
#include "RecoveryManager.hpp"
#include "Toast.hpp"
#include "Units.hpp"
#include "Viewport.hpp"
#include "opad/commands.hpp"
#include "opad/repo_readme.hpp"

OPAD_ICON_TABLE(preferences, {"agent", R"(<rect x="5" y="7" width="14" height="11" rx="3"/><path d="M12 3v4M9 12h.01M15 12h.01M9.5 15h5"/>)"});

namespace {
// The layout of OPAD's README.md blocks (setting git/readmeTemplate, opad::readme::fill_template): Markdown with {fields}.
// Saved only when it differs from the default, so a later OPAD's better default reaches those who never changed it.
void editReadmeTemplate(QWidget* window) {
  auto* d = new QDialog(window);
  d->setObjectName("readmeTemplate");
  d->setAttribute(Qt::WA_DeleteOnClose);
  d->setWindowTitle(QObject::tr("README layout"));
  d->setMinimumSize(560, 460);
  auto* col = new QVBoxLayout(d);
  auto* about = new QLabel(QObject::tr("How each design's block in README.md is laid out, in Markdown. OPAD fills in the fields in braces at each commit; "
                                       "a line whose fields are empty is left out."), d);
  about->setWordWrap(true);
  col->addWidget(about);
  auto* editor = new QPlainTextEdit(d);
  editor->setObjectName("template");
  editor->setPlainText(gitagent::readmeTemplate());
  col->addWidget(editor, 1);
  auto* fields = new QLabel(QObject::tr("Fields: {name} file name, {picture} preview picture, {about} title and description, {summary} bodies, size and counts, "
                                        "{features} features by kind, {bodies} table of bodies, {linked} linked files, {size}, {title}, {description}, {path}, "
                                        "{picture_path}."), d);
  fields->setObjectName("secondary");
  fields->setWordWrap(true);
  fields->setTextInteractionFlags(Qt::TextSelectableByMouse);
  col->addWidget(fields);
  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, d);
  auto* reset = buttons->addButton(QObject::tr("Default"), QDialogButtonBox::ResetRole);
  reset->setObjectName("readmeTemplateDefault");
  QObject::connect(reset, &QPushButton::clicked, d, [editor] { editor->setPlainText(QString::fromStdString(opad::readme::default_template())); });
  QObject::connect(buttons, &QDialogButtonBox::rejected, d, &QDialog::reject);
  QObject::connect(buttons, &QDialogButtonBox::accepted, d, [d, editor] {
    const QString text = editor->toPlainText();
    QSettings s;
    if (text.trimmed().isEmpty() || text == QString::fromStdString(opad::readme::default_template())) s.remove(gitagent::kReadmeTemplateKey);
    else s.setValue(gitagent::kReadmeTemplateKey, text);
    d->accept();
  });
  col->addWidget(buttons);
  d->open();
}
}  // namespace


class PreferencesArea : public AreaController {
 public:
  using AreaController::AreaController;

  void buildActions() override {
    CommandInfo info;
    info.id = "tools.preferences";
    info.label = tr("Preferences…");
    info.icon = "settings";
    info.key = QKeySequence("Ctrl+,");
    info.keywords = {"settings", "options", "configure", "setup"};
    QAction* a = services().addCommand(info, [this] { PreferencesDialog::open(services().window()); });
    a->setMenuRole(QAction::PreferencesRole);
  }

  void menus(QMenuBar*, const QMap<QString, QMenu*>& menus) override {
    if (QMenu* edit = menus.value("edit")) {
      edit->addSeparator();
      edit->addAction(services().action("tools.preferences"));
    }
  }

  void ready() override {
    using preferences::Form;
    QWidget* window = services().window();
    preferences::addPage({"general", tr("General"), "settings", 10, {"language", "theme", "author", "undo", "help", "tips"}, [this] { return general(); }});
    preferences::addPage({"display", tr("Display"), "shaded", 20, {"rendering", "background", "hover", "highlight", "x-ray", "xray", "quality", "panels"}, [this] { return display(); }});
    preferences::addPage({"units", tr("Units and precision"), "dimension", 30, {"mm", "inch", "decimals", "radians", "fractions"}, [this] { return unitsPage(); }});
    preferences::addPage({"sketch", tr("Sketch and snaps"), "magnet", 40, {"snap", "inference", "solver", "ortho", "polar", "tracking"}, [this] { return sketch(); }});
    preferences::addPage({"grid", tr("Grid"), "grid", 50, {"spacing", "extent", "snap"}, [this] { return grid(); }});
    preferences::addPage({"files", tr("Files"), "open", 60, {"viewer", "read-only", "cache", "file types", "associations"}, [this] { return files(); }});
    preferences::addPage({"recovery", tr("Autosave and recovery"), "restore", 70, {"autosave", "snapshot", "crash"}, [this] { return recovery(); }});
    preferences::addPage({"vcs", tr("Version control"), "git", 80, {"git", "merge", "branch", "protected", "protection", "agent", "main"}, [this] { return versionControl(); }});
    preferences::addPage({"keyboard", tr("Keyboard and mouse"), "keyboard", 90, {"shortcuts", "keys", "navigation", "mouse", "orbit", "preset", "wheel", "scroll", "trackpad", "touchpad", "zoom", "pan"}, [this] { return keyboard(); }});
    preferences::addPage({"ai", tr("AI assistants"), "aiMark", 100, {"agent", "mcp", "assistant", "ai", "claude", "codex"}, [window] { return ai(window); }});
    connect(services().viewport(), &Viewport::scrollInputQuestion, this, [this] { askScrollInput(); });
  }

 private:
  QAction* action(const char* id) const { return services().action(id); }

  // The first scroll in the view while Scroll wheel / trackpad was never chosen has zoomed (Windows and Linux assume a
  // mouse wheel, ScrollInput.hpp): a card asks once whether that is a trackpad. An answer is saved as the choice; closed
  // (×), the assumption stays and is not asked again (view/scrollAsked). Left until it times out, nothing is saved and the
  // next start asks again. Other toasts never push it out (ToastStack::add); a choice in Preferences closes it.
  void askScrollInput() {
    Viewport* view = services().viewport();
    auto choose = [view](scrollinput::Mode mode) {
      view->setScrollInput(int(mode));
      QSettings().setValue("view/scrollAsked", true);
      preferences::changed("view/scrollInput");  // an open Preferences page follows
    };
    Toast* card = services().toasts()->ask(tr("Scrolling zooms the view. Using a trackpad?"), tr("Preferences › Keyboard and mouse changes it later."),
                                          {{tr("Trackpad pans"), [choose] { choose(scrollinput::Mode::Trackpad); }},
                                           {tr("Keep zoom"), [choose] { choose(scrollinput::Mode::Wheel); }}},
                                          30000);
    card->setProperty("question", "view/scrollInput");
    connect(card, &Toast::closed, this, [] { QSettings().setValue("view/scrollAsked", true); });
  }
  // Chosen in Preferences while the card shows: that is the answer, and a later click on the card must not undo it.
  void closeScrollQuestion() const {
    for (Toast* t : services().toasts()->toasts())
      if (t->property("question").toString() == "view/scrollInput") t->dismiss();
  }

  QWidget* general() {
    auto* page = new QWidget;
    preferences::Form form(page);
    form.section(tr("Appearance"));
    form.option(action("view.dark"), tr("Dark theme"));
    auto* language = new QComboBox;
    language->setObjectName("ui/language");
    for (const i18n::Language& l : i18n::languages()) {
      language->addItem(l.name, l.code);
      if (l.code == i18n::current()) language->setCurrentIndex(language->count() - 1);
    }
    form.row(tr("Language"), language);
    QLabel* restart = form.note(tr("The language changes the next time OPAD starts."));
    restart->hide();
    QObject::connect(language, &QComboBox::currentIndexChanged, language, [language, restart] {
      i18n::setLanguage(language->currentData().toString());
      restart->setVisible(language->currentData().toString() != i18n::current());
    });
    form.section(tr("You"), tr("The name recorded on your notes and changes."));
    form.text("user/name", tr("Name"), QString::fromStdString(opad::default_author()));
    form.section(tr("History"));
    form.integer("edit/undoDepth", tr("Undo steps kept"), 50, 1, 1000, QString(), [this](int n) { services().document()->setUndoLimit(n); });
    form.section(tr("Help and feedback"));
    form.choice("ui/tips", tr("Hover help"), {tr("Off"), tr("Plain tooltips"), tr("Cards with details and clips")}, 2);
    form.integer("ui/tipExpandMs", tr("Show the details after"), 1200, 500, 5000, tr(" ms"));
    form.check("ui/tipAnimate", tr("Animate the help clips"), true);
    form.check("ui/toolGuide", tr("Show the guide in tool panels"), true);
    form.check("help/coach", tr("Show the coach card in an empty design"), true);
    form.number("ui/doneToastSeconds", tr("Say when a task ends that took at least"), 3, 0, 600, 0, tr(" s"));
    form.note(tr("0 s: never. Tasks that run in the background, such as recovery snapshots, never say so."));
    form.finish();
    return page;
  }

  QWidget* display() {
    auto* page = new QWidget;
    preferences::Form form(page);
    Viewport* view = services().viewport();
    form.section(tr("Rendering"));
    form.choice("view/qualityV2", tr("Rendering quality"), {tr("Draft (fast)"), tr("Studio"), tr("Realistic shadows")}, Viewport::savedRenderQuality(),
                [view](int i) { view->setRenderQuality(i); });
    form.note(tr("Ray tracing requires a compatible OpenGL driver; Studio is used when unavailable."));
    form.choice("view/background", tr("Scene background"), {tr("Theme"), tr("Studio gradient"), tr("White"), tr("Dark slate")}, Viewport::savedSceneBackground(),
                [view](int i) { view->setSceneBackground(i); });
    form.section(tr("Highlighting"));
    // The commands themselves (View menu, Rendering ▾, their keys): one switch wherever it is changed.
    if (QAction* xray = action("view.xrayHighlight")) form.option(xray, tr("X-ray highlight: the selection and the hover show through what is in front"));
    if (QAction* hover = action("view.hoverHighlight")) form.option(hover, tr("Highlight what the pointer is over"));
    QCheckBox* fade = form.check("view/hoverFade", tr("Fade hover highlight"), true);
    QDoubleSpinBox* seconds = form.number("view/hoverFadeSeconds", tr("Fade after"), 5, 0.1, 60, 1, tr(" seconds"));
    auto apply = [view, fade, seconds] { view->setHoverFade(fade->isChecked(), seconds->value()); };
    QObject::connect(fade, &QCheckBox::toggled, view, apply);
    QObject::connect(seconds, &QDoubleSpinBox::valueChanged, view, apply);
    form.section(tr("Panels"));
    form.check("ui/browserAutoHide", tr("Auto-hide scene browser"), true, [this](bool on) {
      if (auto* overlay = static_cast<BrowserOverlay*>(services().window()->findChild<QFrame*>("browserOverlay"))) overlay->setAutoHide(on);
    });
    form.section(tr("Motion"));  // UI-124
    form.check("ui/reduceMotion", tr("Reduce motion"), !motion::system());
    form.note(tr("The view jumps instead of turning, help clips hold still and panels open at once. By default as the system's animation setting."));
    form.section(tr("Contrast and text size"));  // UI-124
    form.choice("ui/contrast", tr("High contrast"), {theme::systemHighContrast() ? tr("As the system (on)") : tr("As the system (off)"), tr("On"), tr("Off")}, 0, [](int) { theme::refresh(); });
    auto* size = new QComboBox;
    size->setObjectName("ui/textScale");
    size->addItem(tr("As the system (%1 %)").arg(std::lround(theme::systemTextScale() * 100)), 0);
    for (int percent : {100, 125, 150, 175, 200}) size->addItem(QString("%1 %").arg(percent), percent);
    size->setCurrentIndex(std::max(0, size->findData(QSettings().value("ui/textScale", 0).toInt())));
    QObject::connect(size, &QComboBox::currentIndexChanged, size, [size] {
      QSettings().setValue("ui/textScale", size->currentData().toInt());
      preferences::changed("ui/textScale");
      theme::refresh();
    });
    form.row(tr("Text size"), size);
    form.note(tr("High contrast takes the system's high-contrast colours. A larger text size makes the window's text, menus, the browser's rows, the timeline and the ribbon's tabs larger."));
    form.finish();
    return page;
  }

  // The unit is the document's (a units op, through the design so values typed without a unit follow) or, in viewer
  // mode, the session's; the precision is the user's.
  QWidget* unitsPage() {
    auto* page = new QWidget;
    preferences::Form form(page);
    form.section(tr("Lengths"), tr("The document unit is saved with the document; a file in viewer mode is only shown in it."));
    auto* unit = new QComboBox;
    unit->setObjectName("units/length");
    for (const QString& u : units::lengthUnits()) unit->addItem(QString("%1 (%2)").arg(units::unitName(u.toStdString()), units::symbol(units::Kind::Length, units::Display{u.toStdString()})), u);
    form.row(tr("Document unit"), unit);
    auto* decimals = new QSpinBox;
    decimals->setObjectName("units/decimals");
    decimals->setRange(0, 6);
    form.row(tr("Decimal places"), decimals);
    auto* fraction = new QCheckBox(tr("Fractions of an inch (1/64)"));
    fraction->setObjectName("units/fraction");
    form.row(QString(), fraction);
    form.section(tr("Angles"));
    auto* radians = new QCheckBox(tr("Angles in radians"));
    radians->setObjectName("units/angle");
    form.row(QString(), radians);
    form.finish();
    auto shown = [this, unit, decimals, fraction, radians] {
      const units::Display& d = units::current();
      const QSignalBlocker a(unit), b(decimals), c(fraction), e(radians);
      unit->setCurrentIndex(unit->findData(QString::fromStdString(d.length)));
      unit->setEnabled(services().document()->hasDocument);
      decimals->setValue(d.decimals);
      fraction->setChecked(d.fraction > 0);
      fraction->setEnabled(d.length == "in");
      radians->setChecked(d.radians);
    };
    shown();
    QObject::connect(units::notifier(), &units::Notifier::changed, page, shown);
    QObject::connect(services().document(), &AppDocument::changed, page, shown);
    QObject::connect(unit, &QComboBox::currentIndexChanged, page, [this, unit] {
      const std::string u = unit->currentData().toString().toStdString();
      AppDocument* doc = services().document();
      if (!doc->hasDocument) return;
      if (doc->browse) return units::setSessionUnit(u == units::documentUnit() ? std::string() : u);
      if (u != doc->scene.units) services().design()->applyOps({opad::json{{"op", "units"}, {"length", u}}}, tr("Change document units"));
    });
    QObject::connect(decimals, &QSpinBox::valueChanged, page, [](int n) { units::setPrecision(n, units::current().radians, units::current().fraction); });
    QObject::connect(fraction, &QCheckBox::toggled, page, [](bool on) { units::setPrecision(units::current().decimals, units::current().radians, on ? 64 : 0); });
    QObject::connect(radians, &QCheckBox::toggled, page, [](bool on) { units::setPrecision(units::current().decimals, on, units::current().fraction); });
    return page;
  }

  QWidget* sketch() {
    auto* page = new QWidget;
    preferences::Form form(page);
    form.section(tr("Snaps"), tr("Where a point placed in a sketch may jump to. Alt while placing turns them off for that point."));
    for (const auto& [key, label] : QList<QPair<QString, QString>>{{"endpoint", tr("Endpoints")}, {"midpoint", tr("Midpoints")}, {"center", tr("Centres")},
                                                                   {"quadrant", tr("Quadrants")}, {"intersection", tr("Intersections")},
                                                                   {"apparent", tr("Apparent intersections")}, {"perpendicular", tr("Perpendicular")},
                                                                   {"tangent", tr("Tangent")}, {"nearest", tr("Nearest on curve")},
                                                                   {"inference", tr("Automatic constraints")}})
      form.check("sketch/snap/" + key, label, true);
    if (QAction* grid = action("view.gridSnap")) form.option(grid, tr("Grid snapping"));  // F9 itself, as on the Grid page: one switch
    form.section(tr("Directions"));
    if (QAction* polar = action("view.polarSnap")) form.option(polar, tr("Angle increments (Polar)"));
    form.number("sketch/angleStep", tr("Angle step"), 15, 1, 90, 1, QString::fromUtf8("°"));
    if (QAction* ortho = action("view.orthoSnap")) form.option(ortho, tr("Ortho: lines horizontal or vertical"));
    form.option(action("view.extensions"), tr("Extensions"));
    form.option(action("view.tracking"), tr("Tracking"));
    form.section(tr("Solver"));
    QLineEdit* tolerance = form.text("sketch/tolerance", tr("Solver tolerance"), "1e-8");
    QObject::connect(tolerance, &QLineEdit::editingFinished, tolerance, [tolerance] {  // the Form saved it: keep only a sane value
      bool ok = false;
      const double v = tolerance->text().toDouble(&ok);
      if (!ok || v < 1e-12 || v > 1e-2) {
        QSettings().setValue("sketch/tolerance", 1e-8);
        tolerance->setText("1e-8");
      }
    });
    form.integer("sketch/iterations", tr("Solver iterations"), 100, 1, 1000);
    form.finish();
    return page;
  }

  QWidget* grid() {
    auto* page = new QWidget;
    preferences::Form form(page);
    Viewport* view = services().viewport();
    form.section(tr("Grid"));
    form.option(action("view.grid"), tr("Show the grid"));
    form.option(action("view.gridSnap"), tr("Grid snapping"));
    auto* automatic = new QCheckBox(tr("Automatic spacing"));
    automatic->setObjectName("view/gridAutomatic");
    form.row(QString(), automatic);
    auto* spacing = new QDoubleSpinBox;
    spacing->setObjectName("view/gridSpacing");
    auto* extent = new QDoubleSpinBox;
    extent->setObjectName("view/gridExtent");
    form.row(tr("Spacing"), spacing);
    form.row(tr("Minimum extent"), extent);
    form.finish();
    // In the shown unit; saved in millimetres (Viewport::configureGrid).
    auto shown = [spacing, extent, automatic] {
      const QSignalBlocker a(spacing), b(extent), c(automatic);
      spacing->setRange(0, units::toDisplay(units::Kind::Length, 100000));
      spacing->setDecimals(units::decimalsFor(0.001));
      extent->setRange(units::toDisplay(units::Kind::Length, 1), units::toDisplay(units::Kind::Length, 1000000));
      extent->setDecimals(units::decimalsFor(1));
      for (auto* box : {spacing, extent}) box->setSuffix(' ' + units::symbol(units::Kind::Length));
      const double mm = QSettings().value("view/gridSpacing", 0).toDouble();
      spacing->setValue(units::toDisplay(units::Kind::Length, mm));
      extent->setValue(units::toDisplay(units::Kind::Length, QSettings().value("view/gridExtent", 100).toDouble()));
      automatic->setChecked(mm == 0);
      spacing->setEnabled(mm != 0);
    };
    shown();
    QObject::connect(units::notifier(), &units::Notifier::changed, page, shown);
    QObject::connect(preferences::notifier(), &preferences::Notifier::changed, page, [shown](const QString& key) {  // Grid snapping's menu
      if (key.isEmpty() || key.startsWith("view/grid")) shown();
    });
    auto apply = [view, spacing, extent, automatic] {
      view->configureGrid(automatic->isChecked() ? 0 : units::fromDisplay(units::Kind::Length, spacing->value()), units::fromDisplay(units::Kind::Length, extent->value()));
    };
    QObject::connect(automatic, &QCheckBox::toggled, page, [spacing, apply](bool on) {
      spacing->setEnabled(!on);
      if (!on && spacing->value() == 0) spacing->setValue(units::toDisplay(units::Kind::Length, 1));
      apply();
    });
    QObject::connect(spacing, &QDoubleSpinBox::valueChanged, page, apply);
    QObject::connect(extent, &QDoubleSpinBox::valueChanged, page, apply);
    return page;
  }

  QWidget* files() {
    auto* page = new QWidget;
    preferences::Form form(page);
    form.section(tr("Opening files"));
    form.check("files/viewerMode", tr("Open other formats read-only (viewer mode)"), true, [this](bool on) { services().document()->viewerOpens = on; });
    form.note(tr("STEP, IGES, STL, 3MF, OBJ, DXF, SVG and the other formats open read-only and fast; Save makes them editable OPAD documents."));
    if (associations::supported()) form.button(tr("File types…"), [this] { FileTypesDialog(services().window()).exec(); }, "files/types");
    if (QAction* oda = action("files.useOda")) form.option(oda, QString(oda->text()).remove('&'));  // asks for ODA's terms first
    // What a KiCad board builds, where its footprints' 3D models are looked for, downloads (read at the next open; linked
    // boards looked at again: the assets area's command); linked files: the import choice and the trusted folders.
    form.button(tr("KiCad boards…"), [this] {
      if (QAction* kicad = action("assets.kicadSettings")) kicad->trigger();
      else KicadDialog(services().window(), false).exec();
    }, "files/kicad");
    if (QAction* linked = action("assets.settings")) form.button(tr("Linked files…"), [linked] { linked->trigger(); }, "files/linked");
    form.section(tr("Tessellation cache"), tr("Meshes of files opened before, so they open faster next time. Clearing it is safe."));
    QLabel* where = form.note(tr("Measuring…"));
    where->setObjectName("files/cacheInfo");
    auto measure = [this, where] {
      auto info = std::make_shared<opad::json>();
      QPointer<QLabel> label(where);
      services().jobs()->async(tr("Measuring the cache"), [info](Progress) { *info = opad::commands::run("cache", opad::json{{"action", "info"}}); }, [label, info](bool ok, const QString&) {
        if (!label || !ok) return;
        label->setText(tr("%1 in %2").arg(QLocale().formattedDataSize(info->value("bytes", 0LL)), QDir::toNativeSeparators(QString::fromStdString(info->value("dir", "")))));
      });
    };
    measure();
    form.button(tr("Clear the cache"), [this, measure] {
      services().jobs()->async(tr("Clearing the cache"), [](Progress) { opad::commands::run("cache", opad::json{{"action", "clear"}}); }, [this, measure](bool ok, const QString& error) {
        services().toast(ok ? tr("Cache cleared") : i18n::t(error));
        measure();
      });
    }, "files/clearCache");
    form.finish();
    return page;
  }

  QWidget* recovery() {
    auto* page = new QWidget;
    preferences::Form form(page);
    auto* manager = services().window()->findChild<RecoveryManager*>();
    auto timer = [manager] { if (manager) manager->configureTimer(); };
    form.section(tr("Autosave and recovery"));
    form.check("recovery/enabled", tr("Keep automatic recovery snapshots"), true, [timer](bool) { timer(); });
    form.integer("recovery/minutes", tr("Every"), 2, 1, 30, tr(" minutes"), [timer](int) { timer(); });
    form.note(tr("Recovery keeps a full base at each save and stores changed operations and new geometry between saves. Unchanged documents are skipped. Recovery preserves sketch drafts and opens with no active tool; unfinished features are cancelled. Your file is never overwritten."));
    if (manager) form.button(tr("Recover documents…"), [manager] { manager->offerRecovery(); }, "recovery/recover");
    form.finish();
    return page;
  }

  QWidget* versionControl() {
    auto* page = new QWidget;
    preferences::Form form(page);
    form.section(tr("Merging"), tr("OPAD files merge line by line with OPAD's record-aware merge driver. Add this line to the repository's .gitattributes:"));
    const QString attribute = "*.opad text eol=lf merge=opad";
    QLabel* line = form.note(attribute);
    line->setObjectName("vcs/attributes");
    line->setTextInteractionFlags(Qt::TextSelectableByMouse);
    line->setFont(QFont("Consolas"));
    form.button(tr("Copy"), [attribute] { QApplication::clipboard()->setText(attribute + '\n'); }, "vcs/copyAttributes");
    form.note(tr("Then register the driver as the README's Git section shows (git config merge.opad.driver ...)."));
    form.section(tr("New repositories"));
    form.text(gitagent::kInitialBranchKey, tr("Initial branch"), QStringLiteral("main"));
    form.check(gitagent::kReadmeKey, tr("Keep a README.md with a preview picture of each design"), true);
    form.note(tr("Written when a repository is set up and at each commit of a design: its name, a picture redrawn only when the design looks different, and what it holds. Your own text outside OPAD's blocks stays as it is."));
    form.button(tr("README layout…"), [this] { editReadmeTemplate(services().window()); }, gitagent::kReadmeTemplateKey);
    // Branch protection (GitAgent.hpp): AI agents' git tools are refused, the Version control panel asks you first.
    form.section(tr("Branch protection"), tr("Protected branches keep AI agents' changes off them: an agent's git tools are refused there and the agent is told to work on a branch "
                                              "of its own. The Version control panel asks you before doing the same. Force pushes, resets and other destructive operations are "
                                              "never offered to agents."));
    form.text(gitagent::kBranchesKey, tr("Protected branches"), gitagent::defaultBranches())->setPlaceholderText(tr("main, master, release/*"));
    form.check(gitagent::kCommitsKey, tr("Refuse commits to a protected branch"), true);
    form.check(gitagent::kMergesKey, tr("Refuse merges into a protected branch"), true);
    form.check(gitagent::kPushesKey, tr("Refuse pushes of a protected branch"), false);
    form.note(tr("Names are separated by commas or spaces; * matches any run of characters. A fast-forward pull of a branch's own remote branch is not a merge into it. "
                 "opad-cli's MCP server reads these settings too."));
    form.finish();
    return page;
  }

  QWidget* keyboard() {
    auto* page = new QWidget;
    preferences::Form form(page);
    form.section(tr("Navigation"), tr("Which mouse buttons orbit, pan and zoom, as in the program you are used to."));
    auto* group = new QButtonGroup(page);
    for (const char* id : {"nav.fusion", "nav.solidworks", "nav.onshape", "nav.blender"}) {
      QAction* a = action(id);
      if (!a) continue;
      auto* radio = new QRadioButton(QString(a->text()).remove('&'));
      radio->setObjectName(id);
      radio->setChecked(a->isChecked());
      group->addButton(radio);
      form.row(QString(), radio);
      QObject::connect(radio, &QRadioButton::toggled, a, [a](bool on) { if (on && !a->isChecked()) a->trigger(); });
      QObject::connect(a, &QAction::toggled, radio, [radio](bool on) { if (on) radio->setChecked(true); });
    }
    // A wheel or a trackpad (ScrollInput.hpp). Never chosen, the row shows the platform's assumption (a wheel on Windows
    // and Linux, Automatic on macOS), which the first scroll's card asks about.
    form.choice("view/scrollInput", tr("Scroll wheel / trackpad"), {tr("Automatic"), tr("Mouse wheel zooms"), tr("Trackpad pans")},
                int(services().viewport()->scrollInput()), [this](int mode) {
                  services().viewport()->setScrollInput(mode);
                  closeScrollQuestion();
                });
    form.note(tr("Mouse wheel zooms: every scroll zooms at the pointer. Trackpad pans: every scroll pans, Shift with it orbits, and a pinch or Ctrl "
                 "with it zooms. Automatic guesses from each scroll (for people who switch between a mouse and a trackpad). Until you choose, "
                 "Windows and Linux take every scroll for a mouse wheel and the first one asks; macOS uses Automatic."));
    if (QAction* cube = action("view.cubeEdgesCorners")) form.option(cube, QString(cube->text()).remove('&'));
    form.section(tr("Selection"));
    form.option(action("select.through"), tr("Select through objects"));
    form.section(tr("Keyboard"));
    form.button(tr("Keyboard shortcuts…"), [this] { action("tools.shortcuts")->trigger(); }, "keyboard/shortcuts");
    if (QAction* sheet = action("help.shortcuts")) form.button(tr("Shortcuts cheat sheet"), [sheet] { sheet->trigger(); }, "keyboard/sheet");
    form.finish();
    return page;
  }

  static QWidget* ai(QWidget* window) {
    auto* page = new QWidget;
    preferences::Form form(page);
    auto* agent = window->findChild<AgentBridge*>();
    form.section(tr("AI assistants"), tr("An AI app on this computer (Claude Code, Claude Desktop, Codex…) can look at the open design and, if you allow it, change it."));
    QCheckBox* enabled = form.check("agent/enabled", tr("Let AI assistants see your designs"), false);
    QCheckBox* edit = form.check("agent/edit", tr("…and change them (each change can be undone)"), false);
    form.check("agent/announce", tr("Tell me when an AI assistant connects"), true);
    auto apply = [agent, enabled, edit] { if (agent) agent->setAccess(enabled->isChecked(), enabled->isChecked() && edit->isChecked()); };
    QObject::connect(enabled, &QCheckBox::toggled, page, apply);
    QObject::connect(edit, &QCheckBox::toggled, page, [enabled, apply](bool on) {
      if (on && !enabled->isChecked()) enabled->setChecked(true);  // changes need seeing
      else apply();
    });
    if (agent) {
      form.button(tr("Connect an AI assistant…"), [agent] { agent->settings(0); }, "agent/setup");
      form.button(tr("Show AI activity"), [agent] { agent->showActivity(); }, "agent/activity");
    }
    form.finish();
    return page;
  }
};

OPAD_AREA(PreferencesArea)
