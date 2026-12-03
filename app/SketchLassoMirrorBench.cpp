// OPAD_BENCH_SKETCH_LASSO=<prefix> (tools/bench_cases/sketch.py, case sketch-lasso): the selection window's shapes and the
// mirror's outcomes.
//  - Selection window = Lasso (the panel's choice, remembered): a drag on nothing in Select draws the freehand path (closed
//    back to its start, the path growing while the pointer moves). Dragged rightwards first it selects what lies wholly
//    inside: the line it surrounds, not the circle it cuts, not a point inside its box but outside its L shape. Leftwards
//    first it selects what it touches: the circle it cuts.
//  - A box seen from below (the sketch's u axis runs to the left on screen): a drag rightwards in sketch coordinates is
//    leftwards on screen, so it is a crossing window (the old rule, read in u, made it a window).
//  - Mirror's Result (the panel's choice, remembered): Copy, kept symmetric adds the copy, the axis line and Symmetric
//    constraints; Plain copy adds the copy alone, no constraint; Flip the original moves the line itself, and the free point
//    held rigid with it goes along (rigid_closure), no curve or constraint added. Each closes the tool (one-shot).
#include <QApplication>
#include <QComboBox>
#include <QSettings>
#include <QTimer>
#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>

#include "Jobs.hpp"
#include "SketchEditor.hpp"

using namespace opad::design;

void SketchEditor::benchLassoMirror() {
  QWidget* window = m_viewport->window();
  auto ok = std::make_shared<bool>(true);
  auto check = [ok](bool pass, const QString& what) {
    trace::log(QString("bench: sketch lasso: %1 %2").arg(what, pass ? "PASS" : "FAIL"));
    *ok = *ok && pass;
  };
  auto selected = [this](int id) { return std::find(m_sel.begin(), m_sel.end(), id) != m_sel.end(); };
  auto count = [this](SkConstraint::Type type) {
    return std::count_if(m_sk.constraints.begin(), m_sk.constraints.end(), [type](const SkConstraint& c) { return c.type == type; });
  };
  // A drag through the view's own handlers, in sketch coordinates: press, the path, release at its last point.
  auto drag = [this](const std::vector<std::pair<double, double>>& path, const std::function<void()>& during = {}) {
    sketchMove(path.front().first, path.front().second, Qt::NoModifier, false);
    sketchPress(path.front().first, path.front().second, Qt::NoModifier);
    for (size_t i = 1; i < path.size(); ++i) {  // in small steps, as a hand moves
      const auto [ax, ay] = path[i - 1];
      const auto [bx, by] = path[i];
      for (int k = 1; k <= 10; ++k) sketchMove(ax + (bx - ax) * k / 10, ay + (by - ay) * k / 10, Qt::NoModifier, true);
    }
    if (during) during();
    sketchRelease(path.back().first, path.back().second, Qt::NoModifier);
  };
  auto combo = [window](const char* name) { return window->findChild<QComboBox*>(name); };

  QSettings().remove("sketch/selectShape");  // the defaults: a box, a symmetric copy
  QSettings().remove("sketch/mirrorResult");
  // The sketch: a line L1 from (-20, 0) to (-10, 0), a free point P inside the lasso's box but outside its L shape, a circle
  // at (0, 10) r 3, a line L2 lower right, a vertical construction line A on x = 0 (the picked mirror line), a free point Q
  // held rigid with L1.
  begin_change();
  const int l1 = m_sk.add_line(m_sk.add_point(-20, 0), m_sk.add_point(-10, 0));
  const int p = m_sk.add_point(-15, 6);
  const int circle = m_sk.add_circle(m_sk.add_point(0, 10), 3);
  const int l2 = m_sk.add_line(m_sk.add_point(10, -10), m_sk.add_point(20, -10));
  const int axis = m_sk.add_line(m_sk.add_point(0, -30), m_sk.add_point(0, 30), true);
  const int q = m_sk.add_point(-15, -5);
  m_sk.add_constraint(SkConstraint::Type::Rigid, {l1, q});
  check(end_change(QStringLiteral("Lasso bench")), "the sketch is made");
  m_viewport->setGridSnap(false);
  fitSketch();
  QApplication::setActiveWindow(window);
  setTool("select");

  QTimer::singleShot(500, this, [=, this] {  // the geometry index ready for picking
    // The panel's choice (Select shows it).
    QComboBox* shape = combo("sketchOption-selectShape");
    check(shape && shape->count() == 2, "Select's panel offers the selection window's shape");
    if (!shape) return QCoreApplication::exit(2);
    shape->setCurrentIndex(shape->findData("lasso"));
    check(selectShape() == "lasso" && QSettings().value("sketch/selectShape").toString() == "lasso", "Lasso chosen and remembered");

    // Window lasso, rightwards first: an L round L1; P lies in its box, not in it; the circle is cut by it.
    const std::vector<std::pair<double, double>> ell{{-25, -3}, {-5, -3}, {-5, 12}, {-1, 12}, {-1, 15}, {-8, 15}, {-8, 2}, {-25, 2}, {-25, -2.5}};
    m_sel.clear();
    drag(ell, [&] {
      check(lassoing() && m_lassoPath.size() > 20 && !windowCrossing(), QString("while dragged: a lasso of %1 points, a window").arg(m_lassoPath.size()));
    });
    check(!lassoing(), "released: the lasso is gone");
    check(selected(l1) && !selected(p) && !selected(circle) && !selected(l2) && !selected(axis),
          "a window lasso takes the line wholly inside, not the point outside its L nor the circle it cuts");

    // Crossing lasso, leftwards first: an L round L1 again, its corner now cutting the circle's rim.
    const std::vector<std::pair<double, double>> back{{-4, 13.5}, {-9, 13.5}, {-9, 2}, {-25, 2}, {-25, -3}, {-5, -3}, {-5, 11}, {-2, 11}, {-2, 13}};
    m_sel.clear();
    drag(back, [&] { check(lassoing() && windowCrossing(), "dragged leftwards first: a crossing lasso"); });
    check(selected(l1) && selected(circle) && !selected(p) && !selected(l2), "a crossing lasso takes the curves it touches: the line and the circle");

    // A box seen from below: rightwards in u is leftwards on screen, a crossing window.
    shape->setCurrentIndex(shape->findData("box"));
    opad::Frame below = m_frame;  // the camera on the sketch's back, its u axis to the left
    for (int i = 0; i < 3; ++i) below.x[i] = -below.x[i];
    m_viewport->lookAt(below, false, false);
    m_viewport->benchRedraw();
    double rx = 0, ry = 0, ux = 0, uy = 0;
    pixelAxes(rx, ry, ux, uy);
    check(rx < 0, QString("seen from below the sketch's u runs to the left on screen (%1)").arg(rx));
    m_sel.clear();
    drag({{-25, -3}, {-15, 3}}, [&] { check(!lassoing() && windowCrossing(), "a box dragged rightwards in u, leftwards on screen, is a crossing window"); });
    check(selected(l1) && !selected(circle), "the crossing box takes the line it cuts");
    fitSketch();
    m_viewport->benchRedraw();
    m_sel.clear();
    drag({{-25, -3}, {-15, 3}}, [&] { check(!windowCrossing(), "seen from above the same drag is a window"); });
    check(!selected(l1), "the window box does not take the line it cuts");

    // Mirror's outcomes.
    struct Counts { size_t entities, constraints; long symmetric; };
    auto counts = [this, count] { return Counts{m_sk.entities.size(), m_sk.constraints.size(), count(SkConstraint::Type::Symmetric)}; };
    auto x0 = [this, l1] { const SkEntity* e = m_sk.entity(l1); return e ? m_sk.point(e->p[0])->x : 0.0; };
    auto mirror = [this, combo, check, l1, axis](const char* result, bool picked) {
      m_sel = {l1};
      setTool("mirror");
      QComboBox* outcome = combo("sketchOption-mirrorResult");
      check(outcome && outcome->count() == 3, QString("Mirror's panel offers three results (%1)").arg(result));
      if (outcome) outcome->setCurrentIndex(outcome->findData(result));
      if (picked) {
        m_picked = {axis};
        m_options["mirrorAxis"] = "picked";
        m_options["mirrorStage"] = "axis";
      } else m_options["mirrorAxis"] = "y";
      applyTool();
    };
    auto before = std::make_shared<Counts>(counts());
    mirror("symmetric", false);
    check(mirrorResult() == MirrorResult::Symmetric, "Result: a copy kept symmetric (the default)");

    auto phase = std::make_shared<int>(0), ticks = std::make_shared<int>(0);
    auto* timer = new QTimer(this);
    timer->setInterval(50);
    connect(timer, &QTimer::timeout, this, [=, this] {
      if (++*ticks > 400) {
        check(false, QString("phase %1 in time").arg(*phase));
        timer->stop();
        return QCoreApplication::exit(2);
      }
      if (m_editJob || m_toolPreviewTimer.isActive()) return;
      const Counts now = counts();
      switch ((*phase)++) {
        case 0:
          check(now.entities == before->entities + 2 && now.symmetric == before->symmetric + 2 && std::abs(x0() + 20) < 1e-9,
                QString("symmetric: the copy and its axis line added, %1 Symmetric constraints, the original kept").arg(now.symmetric - before->symmetric));
          check(m_tool == "select", "Mirror closes after Apply");
          undo();
          *before = counts();
          mirror("copy", false);
          break;
        case 1:
          check(now.entities == before->entities + 1 && now.constraints == before->constraints && std::abs(x0() + 20) < 1e-9,
                QString("plain copy: one curve added, no constraint (%1 -> %2)").arg(before->constraints).arg(now.constraints));
          check(mirrorResult() == MirrorResult::Copy && QSettings().value("sketch/mirrorResult").toString() == "copy", "Result: a plain copy, remembered");
          check(m_sk.entities.back().type == SkEntity::Type::Line && std::abs(m_sk.point(m_sk.entities.back().p[0])->x - 20) < 1e-9, "the copy lies mirrored about the Y axis");
          undo();
          *before = counts();
          mirror("flip", true);
          break;
        case 2: {
          const SkPoint* moved = m_sk.point(q);
          check(now.entities == before->entities && now.constraints == before->constraints && std::abs(x0() - 20) < 1e-9,
                QString("flip: the line itself mirrored about the picked line (x %1), nothing added").arg(x0()));
          check(moved && std::abs(moved->x - 15) < 1e-9 && std::abs(moved->y + 5) < 1e-9, "the point held rigid with it went along");
          check(m_solved.converged && m_tool == "select", "the sketch solves, Mirror closed");
          timer->stop();
          trace::log(QString("bench: sketch lasso: lasso and box windows, mirror's three outcomes %1").arg(*ok ? "PASS" : "FAIL"));
          QCoreApplication::exit(*ok ? 0 : 2);
          break;
        }
      }
    });
    timer->start();
  });
}
