// Viewport, design side: sketches in the scene, pick candidates for feature inputs (sketch regions, points,
// planes, axes), feature previews, and the mouse/keyboard hand-over to the sketch editor.
#include "Viewport.hpp"
#include "SketchBackdrop.hpp"
#include <BRepBuilderAPI_MakePolygon.hxx>

#include <AIS_AnimationCamera.hxx>
#include <AIS_TextLabel.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepMesh_IncrementalMesh.hxx>
#include <BRepBndLib.hxx>
#include <BRep_Builder.hxx>
#include <Graphic3d_Camera.hxx>
#include <Prs3d_LineAspect.hxx>
#include <Prs3d_PointAspect.hxx>
#include <Prs3d_ShadingAspect.hxx>
#include <SelectMgr_Selection.hxx>
#include <SelectMgr_SensitiveEntity.hxx>
#include <Select3D_SensitiveEntity.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS.hxx>
#include <TopExp_Explorer.hxx>

#include <QKeyEvent>
#include <QMouseEvent>
#include <QNativeGestureEvent>
#include <QGestureEvent>
#include <QPinchGesture>
#include <QCursor>
#include <QSettings>

#include "Jobs.hpp"
#include "Motion.hpp"
#include "ViewOverlay.hpp"
#include "opad/geometry.hpp"
#include "opad/design/sketch.hpp"
#include "opad/design/sketch_geom.hpp"
#include <algorithm>
#include <functional>
#include <unordered_map>

namespace {
Quantity_Color occ(const QColor& c) { return Quantity_Color(c.redF(), c.greenF(), c.blueF(), Quantity_TOC_sRGB); }

// A sketch's curves for its wire: every edge as sketch_edges(sk, frame, true) lists them (a pick names an edge by that
// ordinal, as node_world_shape counts it), then its points; `construction` holds the ordinals of construction curves.
struct SketchCurves {
  TopoDS_Compound shape;
  std::vector<int> construction;
  bool any = false;
};
SketchCurves sketchCurves(const opad::design::Sketch& sk, const opad::Frame& frame, const std::function<bool()>& cancelled = {}) {
  SketchCurves out;
  BRep_Builder b;
  b.MakeCompound(out.shape);
  int ordinal = 0;
  for (const auto& e : sk.entities) {
    if (cancelled && cancelled()) return out;
    const TopoDS_Edge edge = opad::design::entity_edge(sk, e, frame);
    if (edge.IsNull()) continue;
    if (e.construction) out.construction.push_back(ordinal);
    ++ordinal;
    b.Add(out.shape, edge);
    out.any = true;
  }
  for (const auto& e : sk.entities)
    if (e.type == opad::design::SkEntity::Type::Point)
      if (const auto* p = sk.point(e.p.empty() ? 0 : e.p[0])) {
        const opad::Vec3 w = frame.to_world(p->x, p->y);
        b.Add(out.shape, BRepBuilderAPI_MakeVertex(gp_Pnt(w[0], w[1], w[2])).Vertex());
        out.any = true;
      }
  return out;
}

// Construction curves drawn dashed (BodyPrs::solidLines / dashedLines) from the per-edge samples a line-only body keeps;
// `boundaries` stays whole for the hover and the glows. Nothing to split: drawn as before.
void splitConstruction(BodyPrs& prs, const std::vector<int>& construction) {
  if (construction.empty()) return;
  std::vector<gp_Pnt> solid, dashed;
  for (const auto& [ordinal, samples] : prs.curves) {
    auto& into = std::binary_search(construction.begin(), construction.end(), ordinal) ? dashed : solid;
    for (size_t j = 1; j < samples->size(); ++j) { into.push_back((*samples)[j - 1]); into.push_back((*samples)[j]); }
  }
  auto array = [](const std::vector<gp_Pnt>& points) {
    Handle(Graphic3d_ArrayOfSegments) lines = new Graphic3d_ArrayOfSegments(int(points.size()));
    for (const auto& point : points) lines->AddVertex(point);
    return lines;
  };
  if (dashed.empty()) return;
  prs.dashedLines = array(dashed);
  if (!solid.empty()) prs.solidLines = array(solid);
}
}  // namespace

// ---------------------------------------------------------------- sketches in the scene
void Viewport::syncSketches(bool sameGeometry) {
  if (!m_initialised) return;
  std::set<std::string> keep;
  for (const auto& s : m_doc->scene.sketches) {
    if (s.id == m_hiddenSketch || (!m_isolated.empty()?!m_isolated.count(s.id):!s.visible)) continue;
    keep.insert(s.id);
    auto it = m_sketchWires.find(s.id);
    if (it != m_sketchWires.end() && (sameGeometry || it->second.stamp.matches(s))) continue;
    if (it != m_sketchWires.end()) { for(const auto& image:it->second.backdrops)m_ctx->Remove(image,false);m_nodeOf.erase(it->second.ais.get()); m_ctx->Remove(it->second.ais, Standard_False); }
    std::shared_ptr<PreparedSketch> prepared;
    auto count=[&s](const char* key){const auto found=s.geometry.find(key);return found!=s.geometry.end() && found->is_array()?found->size():size_t(0);};  // no copies
    if(count("entities")>256 || count("images")>0) {
      auto found=m_preparedSketches.find(s.id);
      if(found==m_preparedSketches.end() || !found->second->stamp.matches(s)) {
        prepared=std::make_shared<PreparedSketch>();prepared->stamp={s.geometry,s.frame.to_json()};m_preparedSketches[s.id]=prepared;
        const auto geometry=s.geometry;const auto frame=s.frame;const auto id=s.id;const auto generation=m_doc->generation;
        m_jobs->backgroundNext();
        m_jobs->async(tr("Preparing sketch curves"),[prepared,geometry,frame](Progress progress) {
          BRep_Builder b;
          auto sk=opad::design::Sketch::from_json(geometry);
          auto curves=sketchCurves(sk,frame,[&progress]{return progress.cancelled();});
          if(progress.cancelled()) return;
          TopoDS_Compound shape=curves.shape;
          prepared->backdrops=prepareSketchBackdrops(sk.images,frame,progress);
          for(const auto& image:sk.images) {
            const double x=image.at("position")[0].get<double>(),y=image.at("position")[1].get<double>(),w=image.at("width").get<double>(),h=image.at("height").get<double>(),angle=image.value("angle",0.0);BRepBuilderAPI_MakePolygon polygon;
            for(auto [u,v]:std::vector<std::pair<double,double>>{{0,0},{w,0},{w,h},{0,h}}){const auto point=frame.to_world(x+u*std::cos(angle)-v*std::sin(angle),y+u*std::sin(angle)+v*std::cos(angle));polygon.Add(gp_Pnt(point[0],point[1],point[2]));}polygon.Close();b.Add(shape,polygon.Wire());
          }
          Bnd_Box box;BRepBndLib::Add(shape,box);prepared->shape=shape;prepared->prs=BodyPrs::build(shape,box);splitConstruction(*prepared->prs,curves.construction);
        },[this,prepared,id,generation](bool ok,const QString&) {
          if(generation!=m_doc->generation || !m_preparedSketches.count(id) || m_preparedSketches[id]!=prepared) return;
          prepared->ready=ok; if(ok){syncSketches();redrawScene();}  // the sketches only: a full sync walks every body (UI-40)
        },JobKind::Background);
        continue;
      }
      prepared=found->second;if(!prepared->ready) continue;
    }
    TopoDS_Compound comp;
    BRep_Builder().MakeCompound(comp);
    bool any = false;
    std::vector<int> construction;
    if(prepared) {comp=TopoDS::Compound(prepared->shape);any=true;}
    else try {
      SketchCurves curves = sketchCurves(opad::design::Sketch::from_json(s.geometry), s.frame);
      comp = curves.shape;
      any = curves.any;
      construction = std::move(curves.construction);
    } catch (const std::exception&) {
    }
    if (!any) {
      m_sketchWires.erase(s.id);
      keep.erase(s.id);
      continue;
    }
    Bnd_Box bounds; BRepBndLib::Add(comp,bounds);
    std::shared_ptr<BodyPrs> prs=prepared?prepared->prs:BodyPrs::build(comp,bounds);
    if(!prepared) splitConstruction(*prs,construction);
    Handle(BodyShape) body = new BodyShape(comp,prs);
    Handle(AIS_Shape) ais = body;
    ais->Attributes()->SetWireAspect(new Prs3d_LineAspect(occ(m_tokens.sel), Aspect_TOL_SOLID, 1.5));
    ais->Attributes()->SetLineAspect(new Prs3d_LineAspect(occ(m_tokens.sel), Aspect_TOL_SOLID, 1.5));
    ais->Attributes()->SetFreeBoundaryAspect(new Prs3d_LineAspect(occ(m_tokens.sel), Aspect_TOL_SOLID, 1.5));
    ais->Attributes()->SetPointAspect(new Prs3d_PointAspect(Aspect_TOM_O_POINT, occ(m_tokens.sel), 2.0));
    body->dashedAspect();  // construction curves: the wire's colour and width, dashed (made before Display computes it)
    m_ctx->Display(ais, AIS_WireFrame, -1, Standard_False);
    activateSelection(ais); m_nodeOf[ais.get()]=s.id;
    m_sketchWires[s.id] = SketchWire{ais, prs, prepared ? prepared->stamp : SketchStamp{s.geometry, s.frame.to_json()}, {}};
    if(prepared){m_sketchWires[s.id].backdrops=prepared->backdrops;for(const auto& image:prepared->backdrops)showBackdrop(image);}
    SketchWire& wire=m_sketchWires[s.id];wire.look.color={m_tokens.sel.redF(),m_tokens.sel.greenF(),m_tokens.sel.blueF()};  // as drawn above
    applySketchLook(wire,sketchLook(s.id));  // the layers' entries, muted while another sketch is edited
    if(m_side)maskSide(s.id,nullptr);
  }
  std::erase_if(m_preparedSketches,[&](const auto& entry) {return !keep.count(entry.first);});
  for (auto it = m_sketchWires.begin(); it != m_sketchWires.end();) {
    if (keep.count(it->first)) { ++it; continue; }
    for(const auto& image:it->second.backdrops)m_ctx->Remove(image,false);
    m_nodeOf.erase(it->second.ais.get()); m_ctx->Remove(it->second.ais, Standard_False);
    it = m_sketchWires.erase(it);
  }
}

// Each drawn sketch's look again (sketch mode entered or left: the others muted, then their own colour back). In place:
// a sketch's line aspects recoloured, never displayed again.
void Viewport::restyleSketches() {
  bool selected = false;
  for (auto& [id, wire] : m_sketchWires) {
    const BodyLook look = sketchLook(id);
    if (look == wire.look) continue;
    selected = selected || m_ctx->IsSelected(wire.ais);
    applySketchLook(wire, look);
  }
  if (selected) m_ctx->HilightSelected(Standard_False);  // the highlight was made from the old aspects
}

// ---------------------------------------------------------------- candidates
void Viewport::showCandidates(const std::vector<Candidate>& candidates) {
  if (!m_initialised) return;
  m_originPlanes = false;  // the origin guide's planes are replaced (setOriginGuide)
  // What is shown already (the same id and the same shape) stays as it is: shown again with a few more (the routed axes after
  // a pick, the plane picker's planes after its origin planes), only those are displayed, not every sketch region again.
  std::unordered_multimap<std::string, size_t> shown;
  for (size_t i = 0; i < m_candidates.size(); ++i) shown.emplace(m_candidates[i].first, i);
  std::vector<bool> kept(m_candidates.size(), false);
  std::vector<std::pair<std::string, Handle(AIS_Shape)>> next;
  std::vector<size_t> fresh;  // of `candidates`: not shown yet
  for (size_t k = 0; k < candidates.size(); ++k) {
    const Candidate& c = candidates[k];
    if (c.shape.IsNull()) continue;
    Handle(AIS_Shape) same;
    for (auto [it, last] = shown.equal_range(c.id); it != last && same.IsNull(); ++it)
      if (!kept[it->second] && m_candidates[it->second].second->Shape().IsEqual(c.shape)) {
        kept[it->second] = true;
        same = m_candidates[it->second].second;
      }
    if (same.IsNull()) fresh.push_back(k);
    next.push_back({c.id, same});
  }
  for (size_t i = 0; i < m_candidates.size(); ++i)
    if (!kept[i]) m_ctx->Remove(m_candidates[i].second, Standard_False);
  size_t f = 0;
  for (auto& entry : next)
    if (entry.second.IsNull()) entry.second = displayCandidate(candidates[fresh[f++]]);
  m_candidates = std::move(next);
  markPickedPoints();
  redrawScene();
}

void Viewport::addCandidates(const std::vector<Candidate>& more) {
  if (!m_initialised || more.empty()) return;
  m_originPlanes = false;  // no longer the origin guide's planes alone
  for (const auto& c : more)
    if (!c.shape.IsNull()) m_candidates.push_back({c.id, displayCandidate(c)});
  redrawScene();
}

// One candidate on screen: a quiet tint, its hover and pick styles, pickable.
Handle(AIS_Shape) Viewport::displayCandidate(const Candidate& c) {
  // Small planar regions and a few curves: meshing them here is cheaper than a job round trip. (The
  // context's drawers never triangulate by themselves, see initViewer.)
  if (!c.presentation && c.shape.ShapeType() <= TopAbs_FACE) BRepMesh_IncrementalMesh(c.shape, 0.05, Standard_False, 0.3, Standard_False);
  Handle(AIS_Shape) ais = c.presentation?new BodyShape(c.shape,c.presentation):new AIS_Shape(c.shape);
  const bool surface = c.presentation?!c.presentation->triangles.IsNull():c.shape.ShapeType() <= TopAbs_FACE;
  // A plain material: the default physical one ignores colours, so profiles were drawn as opaque grey sheets and
  // the hover and pick tints below never showed on them.
  ais->SetMaterial(Graphic3d_NameOfMaterial_Plastified);
  ais->SetColor(occ(m_tokens.sel));
  if (surface) {
    ais->SetTransparency(c.strong ? 0.6 : 0.82);
    ais->Attributes()->ShadingAspect()->Aspect()->SetShadingModel(Graphic3d_TypeOfShadingModel_Unlit);  // a flat tint
    ais->Attributes()->SetFaceBoundaryDraw(Standard_True);
    ais->Attributes()->SetFaceBoundaryAspect(new Prs3d_LineAspect(occ(m_tokens.sel), Aspect_TOL_SOLID, 1.0));
  } else {
    ais->SetWidth(3.0);
    ais->Attributes()->SetPointAspect(new Prs3d_PointAspect(Aspect_TOM_O_POINT, occ(m_tokens.sel), 4.0 * displayScale()));
  }
  // Over coplanar body faces. A sketch point lies *on* its face, which hid half of its marker in Top (that layer
  // shares the depth buffer), leaving a speck to aim at: points go to Topmost.
  const bool point = !surface && c.shape.ShapeType() == TopAbs_VERTEX;
  const Graphic3d_ZLayerId layer = point ? Graphic3d_ZLayerId_Topmost : Graphic3d_ZLayerId_Top;
  ais->SetZLayer(layer);
  // The bodies' roles (UI-38: white hover, hued selection) as quieter tints and without the X-ray: on a large sketch
  // region the bodies' own flooded the view, and the X-ray layer showed the picked profile through the preview.
  auto style = [&](Prs3d_TypeOfHighlight kind, const QColor& colour, float transparency) {
    Handle(Prs3d_Drawer) d = new Prs3d_Drawer();
    d->SetLink(m_ctx->HighlightStyle(kind));
    d->SetDisplayMode(surface ? AIS_Shaded : AIS_WireFrame);
    d->SetColor(occ(colour));
    d->SetTransparency(surface ? transparency : 0.0f);
    d->SetZLayer(layer);
    return d;
  };
  ais->SetDynamicHilightAttributes(style(Prs3d_TypeOfHighlight_Dynamic, m_tokens.hover, 0.65f));
  ais->SetHilightAttributes(style(Prs3d_TypeOfHighlight_Selected, m_tokens.selected3d, 0.55f));
  m_ctx->Display(ais, surface ? AIS_Shaded : AIS_WireFrame, -1, Standard_False);
  m_ctx->Load(ais, -1);
  m_ctx->Activate(ais, 0);
  if (c.priority != 0)
    if (const Handle(SelectMgr_Selection)& sel = ais->Selection(0); !sel.IsNull())
      for (const auto& e : sel->Entities())
        if (!e->BaseSensitive().IsNull() && !e->BaseSensitive()->OwnerId().IsNull()) e->BaseSensitive()->OwnerId()->SetPriority(c.priority);
  // A sketch line or point is a hair to aim at: the context's 4 px missed a path clicked a few pixels off. 12 px each
  // side is the 24 px target of UI-124.
  if (!surface) m_ctx->SetSelectionSensitivity(ais, 0, static_cast<int>(std::lround(12 * displayScale())));
  return ais;
}

void Viewport::clearCandidates() {
  if (!m_initialised) return;
  if (!m_candidates.empty()) {
    for (const auto& c : m_candidates) m_ctx->Remove(c.second, Standard_False);
    m_candidates.clear();
    m_originPlanes = false;
    markPickedPoints();
    redrawScene();
  }
  if (m_originGuide) showOriginPlanes();  // nobody else shows candidates: the origin's planes again
}

// The origin's planes, a third of the grid's minimum square each way (the square an empty view frames).
void Viewport::showOriginPlanes() {
  const double size = 0.3 * std::max(100.0, m_gridExtentSetting);
  std::vector<Candidate> planes;
  for (const char* base : {"xy", "xz", "yz"})
    planes.push_back({opad::json{{"base", base}}.dump(), BRepBuilderAPI_MakeFace(opad::design::frame_plane(opad::design::base_frame(base)), -size, size, -size, size).Face(), false});
  showCandidates(planes);
  m_originPlanes = true;
  if (!m_originGrid)  // over a model: shown only (setOriginGuide)
    for (const auto& c : m_candidates) m_ctx->Deactivate(c.second);
}

void Viewport::setOriginGuide(bool on, bool grid) {
  if (!m_initialised) m_originGuide = on, m_originGrid = grid;  // shown by initViewer
  if (!m_initialised) return;
  if (on == m_originGuide) {  // the same guide, with the grid or without (a body came or went while it is asked for)
    if (on && std::exchange(m_originGrid, grid) != grid) {
      showGrid();
      if (m_originPlanes) showOriginPlanes();  // pickable in an empty document only
    }
    return;
  }
  m_originGuide = on;
  m_originGrid = grid;
  for (const auto& o : m_originAxes) m_ctx->Remove(o, Standard_False);
  m_originAxes.clear();
  if (on) {
    // The axes a quarter past the planes' edges, labelled at their tips (world sizes: they zoom with the planes).
    const QColor colours[] = {m_tokens.red, m_tokens.green, m_tokens.dark ? QColor("#76b5ff") : QColor("#2067be")};
    const double reach = 0.3 * std::max(100.0, m_gridExtentSetting) * 1.25;
    for (int i = 0; i < 3; ++i) {
      const gp_Dir axis(i == 0, i == 1, i == 2);
      Handle(AIS_Shape) line = new AIS_Shape(BRepBuilderAPI_MakeEdge(gp_Pnt(0, 0, 0), gp_Pnt(0, 0, 0).Translated(gp_Vec(axis) * reach)).Edge());
      line->SetColor(occ(colours[i]));
      line->SetWidth(2.5);
      Handle(AIS_TextLabel) label = new AIS_TextLabel();
      label->SetText(TCollection_ExtendedString(QString("XYZ"[i]).toUtf8().constData(), Standard_True));
      label->SetPosition(gp_Pnt(0, 0, 0).Translated(gp_Vec(axis) * reach * 1.08));
      label->SetColor(occ(colours[i]));
      label->SetHeight(13 * displayScale());
      for (const Handle(AIS_InteractiveObject)& o : {Handle(AIS_InteractiveObject)(line), Handle(AIS_InteractiveObject)(label)}) {
        o->SetInfiniteState(Standard_True);  // Fit never frames it
        o->SetZLayer(Graphic3d_ZLayerId_Top);
        m_ctx->Display(o, 0, -1, Standard_False);  // never picked: no selection mode
        m_originAxes.push_back(o);
      }
    }
    if (m_candidates.empty()) showOriginPlanes();
  } else if (m_originPlanes) {
    for (const auto& c : m_candidates) m_ctx->Remove(c.second, Standard_False);
    m_candidates.clear();
    m_originPlanes = false;
    markPickedPoints();
  }
  showGrid();
  if (trace::enabled()) trace::log(QStringLiteral("origin guide %1").arg(on ? "on" : "off"));
}

// Highlighting only recolours a marker, so in the candidates' own blue a picked point's ring looked like the others:
// a filled dot (not pickable) sits in each picked one.
void Viewport::markPickedPoints() {
  if (!m_initialised) return;
  for (const auto& mark : m_pointMarks) m_ctx->Remove(mark, Standard_False);
  m_pointMarks.clear();
  for (const auto& [id, ais] : m_candidates) {
    if (ais->Shape().IsNull() || ais->Shape().ShapeType() != TopAbs_VERTEX || !m_ctx->IsSelected(ais)) continue;
    Handle(AIS_Shape) mark = new AIS_Shape(ais->Shape());
    mark->Attributes()->SetPointAspect(new Prs3d_PointAspect(Aspect_TOM_BALL, occ(m_tokens.selected3d), 3.0 * displayScale()));
    mark->SetZLayer(Graphic3d_ZLayerId_Topmost);
    m_ctx->Display(mark, AIS_WireFrame, -1, Standard_False);  // -1: never picked
    m_pointMarks.push_back(mark);
  }
}

std::string Viewport::hoveredCandidate() const {
  if(m_initialised && m_ctx->HasDetected())for(const auto& candidate:m_candidates)if(candidate.second==m_ctx->DetectedInteractive())return candidate.first;
  return {};
}
std::vector<std::string> Viewport::selectedCandidates() const {
  std::vector<std::string> out;
  if (!m_initialised) return out;
  for (m_ctx->InitSelected(); m_ctx->MoreSelected(); m_ctx->NextSelected()) {
    const Handle(AIS_InteractiveObject) obj = m_ctx->SelectedInteractive();
    for (const auto& c : m_candidates)
      if (c.second == obj) out.push_back(c.first);
  }
  return out;
}

bool Viewport::benchPickPoint(const std::function<bool(const std::string&, const opad::Ref&)>& want, int& x, int& y, bool inside) {
  if (!m_initialised) return false;
  m_view->Redraw();  // the picker clips to the z range of the last frame
  Standard_Integer w = 0, h = 0;
  m_view->Window()->Size(w, h);
  auto detects = [&](int px, int py) {
    m_ctx->MoveTo(px, py, m_view, Standard_False);
    dropOccluded();  // as the pointer does
    bool ok = false;
    if (m_ctx->HasDetected()) {
      const auto detected = m_ctx->DetectedInteractive();
      std::string candidate;
      opad::Ref entity;
      for (const auto& c : m_candidates)
        if (c.second == detected) candidate = c.first;
      if (const auto node = m_nodeOf.find(detected.get()); node != m_nodeOf.end()) entity.body = node->second;
      if (const auto sub = Handle(SubShapeOwner)::DownCast(m_ctx->DetectedOwner()); !sub.IsNull() && !entity.body.empty()) entity.kind = sub->kind(), entity.index = sub->index();
      ok = (!candidate.empty() || !entity.body.empty()) && want(candidate, entity);
    }
    m_ctx->ClearDetected(Standard_False);
    return ok;
  };
  constexpr int n = 64;
  std::vector<char> hit(n * n, 0);
  double cx = 0, cy = 0;
  int count = 0;
  for (int j = 1; j < n; ++j)
    for (int i = 1; i < n; ++i)
      if (detects(w * i / n, h * j / n)) hit[j * n + i] = 1, cx += i, cy += j, ++count;
  if (!count) return false;
  cx /= count, cy /= count;
  double best = 1e9;
  for (int j = 2; j < n - 1; ++j)
    for (int i = 2; i < n - 1; ++i) {
      bool in = hit[j * n + i];
      for (int dj = -1; dj <= 1 && in && inside; ++dj)
        for (int di = -1; di <= 1 && in; ++di) in = hit[(j + dj) * n + i + di];
      if (in && std::hypot(i - cx, j - cy) < best) best = std::hypot(i - cx, j - cy), x = w * i / n, y = h * j / n;
    }
  return best < 1e9;
}

void Viewport::selectRefs(const std::vector<opad::Ref>& refs, const std::vector<std::string>& candidates) {
  resetHoverFade();
  if (!m_initialised) return;
  if (m_selJob) m_selJob->cancel();
  clearShade();
  m_ctx->ClearSelected(Standard_False);
  m_selApplied.clear();
  for (const auto& r : refs) {
    auto it = m_items.find(r.body);
    auto sk=m_sketchWires.find(r.body);
    if (it == m_items.end() && sk==m_sketchWires.end()) continue;
    const Handle(AIS_Shape)& ais = it!=m_items.end()?it->second.ais:sk->second.ais;
    if (r.kind == opad::Ref::Kind::Center) {
      std::shared_ptr<BodyPrs> prs;
      if(sk!=m_sketchWires.end()) prs=sk->second.prs;
      else { std::lock_guard<std::mutex> lock(m_meshMu); auto p = m_prs.find(it->second.key); if (p != m_prs.end()) prs = p->second; }
      if (prs && prs->circles.count(r.index)) {
        gp_Pnt point = prs->circles.at(r.index).center.Transformed(ais->Transformation());
        Handle(AIS_Shape) marker = centerMarker(r, point);
        if (!m_ctx->IsSelected(marker)) m_ctx->AddOrRemoveSelected(marker, false);
      }
      continue;
    }
    if (r.kind == opad::Ref::Kind::Body) {
      m_ctx->AddOrRemoveSelected(ais, Standard_False);
      m_selApplied.push_back(ais);
      continue;
    }
    const TopAbs_ShapeEnum t = r.kind == opad::Ref::Kind::Face ? TopAbs_FACE : r.kind == opad::Ref::Kind::Edge ? TopAbs_EDGE : TopAbs_VERTEX;
    if (const auto body = Handle(BodyShape)::DownCast(ais); !body.IsNull() && body->grouped(t)) {
      // owners made as picked (a big drawing layer's edges and vertices, a mesh's faces, edges and vertices)
      if (const auto owner = body->groupOwner(t, r.index); !owner.IsNull() && !m_ctx->IsSelected(owner)) m_ctx->AddOrRemoveSelected(owner, Standard_False);
      continue;
    }
    const Handle(SelectMgr_Selection)& sel = ais->Selection(AIS_Shape::SelectionMode(t));
    if (sel.IsNull()) continue;
    for (NCollection_Vector<Handle(SelectMgr_SensitiveEntity)>::Iterator e(sel->Entities()); e.More(); e.Next()) {
      Handle(SubShapeOwner) owner = Handle(SubShapeOwner)::DownCast(e.Value()->BaseSensitive()->OwnerId());
      if (owner.IsNull() || owner->index() != r.index) continue;
      if (!m_ctx->IsSelected(owner)) m_ctx->AddOrRemoveSelected(owner, Standard_False);
      break;
    }
  }
  for (const auto& id : candidates)
    for (const auto& c : m_candidates)
      if (c.first == id && !m_ctx->IsSelected(c.second)) m_ctx->AddOrRemoveSelected(c.second, Standard_False);
  applySelectionLayers();
  refreshSubHighlight();
  redrawScene();
}

void Viewport::setBodiesPickable(bool on) {
  if (m_bodiesPickable == on) return;
  m_bodiesPickable = on;
  if (!on) clearCenters();
  if (!m_initialised) return;
  if (on) return applySelectionFilter(m_filter);  // sliced: re-activates every body in the current mode
  if (m_filterJob) m_filterJob->cancel();
  for (auto& [id, it] : m_items) m_ctx->Deactivate(it.ais);
  for (auto& [id, it] : m_sketchWires) m_ctx->Deactivate(it.ais);
}

// ---------------------------------------------------------------- feature preview
void Viewport::setPreviewBodies(const std::vector<std::pair<std::string, TopoDS_Shape>>& shapes, const std::vector<std::string>& hidden) {
  std::vector<PreviewPart> parts;
  for (const auto& [node, shape] : shapes) parts.push_back({node, shape, nullptr});
  setPreviewBodies(parts, hidden);
}

void Viewport::standIn(const std::string& node) {
  auto it = m_items.find(node);
  if (it == m_items.end() || m_previewHidden.count(node)) return;
  m_previewHidden.insert(node);
  if (m_previewPeek) return;  // Ctrl held: it stays as it is, picks and all, until the release
  m_ctx->Erase(it->second.ais, Standard_False);
  // Its selection glow goes too: left behind, a moved body looked copied. clearPreviewBodies brings it back.
  if (auto glow = m_bodyGlows.find(it->second.ais.get()); glow != m_bodyGlows.end()) {
    m_ctx->Remove(glow->second, Standard_False);
    m_bodyGlows.erase(glow);
  }
}

void Viewport::showOriginal(const std::string& node) {
  auto it = m_items.find(node);
  if (it == m_items.end() || !it->second.look.visible || m_ctx->IsDisplayed(it->second.ais)) return;  // hidden by its look meanwhile (UI-121)
  m_ctx->Display(it->second.ais, m_style == Style::Wireframe ? AIS_WireFrame : AIS_Shaded, -1, Standard_False);
  activateSelection(it->second.ais);
}

void Viewport::showPreviewPart(const Handle(AIS_Shape)& ais, int mode) {
  m_ctx->Display(ais, mode, -1, Standard_False);
  m_previewBodies.push_back(ais);
  m_previewModes[ais.get()] = mode;
  if (m_previewPeek) m_ctx->Erase(ais, Standard_False);  // computed, shown on Ctrl's release
}

bool Viewport::previewShown() const {
  return m_initialised && std::any_of(m_previewBodies.begin(), m_previewBodies.end(), [this](const Handle(AIS_Shape)& p) { return m_ctx->IsDisplayed(p); });
}

void Viewport::setPreviewPeek(bool on) {
  if (!m_initialised || m_previewPeek == on) return;
  if (on && (!m_peekGate || !m_peekGate() || (m_previewBodies.empty() && m_previewHidden.empty()))) return;
  m_previewPeek = on;
  if (on) {
    for (const auto& p : m_previewBodies) m_ctx->Erase(p, Standard_False);
    for (const auto& p : m_previewMarks) m_ctx->Erase(p, Standard_False);
    for (const auto& node : m_previewHidden) showOriginal(node);
  } else {
    const std::set<std::string> standing = std::exchange(m_previewHidden, {});
    for (const auto& node : standing) standIn(node);
    for (const auto& p : m_previewBodies) {
      const auto mode = m_previewModes.find(p.get());
      m_ctx->Display(p, mode != m_previewModes.end() ? mode->second : int(AIS_Shaded), -1, Standard_False);
    }
    for (const auto& p : m_previewMarks) m_ctx->Display(p, AIS_Shaded, -1, Standard_False);
  }
  applySelectionLayers();
  refreshSubHighlight();
  redrawScene();
  emit previewPeekChanged(on);
}

void Viewport::setPreviewBodies(const std::vector<PreviewPart>& parts, const std::vector<std::string>& hidden) {
  if (!m_initialised) return;
  clearPreviewBodies();
  for (const auto& id : hidden) standIn(id);
  for (const auto& part : parts) {
    const std::string& node = part.node;
    const TopoDS_Shape& shape = part.shape;
    if (shape.IsNull()) continue;
    if (!node.empty()) standIn(node);
    Handle(AIS_Shape) ais = part.prs ? Handle(AIS_Shape)(new BodyShape(shape, part.prs)) : new AIS_Shape(shape);
    ais->Attributes()->SetAutoTriangulation(Standard_False);  // the worker meshed it
    ais->SetMaterial(Graphic3d_NameOfMaterial_Plastified);
    const QColor role = part.tint.isValid() ? part.tint : m_tokens.sel;
    // A body that exists already looks as it does in the view (its colour, opacity and edges): only the faces the feature
    // added are tinted, over it (the same triangles, pulled forward by a polygon offset). New bodies are drawn in the tint.
    const auto own = node.empty() || part.xray ? m_items.end() : m_items.find(node);
    if (own != m_items.end()) {
      BodyLook look = own->second.look;
      look.layer = Graphic3d_ZLayerId_Default;  // not the selected layer it may be in
      const QColor colour = QColor::fromRgbF(float(std::clamp(look.color[0], 0.0, 1.0)), float(std::clamp(look.color[1], 0.0, 1.0)), float(std::clamp(look.color[2], 0.0, 1.0)));
      ais->SetColor(occ(colour));
      if (look.opacity < 1.0) ais->SetTransparency(1.0 - look.opacity);
      applyStyle(ais, &look);
      showPreviewPart(ais, m_style == Style::Wireframe ? AIS_WireFrame : AIS_Shaded);
      m_previewLooks.push_back({colour, false});
      if (!part.marks.IsNull()) {
        Handle(AIS_Shape) mark = part.marksPrs ? Handle(AIS_Shape)(new BodyShape(part.marks, part.marksPrs)) : new AIS_Shape(part.marks);
        mark->Attributes()->SetAutoTriangulation(Standard_False);
        mark->SetMaterial(Graphic3d_NameOfMaterial_Plastified);
        mark->SetColor(occ(role));
        mark->SetTransparency(0.3);
        mark->SetPolygonOffsets(Aspect_POM_Fill, -1.0f, -2.0f);
        mark->Attributes()->SetFaceBoundaryDraw(Standard_True);
        mark->Attributes()->SetFaceBoundaryAspect(new Prs3d_LineAspect(occ(role), Aspect_TOL_SOLID, 1.5));
        m_ctx->Display(mark, AIS_Shaded, -1, Standard_False);
        if (m_previewPeek) m_ctx->Erase(mark, Standard_False);
        m_previewMarks.push_back(mark);
        int faces = 0;
        for (TopExp_Explorer f(part.marks, TopAbs_FACE); f.More(); f.Next()) ++faces;
        m_previewMarkLooks.push_back({faces, role});
      }
      continue;
    }
    const QColor tint = role;
    ais->SetColor(occ(tint));
    // A lone face is a construction plane's sheet: see-through, it must not hide the model it cuts through.
    ais->SetTransparency(part.transparency >= 0 ? part.transparency : shape.ShapeType() == TopAbs_FACE ? 0.78 : 0.25);
    if (shape.ShapeType() == TopAbs_EDGE) ais->SetWidth(2.5);  // a construction axis
    ais->Attributes()->SetFaceBoundaryDraw(Standard_True);
    ais->Attributes()->SetFaceBoundaryAspect(new Prs3d_LineAspect(occ(role), Aspect_TOL_SOLID, 1.0));
    // A cut's tool shows the volume it takes out through the body it is in: its own depth buffer (Topmost), as selected
    // bodies show through (`_Top` would share the depth and hide inside).
    if (part.xray) ais->SetZLayer(Graphic3d_ZLayerId_Topmost);
    showPreviewPart(ais, AIS_Shaded);
    m_previewLooks.push_back({tint, part.xray});
  }
  redrawScene();
}

void Viewport::setPreviewDisplay(const std::vector<std::shared_ptr<const BodyPrs>>& arrays) {
  if (!m_initialised) return;
  bool any = false;
  for (size_t i = 0; i < m_previewBodies.size() && i < arrays.size(); ++i) {
    Handle(BodyShape) body = Handle(BodyShape)::DownCast(m_previewBodies[i]);
    if (body.IsNull() || !body->setDisplayPrs(arrays[i])) continue;
    m_ctx->Redisplay(body, Standard_False);
    any = true;
  }
  if (any) redrawScene();
}

void Viewport::setPreviewMotion(const std::vector<std::pair<std::string, gp_Trsf>>& bodies) {
  if (!m_initialised) return;
  std::unordered_map<std::string, gp_Trsf> next;
  for (const auto& [id, motion] : bodies)
    if (motion.Form() != gp_Identity) next[id] = motion;
  if (next.empty() && m_previewMotion.empty()) return;
  std::vector<std::string> touched;
  for (const auto& [id, motion] : m_previewMotion) touched.push_back(id);
  for (const auto& [id, motion] : next)
    if (!m_previewMotion.count(id)) touched.push_back(id);
  m_previewMotion = std::move(next);
  // Their own objects move (a location each: nothing is meshed or walked), as an exploded view moves them.
  for (const auto& id : touched)
    if (const auto it = m_items.find(id); it != m_items.end()) placeItem(id, it->second);
  clearCenters();          // circle centres were found where the bodies were
  applySelectionLayers();  // the glows of selected bodies follow them
  if (!m_subHl.IsNull() || m_subJob) refreshSubHighlight();
  redrawScene();
}

gp_Trsf Viewport::previewMotion(const std::string& node) const {
  const auto it = m_previewMotion.find(node);
  return it != m_previewMotion.end() ? it->second : gp_Trsf();
}

void Viewport::setPreviewSketch(const std::string& id, const gp_Trsf& motion) {
  if (!m_initialised) return;
  if (m_previewSketch.empty() && (id.empty() || motion.Form() == gp_Identity)) return;
  for (const auto& [object, was] : m_previewSketchWas) m_ctx->SetLocation(object, TopLoc_Location(was));
  m_previewSketchWas.clear();
  m_previewSketch.clear();
  const auto wire = id.empty() || motion.Form() == gp_Identity ? m_sketchWires.end() : m_sketchWires.find(id);
  if (wire != m_sketchWires.end()) {
    m_previewSketch = id;
    std::vector<Handle(AIS_InteractiveObject)> objects{wire->second.ais};
    objects.insert(objects.end(), wire->second.backdrops.begin(), wire->second.backdrops.end());
    for (const auto& object : objects) {
      if (object.IsNull()) continue;
      const gp_Trsf was = object->LocalTransformation();
      m_previewSketchWas.push_back({object, was});
      m_ctx->SetLocation(object, TopLoc_Location(motion * was));
    }
  }
  redrawScene();
}

void Viewport::clearPreviewBodies() {
  if (!m_initialised) return;
  if (!m_previewSketch.empty()) setPreviewSketch({}, gp_Trsf());
  if (!m_previewMotion.empty()) setPreviewMotion({});
  if (m_previewBodies.empty() && m_previewHidden.empty()) return;
  for (const auto& p : m_previewBodies) m_ctx->Remove(p, Standard_False);
  for (const auto& p : m_previewMarks) m_ctx->Remove(p, Standard_False);
  m_previewBodies.clear();
  m_previewMarks.clear();
  m_previewMarkLooks.clear();
  m_previewModes.clear();
  m_previewLooks.clear();
  for (const auto& node : m_previewHidden) showOriginal(node);  // shown already while Ctrl is held
  const bool hadHidden = !m_previewHidden.empty();
  m_previewHidden.clear();
  if (hadHidden) applySelectionLayers();  // glows of the ones still selected
  redrawScene();
}

void Viewport::setEdgeHover(bool on) {
  if (!m_initialised) return;
  const bool references = ghostsPickable();
  m_edgeHover = on;
  referencesChanged(references);  // Project takes edges of other components too (UI-33)
  if (on) {
    // Bodies a tool before made unpickable (setBodiesPickable(false) deactivated them) are activated again, also when the
    // filter is Edges already, which setSelectionFilter takes as nothing to do: Project after Line picked nothing.
    if (!m_bodiesPickable) {
      m_bodiesPickable = true;
      applySelectionFilter(SelFilter::Edge);
    } else {
      setSelectionFilter(SelFilter::Edge);
    }
  } else {
    m_bodiesPickable = true;  // so the call below is not a no-op
    setBodiesPickable(false);
  }
}

bool Viewport::hoveredEdge(TopoDS_Shape& edge) const {
  if (!m_initialised || !m_ctx->HasDetected()) return false;
  Handle(StdSelect_BRepOwner) owner = Handle(StdSelect_BRepOwner)::DownCast(m_ctx->DetectedOwner());
  if (owner.IsNull() || !owner->HasShape() || owner->Shape().ShapeType() != TopAbs_EDGE) return false;
  edge = owner->Shape();
  Handle(AIS_InteractiveObject) obj = m_ctx->DetectedInteractive();
  if (!obj.IsNull() && obj->HasTransformation()) edge = edge.Moved(TopLoc_Location(obj->LocalTransformation()));
  return true;
}

void Viewport::setPreparedPreview(const TopoDS_Shape& shape,std::shared_ptr<const BodyPrs> prs,const std::vector<std::string>& hidden) {
  if(!m_initialised)return;clearPreviewBodies();
  for(const auto& id:hidden)standIn(id);
  Handle(AIS_Shape) ais=new BodyShape(shape,std::move(prs));ais->SetColor(occ(m_tokens.sel));ais->SetTransparency(0.25);
  ais->Attributes()->SetFaceBoundaryDraw(true);showPreviewPart(ais,AIS_Shaded);m_previewLooks.push_back({m_tokens.sel,false});redrawScene();
}

bool Viewport::referenceAt(const QPointF& point,opad::Ref& ref) {
  if(!m_initialised)return false;
  moveTo(devicePos(point));
  return hoveredReference(ref);
}
bool Viewport::surfaceAt(const QPointF& point, std::string& candidate, TopoDS_Face& face, opad::Vec3& at, bool fresh) {
  candidate.clear();
  face.Nullify();
  if (!m_initialised) return false;
  if (fresh) moveTo(devicePos(point));
  if (!m_ctx->HasDetected()) return false;
  gp_Pnt hit;
  if (!detectedPoint(hit)) return false;
  at = {hit.X(), hit.Y(), hit.Z()};
  const Handle(AIS_InteractiveObject) object = m_ctx->DetectedInteractive();
  for (const auto& c : m_candidates)
    if (c.second == object) {
      candidate = c.first;
      return true;
    }
  const Handle(StdSelect_BRepOwner) owner = Handle(StdSelect_BRepOwner)::DownCast(m_ctx->DetectedOwner());
  if (owner.IsNull() || !owner->HasShape() || owner->Shape().ShapeType() != TopAbs_FACE || !m_nodeOf.count(object.get())) return false;
  face = TopoDS::Face(owner->Shape());
  if (!object.IsNull() && object->HasTransformation()) face = TopoDS::Face(face.Moved(TopLoc_Location(object->LocalTransformation())));
  return true;
}

bool Viewport::originReferenceAt(const QPointF& point,opad::Ref& ref) {
  if(!m_initialised)return false;
  // Center candidates already share the vertex selector; enable their cheap
  // sensitive objects while placing an origin, without a separate picking mode.
  setCenterPicking(true,point);
  return referenceAt(point,ref);
}
void Viewport::setPreviewCurves(std::shared_ptr<const BodyPrs> curves,std::shared_ptr<const BodyPrs> construction,const std::vector<std::string>& hidden) {
  if(!m_initialised)return;
  clearPreviewBodies();
  for(const auto& id:hidden)standIn(id);
  // Line-only arrays: BodyShape draws them as they are (no shape behind them to walk here).
  TopoDS_Compound none;BRep_Builder().MakeCompound(none);
  for(auto* prs:{&curves,&construction}) {
    if(!*prs || ((*prs)->boundaries.IsNull() && (*prs)->loosePoints.IsNull())) continue;
    Handle(AIS_Shape) ais=new BodyShape(none,std::move(*prs));
    ais->SetColor(occ(m_tokens.sel));ais->SetWidth(prs==&curves?2:1.5);
    if(prs==&construction) ais->Attributes()->WireAspect()->SetTypeOfLine(Aspect_TOL_DASH);
    showPreviewPart(ais,AIS_WireFrame);
  }
  redrawScene();
}
size_t Viewport::previewSegments() const {
  size_t n=0;
  for(const auto& ais:m_previewBodies)
    if(Handle(BodyShape) body=Handle(BodyShape)::DownCast(ais);!body.IsNull() && body->prs() && !body->prs()->boundaries.IsNull()) n+=size_t(body->prs()->boundaries->VertexNumber()/2);
  return n;
}

// ---------------------------------------------------------------- overlays
void Viewport::showOverlay(const Handle(AIS_InteractiveObject)& obj) {
  if (!m_initialised || obj.IsNull()) return;
  obj->SetZLayer(Graphic3d_ZLayerId_Topmost);
  m_ctx->Display(obj, 0, -1, Standard_False);
  m_overlays.erase(std::remove_if(m_overlays.begin(), m_overlays.end(), [&](const Handle(AIS_InteractiveObject)& o) { return o == obj || !m_ctx->IsDisplayed(o); }), m_overlays.end());
  m_overlays.push_back(obj);
  redrawScene();
}

void Viewport::updateOverlay(const Handle(AIS_InteractiveObject)& obj) {
  if (!m_initialised || obj.IsNull()) return;
  m_ctx->Redisplay(obj, Standard_False);
  redrawScene();
}

void Viewport::moveOverlay(const Handle(AIS_InteractiveObject)& obj, const gp_Trsf& to) {
  if (!m_initialised || obj.IsNull()) return;
  if (m_ctx->IsDisplayed(obj)) m_ctx->SetLocation(obj, TopLoc_Location(to));
  else obj->SetLocalTransformation(to);
  redrawScene();
}

void Viewport::removeOverlay(const Handle(AIS_InteractiveObject)& obj) {
  if (!m_initialised || obj.IsNull()) return;
  m_ctx->Remove(obj, Standard_False);
  m_overlays.erase(std::remove(m_overlays.begin(), m_overlays.end(), obj), m_overlays.end());
  redrawScene();
}

// ---------------------------------------------------------------- sketch input
void Viewport::beginSketchInput(SketchInput* input, const opad::Frame& frame, const std::string& hiddenSketch) {
  resetHoverFade();
  setFlying(false);  // a sketch is drawn on its plane
  m_sketchInput = input;
  m_sketchFrame = frame;
  const auto normal=frame.normal();
  m_viewer->SetPrivilegedPlane(gp_Ax3(gp_Pnt(frame.origin[0],frame.origin[1],frame.origin[2]),gp_Dir(normal[0],normal[1],normal[2]),gp_Dir(frame.x[0],frame.x[1],frame.x[2])));
  // No grid echo (off since initViewer, UI-51): AIS_ViewController drew OCCT's grey star on the grid node nearest the
  // pointer after every move, a node the sketch's snapping had not chosen (an object snap won), so the click went
  // elsewhere. The editor marks the node it uses itself.
  m_sketchGrid = QSettings().value("sketch/grid", true).toBool();
  showGrid();  // on the sketch plane, following the zoom
  m_sketchDrag = false;
  m_hiddenSketch = hiddenSketch;
  clearSelection();
  setBodiesPickable(false);  // the left button draws; bodies are not picked while sketching
  restyleSketches();  // the other sketches muted
  syncSketches();
  setFocus();
  redrawScene();
}

void Viewport::endSketchInput() {
  resetHoverFade();
  m_sketchInput = nullptr;
  m_ownCursorWanted = m_ownCursorAside = false;
  applyOwnCursor();
  m_viewer->SetPrivilegedPlane(gp_Ax3(gp::Origin(),gp::DZ(),gp::DX()));
  showGrid();
  m_hiddenSketch.clear();
  setBodiesPickable(true);
  restyleSketches();  // back in the sketch blue
  syncSketches();
  redrawScene();
}

opad::Frame Viewport::cameraPlane() const {
  if (!m_initialised) return {};
  // Orthographic cameras can have an extremely short eye-to-center distance.
  // Use the camera's normalized direction instead of subtracting its points.
  const auto camera = m_view->Camera();
  const gp_Dir normal = camera->Direction().Reversed();
  gp_Vec right = gp_Vec(camera->Up()).Crossed(gp_Vec(normal));
  if (right.SquareMagnitude() < 1e-12)
    right = (std::abs(normal.Z()) < .9 ? gp_Vec(0,0,1) : gp_Vec(0,1,0)).Crossed(gp_Vec(normal));
  return opad::design::frame_from_ax3(gp_Ax3(gp_Pnt(0,0,0), normal, gp_Dir(right)));
}

void Viewport::lookAt(const opad::Frame& frame, bool fit, bool animate) {
  if (!m_initialised) return;
  m_needFit = false;
  finishAnimation();  // from where a running move was going
  Handle(Graphic3d_Camera) cam = m_view->Camera();
  Handle(Graphic3d_Camera) end = new Graphic3d_Camera(*cam);
  const opad::Vec3 n = frame.normal();
  const double dist = std::max(cam->Distance(), 1.0);
  const gp_Pnt centre(frame.origin[0], frame.origin[1], frame.origin[2]);
  end->SetUp(gp_Dir(frame.y[0], frame.y[1], frame.y[2]));
  end->SetEyeAndCenter(centre.Translated(gp_Vec(n[0], n[1], n[2]) * dist), centre);
  if (fit) {
    Bnd_Box box = m_view->View()->MinMaxValues();
    if (!box.IsVoid() && box.SquareExtent() > 1e-6) {
      box.Add(centre);
      end->FitMinMax(box, 1e-6, false);
      end->SetScale(end->Scale() * 1.25);
    } else {
      end->SetScale(120.0);  // an empty design: a sheet of paper's worth of plane, not whatever the view was left at
    }
  }
  if(!animate || motion::reduced()) {  // reduced motion (UI-124): the camera jumps
    myViewAnimation->Stop();m_view->SetCamera(end);m_view->Invalidate();requestRedraw();return;
  }
  animateCamera(end, 0.35);  // on screen and with Animate view changes on, like the standard views (UI-47); else at once
}

bool Viewport::planePoint(const QPointF& widgetPos, const opad::Frame& frame, double& u, double& v) const {
  if (!m_initialised) return false;
  const Graphic3d_Vec2i pos = devicePos(widgetPos);
  Standard_Real x, y, z, dx, dy, dz;
  m_view->ConvertWithProj(pos.x(), pos.y(), x, y, z, dx, dy, dz);
  const opad::Vec3 n = frame.normal();
  const double denom = dx * n[0] + dy * n[1] + dz * n[2];
  if (std::fabs(denom) < 1e-9) return false;  // looking along the plane
  const double t = ((frame.origin[0] - x) * n[0] + (frame.origin[1] - y) * n[1] + (frame.origin[2] - z) * n[2]) / denom;
  frame.to_local({x + dx * t, y + dy * t, z + dz * t}, u, v);
  return true;
}

double Viewport::pixelSize() const {
  if (!m_initialised) return 1.0;
  return m_view->Convert(1) * viewScale().x();  // Convert() takes view pixels; callers think in widget points
}

opad::Vec3 Viewport::viewDirection() const {
  if (!m_initialised) return {0, 0, -1};
  const gp_Dir d = m_view->Camera()->Direction();
  return {d.X(), d.Y(), d.Z()};
}

QPoint Viewport::widgetPoint(const opad::Vec3& world) const {
  if (!m_initialised) return {};
  Standard_Integer px = 0, py = 0;
  m_view->Convert(world[0], world[1], world[2], px, py);
  const QPointF scale = viewScale();
  return QPoint(qRound(px / scale.x()), qRound(py / scale.y()));
}

std::function<QPointF(const opad::Vec3&)> Viewport::projector() const {
  if (!m_initialised) return {};
  const Handle(Graphic3d_Camera) camera = new Graphic3d_Camera(m_view->Camera());
  const double w = width(), h = height();
  return [camera, w, h](const opad::Vec3& p) {
    const gp_Pnt n = camera->Project(gp_Pnt(p[0], p[1], p[2]));  // normalised device coordinates, y up
    return QPointF((n.X() + 1) / 2 * w, (1 - n.Y()) / 2 * h);
  };
}

void Viewport::mouseDoubleClickEvent(QMouseEvent* e) {
  if (m_blocked) return;
  m_viewButtons |= e->button();
  if (e->button() == Qt::MiddleButton && !m_zoomWindow) { emit fitRequested(); return; }  // a middle double click fits (UI-47)
  double u, v;
  if (m_sketchInput && e->button() == Qt::LeftButton && planePoint(e->position(), m_sketchFrame, u, v)) return m_sketchInput->sketchDoubleClick(u, v, e->modifiers());
  mousePressEvent(e);
}

bool Viewport::event(QEvent* e) {
  if (e->type() == viewoverlay::uncoveredEvent()) {
    overlayUncovered();
    return true;
  }
  if (e->type() == QEvent::NativeGesture && handleNativeGesture(static_cast<QNativeGestureEvent*>(e))) return true;
  if (flyEvent(e)) return true;  // flying: W A S D Q E, the arrows and Page Up / Down move the camera, Esc lands
  // An overlay made while the pointer is blank over the view (a toast, a value box) keeps the arrow, as the others do.
  if (e->type() == QEvent::ChildPolished && m_ownCursorShown)
    if (auto* child = qobject_cast<QWidget*>(static_cast<QChildEvent*>(e)->child()); child && !child->isWindow() && !child->testAttribute(Qt::WA_SetCursor))
      child->setCursor(Qt::ArrowCursor);
  if (cycleKey(e)) return true;  // Tab hovers the next thing under the pointer (UI-128) instead of moving the focus
  if (e->type() == QEvent::Gesture) {
    auto* gestures = static_cast<QGestureEvent*>(e);
    if (auto* pinch = static_cast<QPinchGesture*>(gestures->gesture(Qt::PinchGesture))) {
      if (m_initialised && !m_blocked && (pinch->changeFlags() & QPinchGesture::ScaleFactorChanged)) {
        finishTrackpadScroll();
        const QPointF position = pinch->hasHotSpot() ? mapFromGlobal(pinch->hotSpot()) : mapFromGlobal(QCursor::pos());
        zoomAt(position, pinch->scaleFactor());
      }
      gestures->accept(pinch);
      return true;
    }
  }
  // Sketch editing keeps Esc/Enter/Delete and the keys that type values. Tool shortcuts are configurable QActions;
  // their outside-sketch counterparts are disabled while the editor is active.
  if (e->type() == QEvent::ShortcutOverride && m_sketchInput) {
    auto* k = static_cast<QKeyEvent*>(e);
    if (!(k->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) && m_sketchInput->sketchKey(k)) {
      e->accept();
      return true;
    }
  }
  // Tab goes round the tool's value boxes; QWidget::event would move the keyboard off the view before keyPressEvent.
  if (e->type() == QEvent::KeyPress && m_sketchInput) {
    auto* k = static_cast<QKeyEvent*>(e);
    if ((k->key() == Qt::Key_Tab || k->key() == Qt::Key_Backtab) && !(k->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))) {
      m_sketchInput->sketchType(k);
      e->accept();
      return true;
    }
  }
  return QWidget::event(e);
}

void Viewport::keyPressEvent(QKeyEvent* e) {
  if (m_sketchInput) {  // the editing keys were handled (or refused) at the shortcut override; values are typed now
    m_sketchInput->sketchType(e);
    return e->accept();
  }
  if (inferenceKey(e) || trackingEscape(e)) return e->accept();
  QWidget::keyPressEvent(e);
}

void Viewport::benchDesignShot(const QString& path) {
  if (!m_initialised) return;
  m_view->FitAll(fitBounds(), 0.1, Standard_False);
  m_view->Redraw();
  grabImage().save(path);
}

bool Viewport::hoveredReference(opad::Ref& ref) const {
  if(!m_initialised||!m_ctx->HasDetected())return false;
  const auto object=m_ctx->DetectedInteractive();const auto found=m_nodeOf.find(object.get());if(found==m_nodeOf.end())return false;
  ref.body=found->second;ref.kind=opad::Ref::Kind::Body;
  if(m_filter==SelFilter::Body)return true;
  if(const auto owner=Handle(SubShapeOwner)::DownCast(m_ctx->DetectedOwner());!owner.IsNull()){ref.kind=owner->kind();ref.index=owner->index();return true;}
  // A body drawn through the stock AIS_Shape (a reopened document) has owners without an ordinal: work it out the way
  // selection() does, or a projection could not take its edges.
  const auto stock=Handle(StdSelect_BRepOwner)::DownCast(m_ctx->DetectedOwner());const auto ais=Handle(AIS_Shape)::DownCast(object);
  if(stock.IsNull()||!stock->HasShape()||ais.IsNull())return false;
  const TopoDS_Shape& sub=stock->Shape();
  ref.kind=sub.ShapeType()==TopAbs_FACE?opad::Ref::Kind::Face:sub.ShapeType()==TopAbs_EDGE?opad::Ref::Kind::Edge:sub.ShapeType()==TopAbs_VERTEX?opad::Ref::Kind::Vertex:opad::Ref::Kind::Body;
  if(ref.kind==opad::Ref::Kind::Body)return false;
  ref.index=opad::subshape_index(ais->Shape(),sub);return true;
}
bool Viewport::hoveredSubShape(std::string& body, TopoDS_Shape& whole, TopoDS_Shape& sub, int& index) const {
  if (!m_initialised || !m_ctx->HasDetected()) return false;
  const auto object = m_ctx->DetectedInteractive();
  const auto found = m_nodeOf.find(object.get());
  const auto ais = Handle(AIS_Shape)::DownCast(object);
  const auto owner = Handle(StdSelect_BRepOwner)::DownCast(m_ctx->DetectedOwner());
  if (found == m_nodeOf.end() || ais.IsNull() || owner.IsNull() || !owner->HasShape()) return false;
  body = found->second;
  whole = ais->Shape();
  sub = owner->Shape();
  const auto known = Handle(SubShapeOwner)::DownCast(owner);
  index = known.IsNull() ? -1 : known->index();
  return true;
}
void Viewport::showBackdrop(const Handle(AIS_InteractiveObject)& obj) {
  if(!m_initialised||obj.IsNull())return;obj->SetZLayer(Graphic3d_ZLayerId_Default);m_ctx->Display(obj,3,-1,false);redrawScene();
}
bool Viewport::previewPlacement(const std::string& node, const opad::Mat4& world) {
  const auto it = m_items.find(node);
  const opad::Node* n = m_doc->scene.node(node);
  if (!m_initialised || it == m_items.end() || !n || !relocate(it->second, *n, world)) return false;
  redrawScene();
  return true;
}

void Viewport::endPlacementPreview(const std::string& node) {
  if (const auto it = m_items.find(node); it != m_items.end() && it->second.rigid) previewPlacement(node, it->second.world);
}

bool Viewport::shownPlacement(const std::string& node, opad::Mat4& world) const {
  const auto it = m_items.find(node);
  if (!m_initialised || it == m_items.end()) return false;
  world = opad::mat_from_trsf(it->second.ais->LocalTransformation());
  for (int r = 0; r < 3; ++r) world.at(r, 1) *= it->second.stretch;  // a stretched canvas's rectangle is that much taller
  return true;
}

opad::json Viewport::sectionState() const {return {{"enabled",m_sectionEnabled},{"origin",m_sectionOrigin},{"normal",m_sectionNormal},{"caps",m_sectionCaps}};}
void Viewport::restoreSection(const opad::json& state) {setSection(state.at("enabled").get<bool>(),state.at("origin").get<opad::Vec3>(),state.at("normal").get<opad::Vec3>(),state.at("caps").get<bool>());}
