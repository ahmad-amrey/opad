// OPAD_BENCH_SKETCH_DISPLAY=<prefix> (tools/bench_cases/sketch.py, case sketch-display): how the scene's sketches are drawn
// around sketch mode (Viewport::syncSketches, sketchLook, restyleSketches).
//  - Two sketches; the second has a construction line. Outside sketch mode both are drawn in the sketch blue, and the
//    construction line is its own dashed line array (in the same colour), apart from the solid curves; picking keeps the
//    whole sketch (every line still in `boundaries`, the object pickable).
//  - Editing the second sketch draws the first in Tokens::sketchMuted (restyled in place, still displayed); the edited one
//    is the editor's, not a scene wire.
//  - Leaving sketch mode brings the first back to the sketch blue and draws the second again with its dashed construction.
// <prefix>.muted.png: the view in sketch mode, <prefix>.after.png: after it.
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QImage>
#include <QTimer>

#include <cmath>
#include <functional>
#include <memory>

#include "BenchRegistry.hpp"
#include "DesignController.hpp"
#include "MainWindow.hpp"
#include "SketchEditor.hpp"
#include "opad/design/feature.hpp"
#include "opad/design/sketch.hpp"

namespace {
void pollUntil(QObject* context, std::function<bool()> done, int ms, std::function<void(bool)> then) {
  auto* timer = new QTimer(context);
  auto clock = std::make_shared<QElapsedTimer>();
  clock->start();
  QObject::connect(timer, &QTimer::timeout, context, [timer, clock, done, ms, then] {
    const bool ok = done();
    if (!ok && clock->elapsed() < ms) return;
    timer->stop();
    timer->deleteLater();
    then(ok);
  });
  timer->start(50);
}

bool sameColour(const opad::json& rgb, const QColor& c) {
  if (!rgb.is_array() || rgb.size() != 3) return false;
  const double want[3] = {c.redF(), c.greenF(), c.blueF()};
  for (int i = 0; i < 3; ++i)
    if (std::abs(rgb[i].get<double>() - want[i]) > 2e-3) return false;
  return true;
}

QString dump(const opad::json& state) { return QString::fromStdString(state.dump()); }
}  // namespace

OPAD_BENCH(OPAD_BENCH_SKETCH_DISPLAY, sketch_display) {
  auto all = std::make_shared<bool>(true);
  auto check = [all](bool ok, const QString& what) {
    trace::log(QString("bench: sketch display: %1 %2").arg(what, ok ? "PASS" : "FAIL"));
    *all = *all && ok;
  };
  auto finish = [all] { QCoreApplication::exit(*all ? 0 : 2); };
  Viewport* v = w.m_viewport;
  DesignController* design = w.m_design;
  AppDocument* doc = w.m_doc;
  if (!doc->hasDocument) doc->newDocument();

  using opad::design::Sketch;
  Sketch first, second;
  {
    const int a = first.add_point(5, 10), b = first.add_point(25, 10), c = first.add_point(25, 22);
    first.add_line(a, b);
    first.add_line(b, c);
  }
  {
    const int a = second.add_point(0, 0), b = second.add_point(30, 0), c = second.add_point(30, 30), d = second.add_point(0, 30);
    second.add_line(a, b);
    second.add_line(b, c);
    second.add_line(c, d);
    second.add_line(a, c, true);  // the diagonal, construction
  }
  design->applyOps({opad::design::make_sketch_op("Plain sketch", {{"base", "xy"}}, first.to_json()),
                    opad::design::make_sketch_op("Construction sketch", {{"base", "xy"}}, second.to_json())},
                   "bench sketches", [=, &w](bool ok, const QString& error) {
    const auto& sketches = doc->scene.sketches;
    check(ok && sketches.size() == 2, "two sketches made " + error);
    if (!ok || sketches.size() != 2) return finish();
    const std::string plain = sketches[0].id, dashed = sketches[1].id;
    auto drawn = [v](const std::string& id) { return !v->benchLookState(id).empty() && v->benchLookState(id).value("displayed", false); };
    pollUntil(&w, [=] { return drawn(plain) && drawn(dashed) && !v->looksPending(); }, 10000, [=, &w](bool shown) {
      check(shown, "both sketches drawn in the view");
      if (!shown) return finish();
      v->fitAll();
      const QColor sel = v->tokens().sel, muted = v->tokens().sketchMuted;
      check(muted != sel, "the muted token differs from the sketch blue");
      // Outside sketch mode: the sketch blue; the construction line dashed, apart from the solid curves.
      const auto p0 = v->benchLookState(plain), d0 = v->benchLookState(dashed);
      check(sameColour(p0["color"], sel) && sameColour(d0["color"], sel), "outside sketch mode both sketches are in the sketch blue: " + dump(p0["color"]) + " " + dump(d0["color"]));
      const auto& c0 = d0["construction"];
      check(c0.is_object() && c0.value("segments", 0) > 0 && c0.value("lineType", -1) == int(Aspect_TOL_DASH) && sameColour(c0["color"], sel),
            "the construction line is drawn dashed, in the sketch's colour: " + dump(c0));
      check(c0.is_object() && c0.value("solidSegments", 0) > 0 && c0.value("solidSegments", 0) + c0.value("segments", 0) == c0.value("allSegments", -1),
            "... apart from the solid curves, every line still kept for the hover and picking: " + dump(c0));
      check(p0["construction"].is_object() && p0["construction"].value("segments", -1) == 0, "a sketch without construction curves draws no dashed lines: " + dump(p0["construction"]));
      check(p0.value("activated", 0) > 0 && d0.value("activated", 0) > 0, "both sketches pickable");

      // Sketch mode on the second: the first steps back.
      design->editOp(dashed);
      pollUntil(&w, [=] { return design->sketch()->active() && v->sketching(); }, 10000, [=, &w](bool editing) {
        check(editing, "the construction sketch is open in the editor");
        if (!editing) return finish();
        const auto p1 = v->benchLookState(plain);
        check(p1.value("displayed", false) && sameColour(p1["color"], muted),
              "in sketch mode the other sketch is drawn muted: " + dump(p1["color"]));
        check(!v->drawsSketch(dashed), "the edited sketch is the editor's, not a scene wire");
        if (!value.isEmpty()) v->grabImage().save(value + ".muted.png");
        // Leaving: back to the sketch blue, the construction dashed again.
        design->cancelSketch();
        pollUntil(&w, [=] { return !design->sketch()->active() && !v->sketching() && drawn(dashed); }, 10000, [=](bool left) {
          check(left, "sketch mode left, the sketch drawn again");
          const auto p2 = v->benchLookState(plain), d2 = v->benchLookState(dashed);
          check(sameColour(p2["color"], sel), "leaving sketch mode brings the other sketch back to the sketch blue: " + dump(p2["color"]));
          const auto& c2 = d2["construction"];
          check(sameColour(d2["color"], sel) && c2.is_object() && c2.value("segments", 0) > 0 && c2.value("lineType", -1) == int(Aspect_TOL_DASH) && sameColour(c2["color"], sel),
                "... and the edited one is drawn again with its construction line dashed: " + dump(c2));
          check(p2.value("activated", 0) > 0 && d2.value("activated", 0) > 0, "both sketches pickable again");
          if (!value.isEmpty()) v->grabImage().save(value + ".after.png");
          finish();
        });
      });
    });
  });
  return true;
}
