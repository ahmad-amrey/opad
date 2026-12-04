// OPAD_BENCH_SKETCH_DIMNAMES=<prefix> (tools/bench_cases/sketch.py, case sketch-dimnames), through the view's own mouse and
// key events:
//  - With no box open, a dimension under the pointer or selected shows its name, muted, after its value (the pointer on
//    that name keeps the hover), its tip names it ("Distance dimension d3: 40 mm"); off it and unselected, the name goes.
//    The open box shows its own dimension's name at its left.
//  - A double-click on a dimension's value opens its box; while it is open every other dimension shows its name (d1, d2...: document-wide)
//    beside its value. A click on another dimension puts that name into the box at the caret (over the selected value),
//    the box stays open, typing goes on; Enter keeps it as an expression, the label then carries a small "fx" and the
//    names go.
//  - The dimension follows the one it names when that one changes, and so does its line.
//  - The same from a dimension just placed with the Dimension tool; a reference dimension's name is refused.
// Saves <prefix>.names.png (the box open, names shown) and <prefix>.fx.png (the fx markers).
#include <QApplication>
#include <QFontMetricsF>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QTimer>
#include <cmath>
#include <memory>

#include "Jobs.hpp"
#include "SketchEditor.hpp"
#include "Theme.hpp"

using namespace opad::design;

void SketchEditor::benchDimNames() {
  const QString prefix = qEnvironmentVariable("OPAD_BENCH_SKETCH_DIMNAMES");
  auto ok = std::make_shared<bool>(true);
  auto check = [ok](bool pass, const QString& what) {
    trace::log(QString("bench: sketch dim names: %1 %2").arg(what, pass ? "PASS" : "FAIL"));
    *ok = *ok && pass;
  };
  begin_change();
  const int bottom = m_sk.add_line(m_sk.add_point(0, 0), m_sk.add_point(40, 0));
  const int top = m_sk.add_line(m_sk.add_point(0, 30), m_sk.add_point(25, 30));
  const int lone = m_sk.add_line(m_sk.add_point(0, -30), m_sk.add_point(10, -30));
  const int side = m_sk.add_line(m_sk.add_point(60, 0), m_sk.add_point(60, 18));
  const int width = m_sk.add_constraint(SkConstraint::Type::Distance, {bottom}, 40);
  const int other = m_sk.add_constraint(SkConstraint::Type::Distance, {top}, 25);
  const int measured = m_sk.add_constraint(SkConstraint::Type::Distance, {side}, 18);
  if (SkConstraint* k = m_sk.constraint(width)) k->pos[0] = 20, k->pos[1] = -8;
  if (SkConstraint* k = m_sk.constraint(other)) k->pos[0] = 12, k->pos[1] = 22;
  if (SkConstraint* k = m_sk.constraint(measured)) k->pos[0] = 70, k->pos[1] = 9, k->reference = true;
  check(end_change(QStringLiteral("Dimension names bench")), "the sketch is made");
  fitSketch();
  auto at = [this](double u, double v) { return m_viewport->widgetPoint(m_frame.to_world(u, v)); };
  auto label = [this, at](int id) {
    double lu = 0, lv = 0;
    if (const SkConstraint* k = m_sk.constraint(id)) labelPosition(*k, lu, lv);
    return at(lu, lv);
  };
  auto mouse = [this](QEvent::Type type, const QPoint& p, Qt::MouseButton button, Qt::MouseButtons buttons) {
    QMouseEvent e(type, QPointF(p), QPointF(m_viewport->mapToGlobal(p)), button, buttons, Qt::NoModifier);
    QApplication::sendEvent(m_viewport, &e);
  };
  auto click = [mouse](const QPoint& p) {
    mouse(QEvent::MouseMove, p, Qt::NoButton, Qt::NoButton);
    mouse(QEvent::MouseButtonPress, p, Qt::LeftButton, Qt::LeftButton);
    mouse(QEvent::MouseButtonRelease, p, Qt::LeftButton, Qt::NoButton);
  };
  auto doubleClick = [mouse, click](const QPoint& p) {
    click(p);
    mouse(QEvent::MouseButtonDblClick, p, Qt::LeftButton, Qt::LeftButton);
    mouse(QEvent::MouseButtonRelease, p, Qt::LeftButton, Qt::NoButton);
  };
  auto type = [](const QString& text) {  // to whatever has the keyboard: the box, when it kept it
    for (const QChar ch : text) {
      QWidget* to = QApplication::focusWidget();
      if (!to) return;
      const int k = ch.isDigit() ? Qt::Key_0 + ch.digitValue() : ch == ' ' ? Qt::Key_Space : ch == '/' ? Qt::Key_Slash : ch == '*' ? Qt::Key_Asterisk : Qt::Key_unknown;
      QKeyEvent press(QEvent::KeyPress, k, Qt::NoModifier, QString(ch));
      QApplication::sendEvent(to, &press);
      QKeyEvent release(QEvent::KeyRelease, k, Qt::NoModifier, QString(ch));
      QApplication::sendEvent(to, &release);
    }
  };
  auto enter = [] {
    QWidget* to = QApplication::focusWidget();
    if (!to) return;
    QKeyEvent press(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(to, &press);
  };
  auto shows = [this](const QString& text) { return overlayTexts().contains(text); };
  auto length = [this](int line) {
    const SkEntity* e = m_sk.entity(line);
    const SkPoint *p = e ? m_sk.point(e->p[0]) : nullptr, *q = e ? m_sk.point(e->p[1]) : nullptr;
    return p && q ? std::hypot(q->x - p->x, q->y - p->y) : 0.0;
  };
  auto nameOf = [this](int id) { const SkConstraint* k = m_sk.constraint(id); return k ? dimensionName(*k) : QString(); };
  const QString widthName = nameOf(width), otherName = nameOf(other), measuredName = nameOf(measured);
  // Document-wide names, numbered as the dimensions are made (an empty document: d1, d2, d3), not the constraints' ids.
  check(widthName == "d1" && otherName == "d2" && measuredName == "d3", QString("the dimensions are d1, d2, d3 (%1, %2, %3)").arg(widthName, otherName, measuredName));
  QTimer::singleShot(400, this, [=, this] {  // the geometry index ready for picking
    QApplication::setActiveWindow(m_viewport->window());
    setTool("select");
    check(!shows(widthName) && !shows("fx"), "no names and no fx while no value box is open");

    // Hovered or selected: its name, muted; the tip names it too.
    const QPoint empty = at(45, 15);
    mouse(QEvent::MouseMove, label(width), Qt::NoButton, Qt::NoButton);
    check(m_hover.kind == Hit::Dimension && m_hover.id == width && shows(widthName) && !shows(otherName),
          QString("hovering a dimension's value shows its name (%1)").arg(overlayTexts().join(" | ")));
    const QString tipLine = constraintTip(width).split(QChar(10)).value(0);
    check(tipLine.contains(widthName), "its tip names it: " + tipLine);
    {
      QFont f(theme::ui().family());
      f.setPixelSize(13);
      const SkConstraint* k = m_sk.constraint(width);
      mouse(QEvent::MouseMove, label(width) + QPoint(int(QFontMetricsF(f).horizontalAdvance(k ? dimensionText(*k, false) : QString()) / 2) + 14, 0), Qt::NoButton, Qt::NoButton);
    }
    check(m_hover.kind == Hit::Dimension && m_hover.id == width && shows(widthName), "the pointer on the name keeps the hover and the name");
    mouse(QEvent::MouseMove, empty, Qt::NoButton, Qt::NoButton);
    check(m_hover.kind != Hit::Dimension && !shows(widthName), "off it, the name goes");
    click(label(other));
    mouse(QEvent::MouseMove, empty, Qt::NoButton, Qt::NoButton);
    check(selected() == std::vector<int>{other} && shows(otherName) && !shows(widthName), QString("a selected dimension keeps its name shown (%1)").arg(overlayTexts().join(" | ")));
    click(empty);
    check(selected().empty() && !shows(otherName), "unselected, it goes");

    doubleClick(label(other));
    const bool open = m_dimEdit && m_dimEdit->isVisible() && m_dimEditing == other;
    check(open, "a double-click on a dimension's value opens its box");
    {
      const QLabel* own = m_dimEdit ? m_dimEdit->findChild<QLabel*>("sketchDimensionName") : nullptr;
      check(own && own->isVisible() && own->text() == otherName, "the box shows its own dimension's name: " + (own ? own->text() : QString("none")));
    }
    check(shows(widthName) && shows(measuredName) && !shows(otherName), QString("the box open, the other dimensions show their names (%1)").arg(overlayTexts().join(" | ")));
    if (!prefix.isEmpty()) m_viewport->grabImage().save(prefix + ".names.png");
    click(label(width));
    check(m_dimEdit && m_dimEdit->isVisible() && m_dimEditing == other && m_dimEdit->text() == widthName,
          QString("a click on another dimension puts its name over the selected value, the box stays open (%1)").arg(m_dimEdit ? m_dimEdit->text() : "no box"));
    check(QApplication::focusWidget() == m_dimEdit, "the box keeps the keyboard");
    type(" / 2");
    check(m_dimEdit && m_dimEdit->text() == widthName + " / 2", "typing goes on after the name: " + (m_dimEdit ? m_dimEdit->text() : QString()));
    click(label(measured));
    check(m_dimEdit && m_dimEdit->text() == widthName + " / 2", "a reference dimension's name is refused: " + (m_dimEdit ? m_dimEdit->text() : QString()));
    QApplication::setActiveWindow(m_viewport->window());
    m_dimEdit->setFocus();
    m_dimEdit->end(false);
    enter();
    const SkConstraint* k = m_sk.constraint(other);
    check(k && QString::fromStdString(k->expr).contains(widthName) && std::fabs(k->value - 20) < 1e-6 && std::fabs(length(top) - 20) < 1e-6,
          QString("Enter keeps the expression (%1 = %2 mm, the line %3 mm)").arg(k ? QString::fromStdString(k->expr) : "none").arg(k ? k->value : 0).arg(length(top)));
    check(!(m_dimEdit && m_dimEdit->isVisible()) && !shows(widthName), "the box closed, the names go");
    check(overlayTexts().count("fx") == 1, QString("the expression's label carries a small fx (%1)").arg(overlayTexts().join(" | ")));
    if (!prefix.isEmpty()) m_viewport->grabImage().save(prefix + ".fx.png");

    // The dimension it names changes: it follows.
    doubleClick(label(width));
    if (m_dimEdit && m_dimEdit->isVisible() && m_dimEditing == width) {
      m_dimEdit->selectAll();
      type("60");
      enter();
    }
    k = m_sk.constraint(other);
    check(k && std::fabs(k->value - 30) < 1e-6 && std::fabs(length(top) - 30) < 1e-6 && std::fabs(length(bottom) - 60) < 1e-6,
          QString("the width set to 60 mm, the named one follows (%1 mm, its line %2 mm)").arg(k ? k->value : 0).arg(length(top)));

    // A dimension just placed: its box opens with the measured value selected, a click on another dimension names it.
    setTool("dimension");
    click(at(5, -30));
    click(at(5, -38));
    const int made = m_dimEditing;
    check(made && m_dimEdit && m_dimEdit->isVisible() && shows(widthName), "a dimension placed: its value box opens, the names show");
    {  // on the name drawn after the value, past the value's own hit box
      QFont f(theme::ui().family());
      f.setPixelSize(13);
      const SkConstraint* k = m_sk.constraint(width);
      click(label(width) + QPoint(int(QFontMetricsF(f).horizontalAdvance(k ? dimensionText(*k, false) : QString()) / 2) + 18, 0));
    }
    check(m_dimEdit && m_dimEdit->text() == widthName, "a click on another dimension's name names it in the new one's box: " + (m_dimEdit ? m_dimEdit->text() : QString()));
    if (m_dimEdit && m_dimEdit->isVisible()) {
      m_dimEdit->setFocus();
      enter();
    }
    const SkConstraint* placed = m_sk.constraint(made);
    check(placed && dimensionName(*placed) == "d4", "the placed dimension is the next name, d4: " + (placed ? dimensionName(*placed) : QString()));
    check(placed && placed->expr == widthName.toStdString() && std::fabs(placed->value - 60) < 1e-6 && std::fabs(length(lone) - 60) < 1e-6,
          QString("the placed dimension is driven by %1 (%2 mm, its line %3 mm)").arg(widthName).arg(placed ? placed->value : 0).arg(length(lone)));
    check(overlayTexts().count("fx") == 2, "two labels carry fx now");
    setTool("select");
    trace::log(QString("bench: sketch dim names: click-to-insert names and fx %1").arg(*ok ? "PASS" : "FAIL"));
    QCoreApplication::exit(*ok ? 0 : 2);
  });
}
