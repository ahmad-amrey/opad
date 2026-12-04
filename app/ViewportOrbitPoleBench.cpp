// OPAD_BENCH_ORBITPOLE=1 (case orbit-pole in tools/bench_cases/viewer.py, any document): an orbit started from the Top or
// the Bottom view keeps the screen's heading. The orbit is a Z-up turntable, so straight down or up the view is tilted a hair
// off the pole as the drag starts (Viewport::tiltOffPole); from Bottom it used to be tilted the wrong way and the view spun
// half a turn at the first pixel. For Top and Bottom, in perspective and orthographic, the orbit gesture (as the navigation
// preset binds it) is pressed at the view's centre and dragged a few pixels sideways, then up: the camera's Up after each
// small drag stays within a few degrees of where it was (a flip turns it 180 degrees).
#include <QCoreApplication>
#include <QMouseEvent>

#include <Graphic3d_Camera.hxx>

#include <cmath>

#include "BenchRegistry.hpp"
#include "Viewport.hpp"
#include "Jobs.hpp"
#include "MainWindow.hpp"

bool Viewport::benchOrbitPole() {
  bool all = true;
  auto require = [&all](bool ok, const QString& what) {
    trace::log(QString("bench: orbit-pole: %1 %2").arg(what, ok ? "PASS" : "FAIL"));
    all = all && ok;
    return ok;
  };
  if (!require(m_initialised && !m_twoDimensional, "the 3D view is ready")) return false;
  // The orbit gesture as the preset binds it: its button and modifiers (one without Meta).
  Qt::MouseButton button = Qt::NoButton;
  Qt::KeyboardModifiers modifiers;
  for (NCollection_DataMap<unsigned int, AIS_MouseGesture>::Iterator it(ChangeMouseGestureMap()); it.More(); it.Next()) {
    const unsigned int k = it.Key();
    if (it.Value() != AIS_MouseGesture_RotateOrbit || (k & Aspect_VKeyFlags_META)) continue;
    const Qt::MouseButton b = (k & Aspect_VKeyMouse_LeftButton) ? Qt::LeftButton : (k & Aspect_VKeyMouse_MiddleButton) ? Qt::MiddleButton : (k & Aspect_VKeyMouse_RightButton) ? Qt::RightButton : Qt::NoButton;
    if (b == Qt::NoButton) continue;
    Qt::KeyboardModifiers m;
    if (k & Aspect_VKeyFlags_SHIFT) m |= Qt::ShiftModifier;
    if (k & Aspect_VKeyFlags_CTRL) m |= Qt::ControlModifier;
    if (k & Aspect_VKeyFlags_ALT) m |= Qt::AltModifier;
    if (button == Qt::NoButton || m == Qt::NoModifier) button = b, modifiers = m;  // a plain button first
  }
  if (!require(button != Qt::NoButton, "the navigation preset binds an orbit gesture")) return false;
  auto send = [&](QEvent::Type type, const QPointF& at, Qt::MouseButtons buttons) {
    QMouseEvent e(type, at, mapToGlobal(at), type == QEvent::MouseMove ? Qt::NoButton : button, buttons, modifiers);
    QCoreApplication::sendEvent(this, &e);
    paintEvent(nullptr);  // a hidden window never paints: the frame's flush applies the queued rotation
    m_view->Redraw();
  };
  auto angle = [](const gp_Dir& a, const gp_Dir& b) { return a.Angle(b) * 180 / M_PI; };
  const bool ortho = isOrthographic();
  m_needFit = false;
  for (const bool perspective : {true, false})
    for (const QString view : {QString("top"), QString("bottom")}) {
      setOrthographic(!perspective);
      standardView(view, false);
      m_view->Redraw();
      const QString name = QString("%1, %2").arg(view, perspective ? "perspective" : "orthographic");
      const gp_Dir up0 = m_view->Camera()->Up(), dir0 = m_view->Camera()->Direction();
      if (!require(std::abs(dir0.Z()) > 1 - 1e-8, name + ": the view looks straight " + (view == "top" ? "down" : "up"))) continue;
      const QPointF centre(width() / 2.0, height() / 2.0);
      send(QEvent::MouseButtonPress, centre, button);
      send(QEvent::MouseMove, centre + QPointF(3, 0), button);
      send(QEvent::MouseMove, centre + QPointF(6, 0), button);
      const gp_Dir up1 = m_view->Camera()->Up();
      send(QEvent::MouseMove, centre + QPointF(6, -4), button);
      const gp_Dir up2 = m_view->Camera()->Up();
      send(QEvent::MouseButtonRelease, centre + QPointF(6, -4), Qt::NoButton);
      const bool moved = !m_view->Camera()->Direction().IsEqual(dir0, 1e-9);
      require(moved, name + ": the drag orbits the view");
      require(angle(up0, up1) < 20 && angle(up0, up2) < 20,
              name + QString(": the screen's top keeps its heading (Up turned %1 deg sideways, %2 deg after the drag up)").arg(angle(up0, up1), 0, 'f', 2).arg(angle(up0, up2), 0, 'f', 2));
    }
  setOrthographic(ortho);
  standardView("iso", false);
  return all;
}

OPAD_BENCH(OPAD_BENCH_ORBITPOLE, orbitpole) {
  Viewport* v = w.m_viewport;
  const bool ok = v->benchOrbitPole();
  trace::log(QString("bench: orbit-pole: %1").arg(ok ? "PASS" : "FAIL"));
  QCoreApplication::exit(ok ? 0 : 2);
  return true;
}
