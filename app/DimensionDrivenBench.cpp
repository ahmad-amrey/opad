// OPAD_BENCH_DIMDRIVEN=1 on an empty document (tools/bench_cases/sketch.py, case feature-dimdriven): a feature value that
// names a sketch dimension by its document-wide name. A 40 x 20 rectangle's dimensions are d1 and d2; Extrude's distance
// typed as "d2 / 2" in its panel previews and commits a 10 mm plate; a name no dimension has ("d9") is refused in the
// panel's status in words; the sketch's d2 set to 30 mm regenerates the plate to 15 mm; a parameter "d1 / 4" is 10 mm.
#include <Bnd_Box.hxx>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QPushButton>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <functional>

#include "AppDocument.hpp"
#include "BenchRegistry.hpp"
#include "DesignController.hpp"
#include "DesignPanels.hpp"
#include "Jobs.hpp"
#include "MainWindow.hpp"
#include "PanelFooter.hpp"
#include "Tracking.hpp"
#include "opad/geometry.hpp"

namespace {
bool until(const std::function<bool()>& done, int ms) {
  QElapsedTimer clock;
  clock.start();
  while (!done() && clock.elapsed() < ms) {
    QEventLoop loop;
    QTimer::singleShot(20, &loop, &QEventLoop::quit);
    loop.exec();
  }
  return done();
}

opad::json rectangle(double width, double height) {
  using opad::json;
  const double corners[4][2] = {{0, 0}, {width, 0}, {width, height}, {0, height}};
  json points = json::array(), lines = json::array();
  for (int i = 0; i < 4; ++i) {
    points.push_back({{"id", i + 1}, {"x", corners[i][0]}, {"y", corners[i][1]}});
    lines.push_back({{"id", 101 + i}, {"type", "line"}, {"p", {i + 1, (i + 1) % 4 + 1}}});
  }
  const json constraints = json::array({{{"id", 201}, {"type", "horizontal"}, {"refs", {101}}}, {{"id", 202}, {"type", "horizontal"}, {"refs", {103}}},
                                        {{"id", 203}, {"type", "vertical"}, {"refs", {102}}}, {{"id", 204}, {"type", "vertical"}, {"refs", {104}}},
                                        {{"id", 205}, {"type", "fix"}, {"refs", {1}}}, {{"id", 206}, {"type", "distance"}, {"refs", {101}}, {"value", width}},
                                        {{"id", 207}, {"type", "distance"}, {"refs", {102}}, {"value", height}}});
  return {{"points", points}, {"entities", lines}, {"constraints", constraints}};
}
}  // namespace

OPAD_BENCH(OPAD_BENCH_DIMDRIVEN, dimensionDriven) {
  bool all = true;
  auto require = [&all](bool ok, const QString& what) {
    trace::log(QString("bench: dimension driven: %1 %2").arg(what, ok ? "PASS" : "FAIL"));
    all = all && ok;
  };
  w.setWorkspace("design");
  AppDocument* doc = w.m_doc;
  DesignController* design = w.m_design;
  FeaturePanel* form = design->featurePanel();
  auto settle = [&] { until([&] { return !design->previewing() && !doc->designBusy && !w.m_jobs->busy(); }, 30000); };
  auto height = [&]() -> double {
    const auto bodies = doc->scene.all_bodies();
    if (bodies.empty()) return 0;
    double x0, y0, z0, x1, y1, z1;
    opad::node_tight_bbox(doc->doc, doc->scene, bodies.back()).Get(x0, y0, z0, x1, y1, z1);
    return z1 - z0;
  };
  auto finish = [&] {
    trace::log(QString("bench: dimension driven: a feature value names a sketch dimension %1").arg(all ? "PASS" : "FAIL"));
    QCoreApplication::exit(all ? 0 : 2);
    return true;
  };

  std::string sketch;
  try {
    const opad::json made = doc->run("sketch", {{"name", "Plate"}, {"plane", {{"base", "xy"}}}, {"geometry", rectangle(40, 20)}});
    sketch = made.value("sketch_id", std::string());
    const opad::json names = made.value("dimension_names", opad::json::object());
    require(names.value("206", "") == "d1" && names.value("207", "") == "d2", "the sketch's dimensions are d1 and d2: " + QString::fromStdString(names.dump()));
  } catch (const std::exception& e) {
    require(false, QString("the sketch is made: %1").arg(e.what()));
    return finish();
  }

  design->startFeature("extrude");
  settle();
  form->setPicks("profiles", opad::json::array({{{"sketch", sketch}, {"at", {5, 5}}}}));
  form->setValue("distance", "d9");
  settle();
  require(form->statusText().contains("d9"), "a name no dimension has is refused in words: " + form->statusText());
  form->setValue("distance", "d2 / 2");
  settle();
  require(!form->statusText().contains("d2") && !form->statusText().contains("d9"), "d2 / 2 previews: " + form->statusText());
  const size_t features = doc->scene.features.size();
  form->footer()->primary()->click();
  require(until([&] { return !doc->designBusy && doc->scene.features.size() > features; }, 30000), "OK commits the extrude");
  settle();
  require(doc->scene.features.back().inputs.value("distance", std::string()) == "d2 / 2", "the feature keeps the expression");
  require(std::abs(height() - 10) < 1e-3, QString("the plate is d2 / 2 = 10 mm (%1 mm)").arg(height()));

  try {
    opad::json geometry = rectangle(40, 30);
    for (auto& c : geometry["constraints"])
      if (c["id"] == 206) c["num"] = 1;
      else if (c["id"] == 207) c["num"] = 2;
    doc->run("sketch_edit", {{"target", sketch}, {"geometry", geometry}});
    settle();
    require(std::abs(height() - 15) < 1e-3, QString("d2 set to 30 mm: the plate follows to 15 mm (%1 mm)").arg(height()));
    doc->run("param", {{"name", "quarter"}, {"expr", "d1 / 4"}});
    const auto& params = doc->scene.params;
    const auto quarter = std::find_if(params.begin(), params.end(), [](const opad::Param& p) { return p.name == "quarter"; });
    require(quarter != params.end() && quarter->error.empty() && std::abs(quarter->value - 10) < 1e-9,
            "a parameter d1 / 4 is 10 mm: " + (quarter != params.end() ? QString::fromStdString(quarter->shown + " " + quarter->error) : QString("none")));
  } catch (const std::exception& e) {
    require(false, QString("the sketch edit and the parameter: %1").arg(e.what()));
  }
  return finish();
}
