// OPAD_BENCH_FACEFILLET=<prefix> (case face-fillet in tools/bench_cases/design.py, a 30 x 20 x 10 box centred on the
// origin): Fillet and Chamfer take a face, which stands for its edges, and the preview of an existing body keeps its look.
//   - Fillet's edge input picks faces beside the edges (the Edges filter with every face pickable);
//   - a click on the box's top face picks the face; the preview rounds its four edges (four new round faces, less volume),
//     draws the box in its own colour and tints only those four faces; the camera has not moved;
//   - the radius typed bigger: the preview follows, still the box's own colour, the camera still where it was;
//   - Enter commits the fillet with the face as its input; the body has the four round faces;
//   - Chamfer started with the box's bottom face selected takes it as its first pick and previews its four edges bevelled.
// <prefix>.preview.png: the fillet's preview.
#include <QApplication>
#include <QKeyEvent>
#include <QTimer>

#include <BRepAdaptor_Surface.hxx>
#include <BRepGProp.hxx>
#include <GProp_GProps.hxx>
#include <TopExp.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopoDS.hxx>

#include <cmath>
#include <optional>

#include "BenchRegistry.hpp"
#include "DesignController.hpp"
#include "DesignPanels.hpp"
#include "MainWindow.hpp"
#include "opad/geometry.hpp"

OPAD_BENCH(OPAD_BENCH_FACEFILLET, facefillet) {
  struct State {
    size_t step = 0;
    int wait = 0;
    std::string box;
    int top = -1, bottom = -1;
    double volume = 0;
    opad::json camera;
  };
  auto st = std::make_shared<State>();
  for (const auto& f : w.m_doc->scene.features)
    for (const auto& body : f.result.value("bodies", opad::json::array()))
      if (f.kind == "box") st->box = body.value("id", "");
  if (st->box.empty()) {
    trace::log("bench: face-fillet FAIL: the document needs a box");
    QCoreApplication::exit(2);
    return true;
  }
  w.setWorkspace("design");
  DesignController* design = w.m_design;
  FeaturePanel* form = design->featurePanel();
  Viewport* view = w.m_viewport;
  MainWindow* win = &w;
  const QString prefix = value;
  auto require = [](bool ok, const std::string& why) {
    if (!ok) throw opad::Error(why);
  };
  auto pass = [](const QString& what) { trace::log("bench: face-fillet: " + what + " PASS"); };
  auto shape = [win, st] { return opad::node_world_shape(win->m_doc->doc, win->m_doc->scene, st->box); };
  auto volumeOf = [](const TopoDS_Shape& s) {
    GProp_GProps g;
    BRepGProp::VolumeProperties(s, g);
    return g.Mass();
  };
  auto faces = [](const TopoDS_Shape& s, GeomAbs_SurfaceType type) {
    int n = 0;
    TopTools_IndexedMapOfShape map;
    TopExp::MapShapes(s, TopAbs_FACE, map);
    for (int i = 1; i <= map.Extent(); ++i) n += BRepAdaptor_Surface(TopoDS::Face(map(i))).GetType() == type;
    return n;
  };
  auto preview = [design]() -> std::optional<TopoDS_Shape> {  // the planned body
    if (const auto plan = design->readyPreview())
      for (const auto& c : plan->changed)
        if (!c.removed && c.shape && !c.shape->IsNull()) return *c.shape;
    return std::nullopt;
  };
  // The planar face whose outward normal is `n` (an axis direction).
  auto faceFacing = [shape](const gp_Dir& n) {
    TopTools_IndexedMapOfShape map;
    TopExp::MapShapes(shape(), TopAbs_FACE, map);
    for (int i = 1; i <= map.Extent(); ++i) {
      const TopoDS_Face& f = TopoDS::Face(map(i));
      BRepAdaptor_Surface s(f);
      if (s.GetType() != GeomAbs_Plane) continue;
      gp_Dir d = s.Plane().Axis().Direction();
      if (f.Orientation() == TopAbs_REVERSED) d.Reverse();
      if (d.IsEqual(n, 1e-6)) return i - 1;
    }
    return -1;
  };
  auto boxColour = [win, st] {
    const opad::Node* n = win->m_doc->scene.node(st->box);
    return n ? QColor::fromRgbF(float(n->color[0]), float(n->color[1]), float(n->color[2])) : QColor();
  };
  auto alike = [](const QColor& a, const QColor& b) {  // through float and back
    return std::abs(a.redF() - b.redF()) < 0.01 && std::abs(a.greenF() - b.greenF()) < 0.01 && std::abs(a.blueF() - b.blueF()) < 0.01;
  };
  // The box drawn in its own colour, only the added faces tinted (`marked` of them).
  auto ownLook = [view, boxColour, alike](int marked) {
    const auto looks = view->previewLooks();
    const auto marks = view->previewMarks();
    return looks.size() == 1 && alike(looks[0].first, boxColour()) && !looks[0].second && marks.size() == 1 && marks[0].first == marked &&
           !alike(marks[0].second, boxColour());
  };
  auto keepCamera = [view, st] { st->camera = view->cameraJson(); };
  auto cameraKept = [view, st] { return view->cameraJson() == st->camera; };  // eye, target, up, scale: exactly
  auto planned = [design, form] {  // the preview on hand is the plan for what the form shows
    return design->readyPreview() && design->readyPreviewInputs() == form->inputs();
  };
  auto key = [view, win](int code) {
    QApplication::setActiveWindow(win);
    QWidget* to = QApplication::focusWidget();
    QKeyEvent press(QEvent::KeyPress, code, Qt::NoModifier);
    QApplication::sendEvent(to ? to : static_cast<QWidget*>(view), &press);
  };
  auto waitFor = [st](bool ok, const std::string& why) {
    if (ok) return st->wait = 0, true;
    if (++st->wait > 150) throw opad::Error(why);
    return false;
  };

  std::vector<std::function<bool()>> steps = {
      [=] {
        st->top = faceFacing(gp::DZ());
        st->bottom = faceFacing(-gp::DZ());
        st->volume = volumeOf(shape());
        require(st->top >= 0 && st->bottom >= 0, "the box's top and bottom faces are not found");
        view->standardView("iso");
        view->fitAll();
        design->startFeature("fillet");
        return true;
      },
      [=] {
        const bool ready = view->selectionFilter() == Viewport::SelFilter::Edge && view->edgeFaces() == Viewport::EdgeFaces::All && !view->filterSwitching();
        int x = 0, y = 0;
        const bool found = ready && view->benchPickPoint([st](const std::string& c, const opad::Ref& r) { return c.empty() && r.body == st->box && r.kind == opad::Ref::Kind::Face && r.index == st->top; }, x, y, false);
        if (!waitFor(found, ready ? "the box's top face is not pickable in Fillet's edge input" : "Fillet's edge input does not pick faces beside the edges")) return false;
        pass("Fillet's edge input picks faces beside the edges");
        keepCamera();
        view->benchClickAt(QPointF(x / view->displayScale(), y / view->displayScale()), Qt::NoModifier, true);
        return true;
      },
      [=] {
        const opad::json picks = form->picks("edges");
        const bool picked = picks.is_array() && picks.size() == 1 && picks[0].value("kind", "") == "face" && picks[0].value("index", -1) == st->top;
        if (!waitFor(picked && planned() && view->previewShown(), "a click on the top face did not pick it and preview the fillet")) return false;
        const auto body = preview();
        require(body && faces(*body, GeomAbs_Cylinder) == 4 && volumeOf(*body) < st->volume - 1e-3, "the preview does not round the top face's four edges");
        pass("a click on the top face picks it; the preview rounds its four edges");
        require(ownLook(4), "the preview does not draw the box in its own colour with only the four round faces tinted");
        pass("the preview draws the box in its own colour and tints only the four round faces");
        require(cameraKept(), "the preview moved the camera");
        pass("the preview leaves the camera where it was");
        if (!prefix.isEmpty()) view->grabImage().save(prefix + ".preview.png");
        form->setValue("radius", "3 mm");
        return true;
      },
      [=] {
        if (!waitFor(planned() && form->inputs().value("radius", "") == "3 mm", "the bigger radius was not previewed")) return false;
        const auto body = preview();
        require(body && faces(*body, GeomAbs_Cylinder) == 4, "the preview of R3 does not round the four edges");
        require(ownLook(4) && cameraKept(), "the updated preview changed the box's colour or moved the camera");
        pass("the radius typed bigger: the preview follows in the box's own colour, the camera still where it was");
        view->setFocus();
        key(Qt::Key_Return);
        return true;
      },
      [=] {
        if (!waitFor(!design->featureActive() && !win->m_doc->scene.features.empty() && win->m_doc->scene.features.back().kind == "fillet", "Enter did not commit the fillet")) return false;
        const opad::json edges = win->m_doc->scene.features.back().inputs.value("edges", opad::json());
        require(edges.is_array() && edges.size() == 1 && edges[0].value("kind", "") == "face", "the committed fillet's input is not the face");
        require(faces(shape(), GeomAbs_Cylinder) == 4 && view->previewBodyCount() == 0 && view->previewMarks().empty() && cameraKept(), "the committed body does not have the four round faces");
        pass("Enter commits the fillet with the face as its input");
        // Chamfer with the bottom face selected first (Faces filter): the face is its first pick.
        st->bottom = faceFacing(-gp::DZ());
        st->volume = volumeOf(shape());
        view->setSelectionFilter(Viewport::SelFilter::Face);
        return true;
      },
      [=] {
        if (!waitFor(!view->filterSwitching() && view->selectionFilter() == Viewport::SelFilter::Face, "the Faces filter did not apply")) return false;
        opad::Ref r;
        r.body = st->box;
        r.kind = opad::Ref::Kind::Face;
        r.index = st->bottom;
        view->selectRefs({r});
        design->startFeature("chamfer");
        return true;
      },
      [=] {
        const opad::json picks = form->picks("edges");
        const bool picked = picks.is_array() && picks.size() == 1 && picks[0].value("kind", "") == "face";
        if (!waitFor(picked && planned() && view->previewShown(), "Chamfer did not take the selected bottom face as its first pick")) return false;
        const auto body = preview();
        require(body && volumeOf(*body) < st->volume - 1e-3 && ownLook(4), "the chamfer's preview does not bevel the bottom face's edges in the box's own look");
        pass("Chamfer takes the selected face as its first pick and previews its edges bevelled");
        design->escape();
        return true;
      },
  };
  auto* timer = new QTimer(&w);
  timer->setInterval(60);
  QObject::connect(timer, &QTimer::timeout, &w, [st, steps, timer] {
    try {
      if (st->step < steps.size()) {
        if (steps[st->step]()) ++st->step;
        return;
      }
      timer->stop();
      trace::log("bench: face-fillet: PASS");
      QCoreApplication::exit(0);
    } catch (const std::exception& e) {
      timer->stop();
      trace::log(QString("bench: face-fillet: %1 FAIL").arg(QString::fromUtf8(e.what())));
      QCoreApplication::exit(2);
    }
  });
  timer->start();
  return true;
}
