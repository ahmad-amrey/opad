#include "CurveSamples.hpp"
#include <Prs3d_PointAspect.hxx>
#include "BodyShape.hpp"
#include "opad/cloud_edit.hpp"
#include <OSD_Parallel.hxx>
#include <chrono>
#include <string>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include "opad/geometry.hpp"
#include <Select3D_SensitiveTriangle.hxx>
#include <Select3D_SensitiveSegment.hxx>
#include <Select3D_SensitivePoint.hxx>

#include <AIS_DisplayMode.hxx>
#include <BRep_Tool.hxx>
#include <BRep_Builder.hxx>
#include <TopoDS_Compound.hxx>
#include <cmath>
#include <algorithm>
#include <atomic>
#include <tuple>
#include <BRepAdaptor_Curve.hxx>
#include <Select3D_SensitiveCurve.hxx>
#include <Select3D_SensitivePrimitiveArray.hxx>
#include <Select3D_SensitiveSet.hxx>
#include <Poly_Triangulation.hxx>
#include <SelectBasics_SelectingVolumeManager.hxx>
#include <TopTools_IndexedDataMapOfShapeListOfShape.hxx>
#include <Graphic3d_AspectFillArea3d.hxx>
#include <Graphic3d_AspectLine3d.hxx>
#include <Graphic3d_AspectMarker3d.hxx>
#include <Graphic3d_Group.hxx>
#include <Prs3d_LineAspect.hxx>
#include <Prs3d_Presentation.hxx>
#include <Prs3d_ShadingAspect.hxx>
#include <PrsMgr_PresentationManager.hxx>
#include <Select3D_SensitiveEntity.hxx>
#include <SelectMgr_Selection.hxx>
#include <SelectMgr_SensitiveEntity.hxx>
#include <StdPrs_ShadedShape.hxx>
#include <StdSelect_Shape.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Shape.hxx>

// Hover is OCCT's (one immediate structure). The selected state is drawn by the viewport instead: the stock
// owner builds one presentation per selected sub-shape, which takes seconds to minutes for a rubber band over
// thousands of them, and it draws in the parent's layer, so it never showed through what is in front.
namespace {
class CurvePresentation : public StdSelect_Shape {
 public:
  CurvePresentation(const TopoDS_Shape& shape,std::shared_ptr<const std::vector<gp_Pnt>> points)
    : StdSelect_Shape(shape),m_points(std::move(points)) {}
  void Compute(const Handle(PrsMgr_PresentationManager)&,const Handle(Prs3d_Presentation)& prs,Standard_Integer) override {
    auto line=new Graphic3d_ArrayOfSegments(int(m_points->size()-1)*2);
    for(size_t i=1;i<m_points->size();++i) {line->AddVertex((*m_points)[i-1]);line->AddVertex((*m_points)[i]);}
    auto group=prs->NewGroup();group->SetGroupPrimitivesAspect(myDrawer->WireAspect()->Aspect());group->AddPrimitiveArray(line);
  }
 private:
  std::shared_ptr<const std::vector<gp_Pnt>> m_points;
};

// A face's or an edge's hover on a zoom-refined body, from the refined mesh it is drawn with (BodyPrs::indexSubShapes): a
// face shaded from its own triangles (its outline in the wire mode), an edge along its refined points. The stock one comes
// from the base mesh, whose chords cut in and out of the finer surface when the hover is depth-tested.
class RefinedPresentation : public StdSelect_Shape {
 public:
  RefinedPresentation(const TopoDS_Shape& shape, std::vector<gp_Pnt> triangles, std::vector<std::shared_ptr<const std::vector<gp_Pnt>>> lines)
      : StdSelect_Shape(shape), m_triangles(std::move(triangles)), m_lines(std::move(lines)) {}
  void Compute(const Handle(PrsMgr_PresentationManager)&, const Handle(Prs3d_Presentation)& prs, Standard_Integer mode) override {
    if (mode == 1 && !m_triangles.empty()) {
      Handle(Graphic3d_ArrayOfTriangles) tris = new Graphic3d_ArrayOfTriangles(int(m_triangles.size()), 0, Graphic3d_ArrayFlags_VertexNormal);
      for (size_t i = 0; i + 2 < m_triangles.size(); i += 3) {
        const gp_Pnt &a = m_triangles[i], &b = m_triangles[i + 1], &c = m_triangles[i + 2];
        gp_Vec n = gp_Vec(a, b).Crossed(gp_Vec(a, c));
        if (n.Magnitude() > 1e-18) n.Normalize();
        else n = gp_Vec(0, 0, 1);
        for (const gp_Pnt* p : {&a, &b, &c}) tris->AddVertex(*p, gp_Dir(n));
      }
      Handle(Graphic3d_Group) group = prs->NewGroup();
      group->SetGroupPrimitivesAspect(myDrawer->ShadingAspect()->Aspect());
      group->AddPrimitiveArray(tris);
      return;
    }
    size_t segments = 0;
    for (const auto& line : m_lines)
      if (line && line->size() > 1) segments += line->size() - 1;
    if (segments == 0) return;
    Handle(Graphic3d_ArrayOfSegments) lines = new Graphic3d_ArrayOfSegments(int(segments * 2));
    for (const auto& line : m_lines)
      if (line)
        for (size_t i = 1; i < line->size(); ++i) {
          lines->AddVertex((*line)[i - 1]);
          lines->AddVertex((*line)[i]);
        }
    Handle(Graphic3d_Group) group = prs->NewGroup();
    group->SetGroupPrimitivesAspect(myDrawer->WireAspect()->Aspect());
    group->AddPrimitiveArray(lines);
  }

 private:
  std::vector<gp_Pnt> m_triangles;
  std::vector<std::shared_ptr<const std::vector<gp_Pnt>>> m_lines;
};

// The free edges of a big body as one picking entity: their sampled segments under one BVH, built on the mesh worker.
class SegmentSet : public Select3D_SensitiveSet {
  DEFINE_STANDARD_RTTI_INLINE(SegmentSet, Select3D_SensitiveSet)
 public:
  explicit SegmentSet(std::vector<gp_Pnt> pairs) : Select3D_SensitiveSet(nullptr), m_points(std::move(pairs)) {
    m_order.resize(m_points.size() / 2);
    for (size_t i = 0; i < m_order.size(); ++i) m_order[i] = int(i);
    gp_XYZ sum(0, 0, 0);
    for (const auto& p : m_points) {
      m_box.Add(SelectMgr_Vec3(p.X(), p.Y(), p.Z()));
      sum += p.XYZ();
    }
    if (!m_points.empty()) m_center = gp_Pnt(sum / double(m_points.size()));
  }
  Standard_Integer Size() const override { return int(m_order.size()); }
  Select3D_BndBox3d Box(const Standard_Integer i) const override {
    const gp_Pnt &a = first(i), &b = second(i);
    return Select3D_BndBox3d(SelectMgr_Vec3(std::min(a.X(), b.X()), std::min(a.Y(), b.Y()), std::min(a.Z(), b.Z())),
                             SelectMgr_Vec3(std::max(a.X(), b.X()), std::max(a.Y(), b.Y()), std::max(a.Z(), b.Z())));
  }
  Standard_Real Center(const Standard_Integer i, const Standard_Integer axis) const override {
    return (first(i).Coord(axis + 1) + second(i).Coord(axis + 1)) / 2;
  }
  void Swap(const Standard_Integer i, const Standard_Integer j) override { std::swap(m_order[size_t(i)], m_order[size_t(j)]); }
  Select3D_BndBox3d BoundingBox() override { return m_box; }
  gp_Pnt CenterOfGeometry() const override { return m_center; }
  Standard_Integer NbSubElements() const override { return Size(); }

 protected:
  Standard_Boolean overlapsElement(SelectBasics_PickResult& result, SelectBasics_SelectingVolumeManager& volume, Standard_Integer i,
                                   Standard_Boolean inside) override {
    return inside || volume.OverlapsSegment(first(i), second(i), result);
  }
  Standard_Boolean elementIsInside(SelectBasics_SelectingVolumeManager& volume, Standard_Integer i, Standard_Boolean inside) override {
    if (inside) return true;
    if (volume.GetActiveSelectionType() == SelectMgr_SelectionType_Polyline) {
      SelectBasics_PickResult unused;
      return volume.OverlapsSegment(first(i), second(i), unused);
    }
    return volume.OverlapsPoint(first(i)) && volume.OverlapsPoint(second(i));
  }
  Standard_Real distanceToCOG(SelectBasics_SelectingVolumeManager& volume) override { return volume.DistToGeometryCenter(m_center); }

  const gp_Pnt& first(int i) const { return m_points[size_t(m_order[size_t(i)]) * 2]; }
  const gp_Pnt& second(int i) const { return m_points[size_t(m_order[size_t(i)]) * 2 + 1]; }
  std::vector<gp_Pnt> m_points;  // segment s: 2s, 2s + 1
  std::vector<int> m_order;      // the BVH's order of the segments
  Select3D_BndBox3d m_box;
  gp_Pnt m_center;
};

// How close the segment ab comes to the pick ray (from its near to its far point).
// Where the ray from `eye` towards `away` meets triangle p (Moller-Trumbore): the distance from the eye, or < 0 when it
// misses. The exact triangle under the pointer, unlike the selecting volume's tests, which take its pixel tolerance.
double rayHitsTriangle(const gp_Pnt& eye, const gp_Pnt& away, const gp_Pnt (&p)[3]) {
  const gp_Vec dir(eye, away);
  const double length = dir.Magnitude();
  if (length < 1e-300) return -1;
  const gp_Vec d = dir / length, e1(p[0], p[1]), e2(p[0], p[2]);
  const gp_Vec h = d.Crossed(e2);
  const double a = e1.Dot(h);
  if (std::fabs(a) < 1e-300) return -1;
  const gp_Vec s(p[0], eye);
  const double u = s.Dot(h) / a;
  if (u < -1e-9 || u > 1 + 1e-9) return -1;
  const gp_Vec q = s.Crossed(e1);
  const double v = d.Dot(q) / a;
  if (v < -1e-9 || u + v > 1 + 1e-9) return -1;
  const double t = e2.Dot(q) / a;
  return t >= 0 ? t : -1;
}

double rayDistance(const gp_Pnt& eye, const gp_Pnt& away, const gp_Pnt& a, const gp_Pnt& b, gp_Pnt* nearest = nullptr) {
  const gp_Vec u(eye, away), v(a, b), w(a, eye);
  const double uu = u.Dot(u), uv = u.Dot(v), vv = v.Dot(v), uw = u.Dot(w), vw = v.Dot(w), det = uu * vv - uv * uv;
  double t = det > 1e-18 * uu * vv ? (uu * vw - uv * uw) / det : (vv > 0 ? vw / vv : 0);  // along the segment
  t = std::clamp(t, 0.0, 1.0);
  const gp_Pnt on = a.Translated(v * t);
  if (nearest) *nearest = on;
  const double along = uu > 0 ? gp_Vec(eye, on).Dot(u) / uu : 0;
  return on.Distance(eye.Translated(u * along));
}

// A group of a big drawing layer's edges or vertices (UI-42), built on the mesh worker; GroupSensitive puts each body's
// owners on it.
class PickGroup {
 public:
  virtual ~PickGroup() = default;
  virtual int firstOrdinal() const = 0;
  // A point pick: the ordinal of the one nearest the pointer's ray among those in reach, -1 for none.
  virtual int pick(SelectBasics_SelectingVolumeManager& volume, SelectBasics_PickResult& result) = 0;
  // A box or polygon: the ordinals of the ones it takes (an edge crossing: any part; window: all of it).
  virtual void take(SelectBasics_SelectingVolumeManager& volume, std::vector<int>& out) const = 0;
};

// One group of a big drawing layer's edges (BodyPrs::edgeGroups): their sampled segments under one BVH and the edge each
// one belongs to.
class EdgeGroupSet : public SegmentSet, public PickGroup {
  DEFINE_STANDARD_RTTI_INLINE(EdgeGroupSet, SegmentSet)
 public:
  struct Edge { int ordinal, first, count; Select3D_BndBox3d box; };
  EdgeGroupSet(std::vector<gp_Pnt> pairs, std::vector<int> edgeOf, std::vector<Edge> edges)
      : SegmentSet(std::move(pairs)), m_edgeOf(std::move(edgeOf)), m_edges(std::move(edges)) {}
  int firstOrdinal() const override { return m_edges.front().ordinal; }
  int pick(SelectBasics_SelectingVolumeManager& volume, SelectBasics_PickResult& result) override {
    m_best = -1;
    m_bestDistance = RealLast();
    if (!Select3D_SensitiveSet::Matches(volume, result) || m_best < 0) return -1;
    return m_edges[size_t(m_edgeOf[size_t(m_best)])].ordinal;
  }
  void take(SelectBasics_SelectingVolumeManager& volume, std::vector<int>& out) const override {
    const bool crossing = volume.IsOverlapAllowed(), polyline = volume.GetActiveSelectionType() == SelectMgr_SelectionType_Polyline;
    SelectBasics_PickResult unused;
    for (const Edge& e : m_edges) {
      bool inside = false;
      if (!volume.OverlapsBox(e.box.CornerMin(), e.box.CornerMax(), &inside)) continue;
      bool hit = inside;
      for (int s = e.first; !hit && crossing && s < e.first + e.count; ++s) hit = volume.OverlapsSegment(m_points[size_t(s) * 2], m_points[size_t(s) * 2 + 1], unused);
      if (!hit && !crossing) {
        hit = true;
        for (int s = e.first; hit && s < e.first + e.count; ++s) {
          const gp_Pnt &a = m_points[size_t(s) * 2], &b = m_points[size_t(s) * 2 + 1];
          hit = polyline ? volume.OverlapsSegment(a, b, unused) : volume.OverlapsPoint(a) && volume.OverlapsPoint(b);
        }
      }
      if (hit) out.push_back(e.ordinal);
    }
  }

 protected:
  Standard_Boolean overlapsElement(SelectBasics_PickResult& result, SelectBasics_SelectingVolumeManager& volume, Standard_Integer i,
                                   Standard_Boolean inside) override {
    if (!SegmentSet::overlapsElement(result, volume, i, inside)) return false;
    if (volume.GetActiveSelectionType() == SelectMgr_SelectionType_Point) {
      const double d = rayDistance(volume.GetNearPickedPnt(), volume.GetFarPickedPnt(), first(i), second(i));
      if (d < m_bestDistance) {
        m_bestDistance = d;
        m_best = m_order[size_t(i)];
      }
    }
    return true;
  }

 private:
  std::vector<int> m_edgeOf;  // segment -> index into m_edges
  std::vector<Edge> m_edges;
  int m_best = -1;  // the segment nearest the ray in the last point pick (UI thread only)
  double m_bestDistance = 0;
};

// One group of a big drawing layer's vertices (BodyPrs::vertexGroups): their points under one BVH, with their ordinals.
class VertexGroupSet : public Select3D_SensitiveSet, public PickGroup {
  DEFINE_STANDARD_RTTI_INLINE(VertexGroupSet, Select3D_SensitiveSet)
 public:
  VertexGroupSet(std::vector<gp_Pnt> points, std::vector<int> ordinals)
      : Select3D_SensitiveSet(nullptr), m_points(std::move(points)), m_ordinals(std::move(ordinals)), m_order(m_points.size()) {
    gp_XYZ sum(0, 0, 0);
    for (size_t i = 0; i < m_points.size(); ++i) {
      m_order[i] = int(i);
      m_box.Add(SelectMgr_Vec3(m_points[i].X(), m_points[i].Y(), m_points[i].Z()));
      sum += m_points[i].XYZ();
    }
    if (!m_points.empty()) m_center = gp_Pnt(sum / double(m_points.size()));
    SetSensitivityFactor(12);  // as OCCT's Select3D_SensitivePoint: a vertex is a target that small
  }
  Standard_Integer Size() const override { return int(m_order.size()); }
  Select3D_BndBox3d Box(const Standard_Integer i) const override {
    const gp_Pnt& p = at(i);
    return Select3D_BndBox3d(SelectMgr_Vec3(p.X(), p.Y(), p.Z()), SelectMgr_Vec3(p.X(), p.Y(), p.Z()));
  }
  Standard_Real Center(const Standard_Integer i, const Standard_Integer axis) const override { return at(i).Coord(axis + 1); }
  void Swap(const Standard_Integer i, const Standard_Integer j) override { std::swap(m_order[size_t(i)], m_order[size_t(j)]); }
  Select3D_BndBox3d BoundingBox() override { return m_box; }
  gp_Pnt CenterOfGeometry() const override { return m_center; }
  Standard_Integer NbSubElements() const override { return Size(); }
  int firstOrdinal() const override { return m_ordinals.front(); }
  int pick(SelectBasics_SelectingVolumeManager& volume, SelectBasics_PickResult& result) override {
    m_best = -1;
    m_bestDistance = RealLast();
    if (!Select3D_SensitiveSet::Matches(volume, result) || m_best < 0) return -1;
    return m_ordinals[size_t(m_best)];
  }
  void take(SelectBasics_SelectingVolumeManager& volume, std::vector<int>& out) const override {
    if (!volume.OverlapsBox(m_box.CornerMin(), m_box.CornerMax())) return;
    for (size_t i = 0; i < m_points.size(); ++i)
      if (volume.OverlapsPoint(m_points[i])) out.push_back(m_ordinals[i]);
  }

 protected:
  Standard_Boolean overlapsElement(SelectBasics_PickResult& result, SelectBasics_SelectingVolumeManager& volume, Standard_Integer i,
                                   Standard_Boolean inside) override {
    if (!inside && !volume.OverlapsPoint(at(i), result)) return false;
    if (volume.GetActiveSelectionType() == SelectMgr_SelectionType_Point) {
      const double d = rayDistance(volume.GetNearPickedPnt(), volume.GetFarPickedPnt(), at(i), at(i));
      if (d < m_bestDistance) {
        m_bestDistance = d;
        m_best = m_order[size_t(i)];
      }
    }
    return true;
  }
  Standard_Boolean elementIsInside(SelectBasics_SelectingVolumeManager& volume, Standard_Integer i, Standard_Boolean inside) override {
    return inside || volume.OverlapsPoint(at(i));
  }
  Standard_Real distanceToCOG(SelectBasics_SelectingVolumeManager& volume) override { return volume.DistToGeometryCenter(m_center); }

 private:
  const gp_Pnt& at(int i) const { return m_points[size_t(m_order[size_t(i)])]; }
  std::vector<gp_Pnt> m_points;
  std::vector<int> m_ordinals, m_order;  // m_order: the BVH's order of the points
  Select3D_BndBox3d m_box;
  gp_Pnt m_center;
  int m_best = -1;  // the point nearest the ray in the last point pick (UI thread only)
  double m_bestDistance = 0;
};

// Faces + edges above which a body's picking is built on the worker (BodyPrs::whole / edgeSensitives / edgeGroups).
constexpr int kBigBody = 3000;
constexpr size_t kEdgeGroup = 256;  // edges (or vertices) per group

// The Morton order of points in a box: groups of consecutive ones lie near each other.
std::vector<std::pair<uint64_t, int>> mortonOrder(const std::vector<std::pair<gp_XYZ, int>>& points, const Bnd_Box& bounds) {
  double x0 = 0, y0 = 0, z0 = 0, x1 = 1, y1 = 1, z1 = 1;
  if (!bounds.IsVoid()) bounds.Get(x0, y0, z0, x1, y1, z1);
  auto spread = [](uint64_t v) {  // 10 bits, two zeros after each
    v &= 0x3ff;
    v = (v | v << 16) & 0x30000ff;
    v = (v | v << 8) & 0x300f00f;
    v = (v | v << 4) & 0x30c30c3;
    return (v | v << 2) & 0x9249249;
  };
  auto cell = [](double v, double lo, double hi) { return uint64_t(std::clamp((v - lo) / std::max(hi - lo, 1e-12), 0.0, 1.0) * 1023); };
  std::vector<std::pair<uint64_t, int>> order;
  order.reserve(points.size());
  for (const auto& [c, index] : points)
    order.emplace_back(spread(cell(c.X(), x0, x1)) | spread(cell(c.Y(), y0, y1)) << 1 | spread(cell(c.Z(), z0, z1)) << 2, index);
  std::sort(order.begin(), order.end());
  return order;
}
}

namespace {
std::atomic<int>& stockWireframeCount() {
  static std::atomic<int> count{0};
  return count;
}
}  // namespace

int BodyShape::stockWireframes() { return stockWireframeCount(); }

bool BodyShape::setHiddenLine(bool on, const Quantity_Color& face, const Quantity_Color& edge) {
  if (on == m_hiddenLine && (!on || (face.IsEqual(m_hiddenFace) && edge.IsEqual(m_hiddenEdge)))) return false;
  m_hiddenLine = on;
  m_hiddenFace = face;
  m_hiddenEdge = edge;
  return true;
}

HoverLines& HoverLines::current() {
  static HoverLines lines;
  return lines;
}

namespace {
// A curve body's lines at one width, coloured by the highlight it is drawn with: the hover's core and rim (HoverLines).
class HoverLinesPrs : public AIS_InteractiveObject {
 public:
  HoverLinesPrs(Handle(Graphic3d_ArrayOfSegments) segments, float width) : m_segments(std::move(segments)), m_width(width) {}
 protected:
  void Compute(const Handle(PrsMgr_PresentationManager)&, const Handle(Prs3d_Presentation)& prs, const Standard_Integer) override {
    Handle(Graphic3d_Group) g = prs->NewGroup();
    g->SetGroupPrimitivesAspect(new Graphic3d_AspectLine3d(Quantity_NOC_WHITE, Aspect_TOL_SOLID, m_width));
    g->AddPrimitiveArray(m_segments);
  }
  void ComputeSelection(const Handle(SelectMgr_Selection)&, const Standard_Integer) override {}
 private:
  Handle(Graphic3d_ArrayOfSegments) m_segments;
  float m_width;
};

// Draws `prs` as the owner's hover draws its own (same layer, placement and immediate list), coloured by `style`.
void hoverAlike(const Handle(PrsMgr_PresentationManager)& pm, const Handle(PrsMgr_PresentableObject)& prs, const Handle(Prs3d_Drawer)& style,
                const Handle(Prs3d_Drawer)& hover, const Handle(SelectMgr_SelectableObject)& selectable, const gp_Trsf& placement) {
  prs->SetZLayer(selectable->ZLayer());
  prs->SetTransformPersistence(selectable->TransformPersistence());
  prs->SetLocalTransformation(placement);
  pm->Color(prs, style, 0, selectable, hover->ZLayer() != Graphic3d_ZLayerId_UNKNOWN ? hover->ZLayer() : selectable->ZLayer());
}
}  // namespace

void SubShapeOwner::HilightWithColor(const Handle(PrsMgr_PresentationManager)& pm, const Handle(Prs3d_Drawer)& style, const Standard_Integer mode) {
  if(pm->IsImmediateModeOn()) {
    if(curve && curve->size()>1 && myPrsSh.IsNull()) myPrsSh=new CurvePresentation(myShape,curve);
    // The hover from the arrays the body is drawn with (made again when they change: the zoom refinement's).
    const auto body=Handle(BodyShape)::DownCast(Selectable());
    const BodyPrs* refined=body.IsNull() ? nullptr : body->drawnIndex();
    if(!curve && !myShape.IsNull() && refined!=m_hoverFrom && (refined || !myPrsSh.IsNull())) {
      if(!myPrsSh.IsNull()) pm->Erase(myPrsSh,mode);
      myPrsSh.Nullify();
      if(!m_rim.IsNull()) {pm->Erase(m_rim);m_rim.Nullify();}
      m_hoverFrom=refined;
      if(refined && (myShape.ShapeType()==TopAbs_FACE || myShape.ShapeType()==TopAbs_EDGE)) {
        std::vector<gp_Pnt> triangles;
        std::vector<std::shared_ptr<const std::vector<gp_Pnt>>> lines;
        TopTools_IndexedMapOfShape edges;
        TopExp::MapShapes(body->Shape(),TopAbs_EDGE,edges);
        if(myShape.ShapeType()==TopAbs_FACE) {
          refined->faceTrianglesOf(m_index,triangles);
          for(TopExp_Explorer e(myShape,TopAbs_EDGE);e.More();e.Next()) if(auto line=refined->edgeLineOf(edges.FindIndex(e.Current())-1)) lines.push_back(line);
        } else if(auto line=refined->edgeLineOf(m_index)) {
          lines.push_back(line);
        }
        if(!triangles.empty() || !lines.empty()) myPrsSh=new RefinedPresentation(myShape,std::move(triangles),std::move(lines));
      }
    }
    // On a light background an edge's white hover gets a darker rim under it, drawn first (HoverLines).
    if(const auto& rim=HoverLines::current().rim; !rim.IsNull() && HasSelectable() && !myShape.IsNull() && myShape.ShapeType()==TopAbs_EDGE) {
      if(m_rim.IsNull()) {
        const auto line=curve && curve->size()>1 ? curve : refined ? refined->edgeLineOf(m_index) : nullptr;  // the refined line's too
        Handle(StdSelect_Shape) wide=line && line->size()>1 ? Handle(StdSelect_Shape)(new CurvePresentation(myShape,line)) : new StdSelect_Shape(myShape);
        wide->Attributes()->SetLink(rim);
        m_rim=wide;
      }
      hoverAlike(pm,m_rim,rim,style,Selectable(),Location());
    }
    StdSelect_BRepOwner::HilightWithColor(pm,style,mode);
  }
}

void SubShapeOwner::Unhilight(const Handle(PrsMgr_PresentationManager)& pm, const Standard_Integer mode) {
  if (!myPrsSh.IsNull()) StdSelect_BRepOwner::Unhilight(pm, mode);  // with no presentation the base un-highlights the whole body
  if (!m_rim.IsNull()) pm->Unhighlight(m_rim);
}

void SubHighlight::Compute(const Handle(PrsMgr_PresentationManager)&, const Handle(Prs3d_Presentation)& prs, const Standard_Integer) {
  const GlowStyle& s = m_style;
  auto translucent = [](const Handle(Graphic3d_Aspects)& aspect, const Quantity_Color& color, float alpha) {
    aspect->SetInteriorColor(Quantity_ColorRGBA(color, alpha));
    if (alpha < 1) aspect->SetAlphaMode(Graphic3d_AlphaMode_Blend);  // else drawn in order with the opaque ones, under the core
    return aspect;
  };
  if (!m_triangles.empty()) {
    Handle(Graphic3d_AspectFillArea3d) fill = new Graphic3d_AspectFillArea3d();
    fill->SetInteriorStyle(Aspect_IS_SOLID);
    fill->SetShadingModel(Graphic3d_TypeOfShadingModel_Unlit);  // a flat tint: the arrays carry no normals
    Handle(Graphic3d_Group) g = prs->NewGroup();
    g->SetGroupPrimitivesAspect(translucent(fill, s.fill, s.fillAlpha));
    for (const auto& a : m_triangles) g->AddPrimitiveArray(a);
  }
  if (!m_segments.empty()) {  // the core over a wider halo
    Handle(Graphic3d_Group) halo = prs->NewGroup();
    halo->SetGroupPrimitivesAspect(translucent(new Graphic3d_AspectLine3d(s.halo, Aspect_TOL_SOLID, s.haloWidth), s.halo, s.haloAlpha));
    for (const auto& a : m_segments) halo->AddPrimitiveArray(a);
    Handle(Graphic3d_Group) g = prs->NewGroup();
    g->SetGroupPrimitivesAspect(new Graphic3d_AspectLine3d(s.edge, Aspect_TOL_SOLID, s.edgeWidth));
    for (const auto& a : m_segments) g->AddPrimitiveArray(a);
  }
  if (!m_points.empty()) {
    Handle(Graphic3d_Group) halo = prs->NewGroup();
    halo->SetGroupPrimitivesAspect(translucent(new Graphic3d_AspectMarker3d(Aspect_TOM_BALL, s.halo, s.pointHalo), s.halo, s.haloAlpha));
    for (const auto& a : m_points) halo->AddPrimitiveArray(a);
    Handle(Graphic3d_Group) g = prs->NewGroup();
    g->SetGroupPrimitivesAspect(new Graphic3d_AspectMarker3d(Aspect_TOM_BALL, s.edge, s.point));
    for (const auto& a : m_points) g->AddPrimitiveArray(a);
  }
}

namespace {
// Orbit fallback asks whether a screen region contains any geometry, not which
// triangles it contains. OCCT's ordinary area selection enumerates all matching
// primitives, making the first large region expensive on detailed models.
class NavigationTriangles : public Select3D_SensitivePrimitiveArray {
 public:
  NavigationTriangles() : Select3D_SensitivePrimitiveArray(nullptr) {}
  Standard_Boolean Matches(SelectBasics_SelectingVolumeManager& volume, SelectBasics_PickResult& result) override {
    if (volume.GetActiveSelectionType() == SelectMgr_SelectionType_Point || !volume.IsOverlapAllowed())
      return Select3D_SensitivePrimitiveArray::Matches(volume, result);
    if (Size() == 0) return false;
    const auto& tree = myContent.GetBVH();  // already built by the mesh worker
    std::vector<int> pending{0};
    while (!pending.empty()) {
      const int node = pending.back(); pending.pop_back();
      if (!volume.OverlapsBox(tree->MinPoint(node), tree->MaxPoint(node))) continue;
      const auto& data = tree->NodeInfoBuffer()[node];
      if (data.x() == 0) {
        pending.push_back(data.y()); pending.push_back(data.z());
      } else {
        for (int element = data.y(); element <= data.z(); ++element) {
          if (overlapsElement(result, volume, element, false)) {
            myDetectedIdx = element;
            result.SetDistToGeomCenter(distanceToCOG(volume));
            return true;
          }
        }
      }
    }
    return false;
  }
};
}

void BodyPrs::buildSegmentRuns() {
  const size_t n = drawingSegments.size() / 2;
  segmentOrder.clear();
  segmentRuns.clear();
  if (n == 0) return;
  Bnd_Box all;
  for (const gp_Pnt& p : drawingSegments) all.Add(p);
  const gp_Pnt lo = all.CornerMin(), hi = all.CornerMax();
  auto spread = [](uint32_t v) {  // 10 bits to every third bit
    v &= 0x3ff;
    v = (v | (v << 16)) & 0x030000ff;
    v = (v | (v << 8)) & 0x0300f00f;
    v = (v | (v << 4)) & 0x030c30c3;
    return (v | (v << 2)) & 0x09249249;
  };
  auto cell = [](double v, double a, double b) { return b - a > 1e-12 ? static_cast<uint32_t>(std::clamp((v - a) / (b - a), 0.0, 1.0) * 1023) : 0u; };
  std::vector<std::pair<uint32_t, uint32_t>> keys(n);
  for (size_t i = 0; i < n; ++i) {
    const gp_Pnt m((drawingSegments[2 * i].XYZ() + drawingSegments[2 * i + 1].XYZ()) / 2);
    keys[i] = {spread(cell(m.X(), lo.X(), hi.X())) | spread(cell(m.Y(), lo.Y(), hi.Y())) << 1 | spread(cell(m.Z(), lo.Z(), hi.Z())) << 2, static_cast<uint32_t>(i)};
  }
  std::sort(keys.begin(), keys.end());
  segmentOrder.reserve(n);
  for (const auto& k : keys) segmentOrder.push_back(k.second);
  constexpr size_t kRun = 256;
  for (size_t first = 0; first < n; first += kRun) {
    SegmentRun run;
    run.first = first;
    run.count = std::min(kRun, n - first);
    for (size_t k = first; k < first + run.count; ++k) {
      run.box.Add(drawingSegments[2 * segmentOrder[k]]);
      run.box.Add(drawingSegments[2 * segmentOrder[k] + 1]);
    }
    segmentRuns.push_back(run);
  }
}

opad::MeshingReport BodyPrs::meshForDisplay(const TopoDS_Shape& shape, double deflection) {
  if (opad::cloud::is_cloud(shape)) return {};  // points: nothing to mesh
  const auto report = opad::mesh_shape(shape, deflection);
  opad::straighten_ruled_faces(shape);  // extruded walls stay upright seen along the extrusion (TODO 10 A1)
  return report;
}

void BodyPrs::buildNavigation() {
  if (triangles.IsNull() || !navigation.IsNull()) return;
  Handle(Select3D_SensitivePrimitiveArray) set = new NavigationTriangles();
  if (set->InitTriangulation(triangles->Attributes(), triangles->Indices(), TopLoc_Location())) {
    set->BVH();
    navigation = set;
  }
}

void BodyPrs::indexSubShapes(const TopoDS_Shape& meshed) {
  faceTriangles.clear();
  edgeLines.clear();
  if (triangles.IsNull()) return;
  // StdPrs_ShadedShape::FillTriangles takes the faces in the explorer's order, each face's triangles one after the other;
  // the face ordinals are the map's. Checked against the array: anything else and the index stays empty.
  TopTools_IndexedMapOfShape faces;
  TopExp::MapShapes(meshed, TopAbs_FACE, faces);
  std::vector<std::pair<int, int>> ranges(size_t(faces.Extent()), {0, 0});
  int at = 0;
  for (TopExp_Explorer e(meshed, TopAbs_FACE); e.More(); e.Next()) {
    TopLoc_Location loc;
    const Handle(Poly_Triangulation) t = BRep_Tool::Triangulation(TopoDS::Face(e.Current()), loc);
    if (t.IsNull()) continue;
    if (const int index = faces.FindIndex(e.Current()); index > 0 && ranges[size_t(index - 1)].second == 0) ranges[size_t(index - 1)] = {at, t->NbTriangles()};
    at += t->NbTriangles();
  }
  if (size_t(at) != triangleCount()) return;
  faceTriangles = std::move(ranges);
  TopTools_IndexedMapOfShape edges;
  TopExp::MapShapes(meshed, TopAbs_EDGE, edges);
  edgeLines.resize(size_t(edges.Extent()));
  for (int i = 1; i <= edges.Extent(); ++i)
    if (!BRep_Tool::Degenerated(TopoDS::Edge(edges(i)))) edgeLines[size_t(i - 1)] = std::make_shared<const std::vector<gp_Pnt>>(edgePolyline(TopoDS::Edge(edges(i))));
}

void BodyPrs::faceTrianglesOf(int ordinal, std::vector<gp_Pnt>& out) const {
  if (ordinal < 0 || size_t(ordinal) >= faceTriangles.size() || triangles.IsNull()) return;
  const auto [first, count] = faceTriangles[size_t(ordinal)];
  for (int t = first; t < first + count; ++t)
    for (int k = 1; k <= 3; ++k) out.push_back(triangles->Vertice(triangles->Edge(3 * t + k)));
}

std::shared_ptr<const std::vector<gp_Pnt>> BodyPrs::edgeLineOf(int ordinal) const {
  return ordinal >= 0 && size_t(ordinal) < edgeLines.size() ? edgeLines[size_t(ordinal)] : nullptr;
}

size_t BodyPrs::triangleCount() const {
  if (triangles.IsNull()) return 0;
  return size_t(triangles->EdgeNumber() > 0 ? triangles->EdgeNumber() : triangles->VertexNumber()) / 3;
}

std::shared_ptr<BodyPrs> BodyPrs::build(const TopoDS_Shape& meshedProto, const Bnd_Box& box, bool drawingOnly, bool drawing,
                                        std::shared_ptr<const opad::FaceColors> faceColors) {
  if (opad::cloud::is_cloud(meshedProto)) return buildCloud(meshedProto, box, drawingOnly);
  auto p = std::make_shared<BodyPrs>();
  p->box = box;
  auto clock = std::chrono::steady_clock::now();
  std::string phases;  // where a big body's time went (BodyPrs::log)
  auto phase = [&](const char* what) {
    const auto now = std::chrono::steady_clock::now();
    phases += (phases.empty() ? "" : ", ") + std::string(what) + " " + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(now - clock).count()) + " ms";
    clock = now;
  };
  p->triangles = StdPrs_ShadedShape::FillTriangles(meshedProto);
  p->boundaries = StdPrs_ShadedShape::FillFaceBoundaries(meshedProto);
  phase("arrays");
  if (faceColors && !faceColors->empty() && !p->triangles.IsNull()) {
    // The faces by colour (index 0: the body's own), each group's triangles filled as the whole body's are.
    TopTools_IndexedMapOfShape faces;
    TopExp::MapShapes(meshedProto, TopAbs_FACE, faces);
    BRep_Builder builder;
    std::vector<TopoDS_Compound> groups(faceColors->colors.size() + 1);
    std::vector<bool> used(groups.size(), false);
    for (auto& g : groups) builder.MakeCompound(g);
    for (int i = 1; i <= faces.Extent(); ++i) {
      const size_t group = size_t(faceColors->at(i - 1) + 1);
      builder.Add(groups[group], faces(i));
      used[group] = true;
    }
    p->faceColors = faceColors;
    if (used[0]) p->own = StdPrs_ShadedShape::FillTriangles(groups[0]);
    for (size_t g = 1; g < groups.size(); ++g) {
      if (!used[g]) continue;
      const auto& c = faceColors->colors[g - 1];
      if (auto t = StdPrs_ShadedShape::FillTriangles(groups[g]); !t.IsNull()) p->painted.push_back({Quantity_Color(c[0], c[1], c[2], Quantity_TOC_sRGB), t});
    }
  }
  if (drawingOnly) {
    p->closed = false;
    for (TopExp_Explorer e(meshedProto, TopAbs_SHELL); e.More(); e.Next()) {
      p->closed = true;
      if (!BRep_Tool::IsClosed(e.Current())) { p->closed = false; break; }
    }
    if (meshedProto.ShapeType() > TopAbs_SHELL) p->closed = false;
    return p;
  }
  p->buildNavigation();
  phase("navigation");
  const bool mesh = opad::is_mesh_shape(meshedProto);
  if (mesh) {
    p->buildMeshPick(meshedProto);
    phase("mesh picking");
  }
  TopTools_IndexedMapOfShape edges;
  TopExp::MapShapes(meshedProto, TopAbs_EDGE, edges);
  // A big body (a drawing layer of text and lines: thousands of faces and edges) gets its picking built here as well:
  // OCCT builds one sensitive per face and edge on the UI thread when a selection mode is activated (0.85 s for a
  // DWG's text layer). Its edges are sampled for that, as a line-only body's always are.
  int faceCount = 0;
  for (TopExp_Explorer f(meshedProto, TopAbs_FACE); f.More() && faceCount <= kBigBody; f.Next()) ++faceCount;
  const bool big = faceCount + edges.Extent() > kBigBody;
  for (int i = 1; i <= edges.Extent(); ++i) {
    if (BRep_Tool::Degenerated(TopoDS::Edge(edges(i)))) continue;
    BRepAdaptor_Curve curve(TopoDS::Edge(edges(i)));
    if (p->triangles.IsNull() || big) {
      const double span=box.IsVoid()?1.0:std::sqrt(box.SquareExtent());
      auto samples=std::make_shared<const std::vector<gp_Pnt>>(curveSamples(TopoDS::Edge(edges(i)),std::max(1e-6,span*1e-5)));
      p->curves[i-1]=samples;
      if (p->triangles.IsNull())
        for(size_t j=1;j<samples->size();++j) {p->drawingSegments.push_back((*samples)[j-1]);p->drawingSegments.push_back((*samples)[j]);}
    }
    if (curve.GetType() != GeomAbs_Circle) continue;
    TColgp_Array1OfPnt points(1, 257);
    for (int j = 1; j <= points.Length(); ++j)
      points(j) = curve.Value(curve.FirstParameter() + (curve.LastParameter() - curve.FirstParameter()) * (j - 1) / 256.0);
    Handle(Select3D_SensitiveCurve) sensitive = new Select3D_SensitiveCurve(nullptr, points);
    sensitive->BVH();
    p->circles.emplace(i - 1, Circle{edges(i), curve.Circle().Location(), sensitive,-1,0,0,{}});
  }
  // STEP often splits a closed circle at seam vertices. Group co-circular arcs only
  // when their angular intervals cover a complete revolution (overlaps don't count twice).
  std::map<std::array<long long, 7>, std::vector<int>> groups;
  for (const auto& [index, entry] : p->circles) {
    const gp_Circ c = BRepAdaptor_Curve(TopoDS::Edge(entry.edge)).Circle();
    gp_Dir axis = c.Axis().Direction();
    if (axis.Z() < 0 || (axis.Z() == 0 && (axis.Y() < 0 || (axis.Y() == 0 && axis.X() < 0)))) axis.Reverse();
    auto q = [](double x) { return std::llround(x * 1e6); };
    groups[{q(c.Location().X()), q(c.Location().Y()), q(c.Location().Z()), q(c.Radius()), q(axis.X()), q(axis.Y()), q(axis.Z())}].push_back(index);
  }
  for (const auto& [key, indices] : groups) {
    if (indices.size() < 2) continue;
    const gp_Circ base = BRepAdaptor_Curve(TopoDS::Edge(p->circles.at(indices.front()).edge)).Circle();
    std::vector<std::pair<double, double>> spans;
    for (int index : indices) {
      BRepAdaptor_Curve curve(TopoDS::Edge(p->circles.at(index).edge));
      const bool same = curve.Circle().Axis().Direction().Dot(base.Axis().Direction()) > 0;
      gp_Vec v(base.Location(), curve.Value(same ? curve.FirstParameter() : curve.LastParameter()));
      double start = std::atan2(v.Dot(gp_Vec(base.Position().YDirection())), v.Dot(gp_Vec(base.Position().XDirection())));
      if (start < 0) start += 2 * M_PI;
      const double end = start + std::min(2 * M_PI, std::abs(curve.LastParameter() - curve.FirstParameter()));
      spans.emplace_back(start, std::min(end, 2 * M_PI));
      if (end > 2 * M_PI) spans.emplace_back(0, end - 2 * M_PI);
    }
    std::sort(spans.begin(), spans.end());
    double reach = 0; bool closed = true;
    for (auto [first, last] : spans) { if (first > reach + 1e-7) { closed = false; break; } reach = std::max(reach, last); }
    if (!closed || reach < 2 * M_PI - 1e-7) continue;
    TopoDS_Compound whole; BRep_Builder builder; builder.MakeCompound(whole);
    for (int index : indices) builder.Add(whole, p->circles.at(index).edge);
    for (int index : indices) { p->circles.at(index).edge = whole; p->circles.at(index).canonical = indices.front(); }
  }
  for(auto& [id,c]:p->circles) {
    // Grouped circular arcs keep the radius of their canonical analytic edge.
    BRepAdaptor_Curve curve(TopoDS::Edge(edges(id+1))); c.radius=curve.Circle().Radius();
  }
  phase("edges");
  for(const auto& fit:opad::mesh_circles(meshedProto)) {
    TColgp_Array1OfPnt points(1,fit.segments+1);
    BRep_Builder builder; TopoDS_Compound rim; builder.MakeCompound(rim);
    for(int i=0;i<fit.segments;++i) {
      points(i+1)=fit.rim[i];
      builder.Add(rim,BRepBuilderAPI_MakeEdge(fit.rim[i],fit.rim[(i+1)%fit.segments]).Edge());
    }
    points(fit.segments+1)=fit.rim.front();
    Handle(Select3D_SensitiveCurve) sensitive=new Select3D_SensitiveCurve(nullptr,points); sensitive->BVH();
    p->circles.emplace(fit.index,Circle{rim,fit.circle.Location(),sensitive,fit.index,fit.circle.Radius(),fit.segments,fit.edges});
  }
  if (mesh) phase("rims");
  if (big) {
    // Each edge's sensitive (the Edge filter wraps them with owners; a drawing layer's in groups) and the whole body's:
    // its triangles (the navigation set) and its free edges' segments in one set (the Body filter).
    TopTools_IndexedDataMapOfShapeListOfShape faces;
    TopExp::MapShapesAndAncestors(meshedProto, TopAbs_EDGE, TopAbs_FACE, faces);
    if (drawing) {
      p->buildEdgeGroups(edges, box);
      TopTools_IndexedMapOfShape vertices;
      TopExp::MapShapes(meshedProto, TopAbs_VERTEX, vertices);
      p->buildVertexGroups(vertices, box);
    } else p->edgeSensitives.resize(size_t(edges.Extent()));
    std::vector<gp_Pnt> loose;
    for (const auto& [index, points] : p->curves) {
      if (points->size() < 2) continue;
      if (!drawing) {
        TColgp_Array1OfPnt array(1, int(points->size()));
        for (int j = 1; j <= array.Length(); ++j) array(j) = (*points)[size_t(j - 1)];
        Handle(Select3D_SensitiveCurve) sensitive = new Select3D_SensitiveCurve(nullptr, array);
        sensitive->BVH();
        sensitive->BoundingBox();  // computed once and kept: the selector asks for it on the UI thread otherwise
        p->edgeSensitives[size_t(index)] = sensitive;
      }
      const TopoDS_Shape& edge = edges(index + 1);
      if (!faces.Contains(edge) || faces.FindFromKey(edge).IsEmpty())
        for (size_t j = 1; j < points->size(); ++j) { loose.push_back((*points)[j - 1]); loose.push_back((*points)[j]); }
    }
    if (!p->navigation.IsNull()) p->whole.push_back(p->navigation);
    if (!loose.empty()) {
      Handle(SegmentSet) set = new SegmentSet(std::move(loose));
      set->BVH();
      p->whole.push_back(set);
    }
  } else if (!p->navigation.IsNull()) {
    // Any other meshed body picks as a whole (the Body filter, which every display activates) through the same set: OCCT
    // builds a triangulation sensitive and its BVH per face on the UI thread, 50-90 ms for a heavy Engine part (UI-40).
    // A face without a mesh or a vertex of its own keeps the stock path.
    bool meshed = !TopExp_Explorer(meshedProto, TopAbs_VERTEX, TopAbs_EDGE).More();
    for (TopExp_Explorer f(meshedProto, TopAbs_FACE); f.More() && meshed; f.Next()) {
      TopLoc_Location at;
      meshed = !BRep_Tool::Triangulation(TopoDS::Face(f.Current()), at).IsNull();
    }
    if (meshed) {
      TopTools_IndexedDataMapOfShapeListOfShape faces;
      TopExp::MapShapesAndAncestors(meshedProto, TopAbs_EDGE, TopAbs_FACE, faces);
      const double span = box.IsVoid() ? 1.0 : std::sqrt(box.SquareExtent());
      std::vector<gp_Pnt> loose;
      for (int i = 1; i <= edges.Extent(); ++i) {
        const TopoDS_Edge& edge = TopoDS::Edge(edges(i));
        if (BRep_Tool::Degenerated(edge) || (faces.Contains(edge) && !faces.FindFromKey(edge).IsEmpty())) continue;
        const auto samples = curveSamples(edge, std::max(1e-6, span * 1e-5));
        for (size_t j = 1; j < samples.size(); ++j) { loose.push_back(samples[j - 1]); loose.push_back(samples[j]); }
      }
      p->whole.push_back(p->navigation);
      if (!loose.empty()) {
        Handle(SegmentSet) set = new SegmentSet(std::move(loose));
        set->BVH();
        p->whole.push_back(set);
      }
    }
  }
  p->closed = false;
  for (TopExp_Explorer e(meshedProto, TopAbs_SHELL); e.More(); e.Next()) {
    p->closed = true;
    if (!BRep_Tool::IsClosed(e.Current())) { p->closed = false; break; }
  }
  if (meshedProto.ShapeType() > TopAbs_SHELL) p->closed = false;  // a bare face or lower
  if(!p->triangles.IsNull()) {  // the wireframe's edges of no face, sampled as the picking's are
    TopTools_IndexedDataMapOfShapeListOfShape faces;
    TopExp::MapShapesAndAncestors(meshedProto, TopAbs_EDGE, TopAbs_FACE, faces);
    const double span = box.IsVoid() ? 1.0 : std::sqrt(box.SquareExtent());
    std::vector<gp_Pnt> free;
    for (int i = 1; i <= edges.Extent(); ++i) {
      const TopoDS_Edge& edge = TopoDS::Edge(edges(i));
      if (BRep_Tool::Degenerated(edge) || (faces.Contains(edge) && !faces.FindFromKey(edge).IsEmpty())) continue;
      const auto found = p->curves.find(i - 1);
      const auto samples = found != p->curves.end() ? *found->second : curveSamples(edge, std::max(1e-6, span * 1e-5));
      for (size_t j = 1; j < samples.size(); ++j) { free.push_back(samples[j - 1]); free.push_back(samples[j]); }
    }
    if (!free.empty()) {
      p->freeEdges = new Graphic3d_ArrayOfSegments(int(free.size()));
      for (const gp_Pnt& point : free) p->freeEdges->AddVertex(point);
    }
  }
  if(p->triangles.IsNull() && !p->drawingSegments.empty()) {
    p->boundaries=new Graphic3d_ArrayOfSegments(int(p->drawingSegments.size()));
    for(const auto& point:p->drawingSegments) p->boundaries->AddVertex(point);
    p->buildSegmentRuns();
  }
  std::vector<gp_Pnt> loose;
  for(TopExp_Explorer vertex(meshedProto,TopAbs_VERTEX,TopAbs_EDGE);vertex.More();vertex.Next())
    loose.push_back(BRep_Tool::Pnt(TopoDS::Vertex(vertex.Current())));
  if(!loose.empty()) {
    p->loosePoints=new Graphic3d_ArrayOfPoints(int(loose.size()));
    for(const auto& point:loose) p->loosePoints->AddVertex(point);
  }
  phase("rest");
  if (log && p->triangleCount() > 200000) log("body prs: " + std::to_string(p->triangleCount()) + " triangles: " + phases);
  return p;
}

namespace {
// Aspects of presentations computed again since are held there alone: forgotten.
void forgetDropped(std::vector<std::pair<Handle(Graphic3d_AspectFillArea3d), Quantity_Color>>& painted) {
  painted.erase(std::remove_if(painted.begin(), painted.end(), [](const auto& p) { return p.first->GetRefCount() <= 1; }), painted.end());
}
}  // namespace

Handle(Graphic3d_AspectFillArea3d) BodyShape::paintedAspect(const Quantity_Color& color) {
  forgetDropped(m_painted);
  Handle(Graphic3d_AspectFillArea3d) aspect = new Graphic3d_AspectFillArea3d(*myDrawer->ShadingAspect()->Aspect());
  if (!m_uniform) Handle(Prs3d_ShadingAspect)(new Prs3d_ShadingAspect(aspect))->SetColor(color);
  m_painted.push_back({aspect, color});
  return aspect;
}

void BodyShape::syncPainted(bool uniform) {
  m_uniform = uniform;
  forgetDropped(m_painted);
  const Handle(Graphic3d_AspectFillArea3d)& base = myDrawer->ShadingAspect()->Aspect();
  for (auto& [aspect, color] : m_painted) {
    *aspect = *base;
    if (!uniform) Handle(Prs3d_ShadingAspect)(new Prs3d_ShadingAspect(aspect))->SetColor(color);
  }
}

const Handle(Prs3d_LineAspect)& BodyShape::dashedAspect() {
  if (m_dashed.IsNull()) {
    const Handle(Prs3d_LineAspect)& wire = myDrawer->WireAspect();
    m_dashed = new Prs3d_LineAspect(wire->Aspect()->Color(), Aspect_TOL_DASH, wire->Aspect()->Width());
  }
  return m_dashed;
}

void BodyShape::Compute(const Handle(PrsMgr_PresentationManager)& mgr, const Handle(Prs3d_Presentation)& prs, const Standard_Integer mode) {
  // The zoom refinement's arrays when there are some; everything else below only reads `shown`.
  const auto& shown = m_display && !m_display->triangles.IsNull() ? m_display : m_prs;
  if (m_prs && m_prs->isCloud()) {  // a point cloud: its points in every display mode (the refinement's visible part when zoomed in)
    const auto& drawn = m_display && m_display->isCloud() ? m_display : m_prs;
    if (drawn->cloudPoints.IsNull()) return;
    Handle(Graphic3d_Group) g = prs->NewGroup();
    g->SetGroupPrimitivesAspect(myDrawer->PointAspect()->Aspect());
    g->AddPrimitiveArray(drawn->cloudPoints, Standard_False);
    if (!m_prs->box.IsVoid()) {
      double x0, y0, z0, x1, y1, z1;
      m_prs->box.Get(x0, y0, z0, x1, y1, z1);
      g->SetMinMaxValues(x0, y0, z0, x1, y1, z1);
    }
    return;
  }
  if(m_prs && m_prs->triangles.IsNull() && (!m_prs->boundaries.IsNull() || !m_prs->loosePoints.IsNull())) {
    if(!m_prs->dashedLines.IsNull()) {  // two line types (a sketch's construction curves)
      if(!m_prs->solidLines.IsNull()) {auto g=prs->NewGroup();g->SetGroupPrimitivesAspect(myDrawer->WireAspect()->Aspect());g->AddPrimitiveArray(m_prs->solidLines);}
      auto g=prs->NewGroup();g->SetGroupPrimitivesAspect(dashedAspect()->Aspect());g->AddPrimitiveArray(m_prs->dashedLines);
    } else if(!m_prs->boundaries.IsNull()) {auto g=prs->NewGroup();g->SetGroupPrimitivesAspect(myDrawer->WireAspect()->Aspect());g->AddPrimitiveArray(m_prs->boundaries);}
    if(!m_prs->loosePoints.IsNull()) {auto g=prs->NewGroup();g->SetGroupPrimitivesAspect(myDrawer->PointAspect()->Aspect());g->AddPrimitiveArray(m_prs->loosePoints);}
    return;
  }
  if (mode == AIS_Shaded && !shown && m_faceColors && !m_faceColors->empty()) {
    // OCCT's shaded path, once per colour: the faces in the body's colour, then each face colour with the same look.
    TopTools_IndexedMapOfShape faces;
    TopExp::MapShapes(myshape, TopAbs_FACE, faces);
    std::map<int, TopoDS_Compound> groups;
    BRep_Builder builder;
    for (int i = 1; i <= faces.Extent(); ++i) {
      auto& group = groups[m_faceColors->at(i - 1)];
      if (group.IsNull()) builder.MakeCompound(group);
      builder.Add(group, faces(i));
    }
    for (const auto& [colour, group] : groups) {
      Handle(Prs3d_Drawer) look = myDrawer;
      if (colour >= 0) {
        look = new Prs3d_Drawer();
        look->SetLink(myDrawer);
        const auto& c = m_faceColors->colors[size_t(colour)];
        look->SetShadingAspect(new Prs3d_ShadingAspect(paintedAspect(Quantity_Color(c[0], c[1], c[2], Quantity_TOC_sRGB))));
      }
      StdPrs_ShadedShape::Add(prs, group, look);
    }
    return;
  }
  if (mode == AIS_WireFrame && shown && !shown->triangles.IsNull()) {  // the worker's edges (UI-48): StdPrs_WFShape took 0.2 s a body
    for (const auto& lines : {shown->boundaries, m_prs ? m_prs->freeEdges : Handle(Graphic3d_ArrayOfSegments)()})
      if (!lines.IsNull()) { auto g = prs->NewGroup(); g->SetGroupPrimitivesAspect(myDrawer->WireAspect()->Aspect()); g->AddPrimitiveArray(lines); }
    if (m_prs && !m_prs->loosePoints.IsNull()) { auto g = prs->NewGroup(); g->SetGroupPrimitivesAspect(myDrawer->PointAspect()->Aspect()); g->AddPrimitiveArray(m_prs->loosePoints); }
    return;
  }
  if (mode != AIS_Shaded || !shown || shown->triangles.IsNull()) {
    if (mode == AIS_WireFrame) ++stockWireframeCount();
    AIS_Shape::Compute(mgr, prs, mode);  // HLR, or nothing precomputed: the stock path
    return;
  }
  // Min/max are supplied from the worker's box; evaluating them here walks every vertex on the UI thread.
  const bool haveBox = !shown->box.IsVoid();
  double x0 = 0, y0 = 0, z0 = 0, x1 = 0, y1 = 0, z1 = 0;
  if (haveBox) shown->box.Get(x0, y0, z0, x1, y1, z1);
  Handle(Graphic3d_AspectFillArea3d) hidden;  // Hidden line (UI-48): every face in the background, painted ones too
  if (m_hiddenLine) {  // a copy: the looks recolour the body's own aspect in place, which must not show here
    Handle(Graphic3d_AspectFillArea3d) face = hidden = new Graphic3d_AspectFillArea3d(*myDrawer->ShadingAspect()->Aspect());
    Graphic3d_MaterialAspect material = face->FrontMaterial();
    material.SetColor(m_hiddenFace);
    material.SetTransparency(0);
    face->SetFrontMaterial(material);
    face->SetBackMaterial(material);
    face->SetInteriorColor(m_hiddenFace);
    face->SetAlphaMode(Graphic3d_AlphaMode_Opaque);
    face->SetShadingModel(Graphic3d_TypeOfShadingModel_Unlit);
    face->SetDrawSilhouette(Standard_True);
    face->SetEdgeColor(m_hiddenEdge);
    face->SetEdgeWidth(myDrawer->FaceBoundaryAspect()->Aspect()->Width());
    // Further back than shaded: every edge is drawn over these faces, also in a later layer (hidden edges visible), where
    // the usual offset left a rim seen at a slant z-fighting with them.
    Standard_Integer offsetMode = Aspect_POM_Fill;
    Standard_ShortReal factor = 1, units = 1;
    face->PolygonOffsets(offsetMode, factor, units);
    face->SetPolygonOffsets(Aspect_POM_Fill, factor + 2.0f, units + 8.0f);
  }
  // Ray intersections do not use raster depth offsets. Separate only the render
  // skin along its normals; the analytic shape, selection and exports stay exact.
  auto biased=[this](const Handle(Graphic3d_ArrayOfTriangles)& src) {
    if (m_rayBias==0) return src;
    auto& copy=m_rayTriangles[src.get()];
    if (copy.IsNull()) {
      copy=new Graphic3d_ArrayOfTriangles(src->VertexNumber(),src->EdgeNumber(),true);
      for(int i=1;i<=src->VertexNumber();++i) {
        const gp_Dir n=src->VertexNormal(i);
        copy->AddVertex(src->Vertice(i).Translated(gp_Vec(n)*m_rayBias),n);
      }
      for(int i=1;i<=src->EdgeNumber();++i) copy->AddEdge(src->Edge(i));
    }
    return copy;
  };
  auto fill=[&](const Handle(Graphic3d_ArrayOfTriangles)& triangles, const Handle(Graphic3d_AspectFillArea3d)& aspect) {
    Handle(Graphic3d_Group) g = prs->NewGroup();
    g->SetClosed(shown->closed);
    g->SetGroupPrimitivesAspect(aspect);
    g->AddPrimitiveArray(biased(triangles), !haveBox);
    if (haveBox) g->SetMinMaxValues(x0, y0, z0, x1, y1, z1);
  };
  if (!hidden.IsNull()) fill(shown->triangles, hidden);
  else if (shown->painted.empty()) fill(shown->triangles, myDrawer->ShadingAspect()->Aspect());
  else {
    // The body's colour where the file gave a face none of its own, each face colour in its own group with the same look.
    if (!shown->own.IsNull()) fill(shown->own, myDrawer->ShadingAspect()->Aspect());
    for (const auto& part : shown->painted) fill(part.triangles, paintedAspect(part.color));
  }
  if (myDrawer->FaceBoundaryDraw() && !shown->boundaries.IsNull()) {
    Handle(Graphic3d_Group) e = prs->NewGroup();
    e->SetGroupPrimitivesAspect(myDrawer->FaceBoundaryAspect()->Aspect());
    e->AddPrimitiveArray(shown->boundaries, !haveBox);
    if (haveBox) e->SetMinMaxValues(x0, y0, z0, x1, y1, z1);
  }
  if (m_prs && !m_prs->freeEdges.IsNull()) {  // the base arrays' (a zoom refinement only meshes faces finer)
    Handle(Graphic3d_Group) l = prs->NewGroup();
    l->SetGroupPrimitivesAspect(myDrawer->WireAspect()->Aspect());
    l->AddPrimitiveArray(m_prs->freeEdges, !haveBox);
    if (haveBox) l->SetMinMaxValues(x0, y0, z0, x1, y1, z1);
  }
}

namespace {
// Whole-body selection uses a lightweight overlay of the prepared arrays, so
// the original material remains visible beneath its tint and white glow.
// A curve body (sketch wire, drawing layer) hovered as a whole: its lines as wide as a hovered edge's, in white over the
// rim on a light background (HoverLines); the stock hover alone kept the body's thin lines.
class BodySelectionOwner : public StdSelect_BRepOwner {
 public:
  BodySelectionOwner(const TopoDS_Shape& shape,const Handle(SelectMgr_SelectableObject)& body,int priority)
      : StdSelect_BRepOwner(shape,body,priority,false) {}
  void HilightWithColor(const Handle(PrsMgr_PresentationManager)& pm,const Handle(Prs3d_Drawer)& style,Standard_Integer mode) override {
    if(!pm->IsImmediateModeOn()) return;
    const auto body=Handle(BodyShape)::DownCast(Selectable());
    if(body.IsNull() || !body->curveOnly()) return StdSelect_BRepOwner::HilightWithColor(pm,style,mode);
    const HoverLines& look=HoverLines::current();
    if(m_core.IsNull()) m_core=new HoverLinesPrs(body->prs()->boundaries,look.coreWidth);
    if(!look.rim.IsNull()) {
      const float width=float(look.rim->WireAspect()->Aspect()->Width());
      if(m_rim.IsNull() || m_rimWidth!=width) m_rim=new HoverLinesPrs(body->prs()->boundaries,m_rimWidth=width);
      hoverAlike(pm,m_rim,look.rim,style,body,body->Transformation());
    }
    StdSelect_BRepOwner::HilightWithColor(pm,style,mode);
    hoverAlike(pm,m_core,style,style,body,body->Transformation());
  }
  void Unhilight(const Handle(PrsMgr_PresentationManager)& pm,const Standard_Integer mode) override {
    StdSelect_BRepOwner::Unhilight(pm,mode);
    for(const auto& prs:{m_rim,m_core}) if(!prs.IsNull()) pm->Unhighlight(prs);
  }
 private:
  Handle(PrsMgr_PresentableObject) m_rim,m_core;
  float m_rimWidth=0;
};
// Facets remain compact triangulations in the document. Construct an analytic
// triangle/segment/vertex only when that primitive is actually picked.
class MeshOwner : public SubShapeOwner {
 public:
  MeshOwner(const TopoDS_Shape& mesh, const Handle(SelectMgr_SelectableObject)& body, opad::Ref::Kind kind, int index)
      : SubShapeOwner({},body,kind==opad::Ref::Kind::Vertex?9:kind==opad::Ref::Kind::Edge?7:5,index), m_mesh(mesh), m_kind(kind) {
    SetHilightMode(kind==opad::Ref::Kind::Face?AIS_Shaded:AIS_WireFrame);
  }
  opad::Ref::Kind kind() const override { return m_kind; }
  void prepare() override { if(myShape.IsNull()) myShape=opad::subshape(m_mesh,m_kind,index()); }
  void HilightWithColor(const Handle(PrsMgr_PresentationManager)& pm,const Handle(Prs3d_Drawer)& style,Standard_Integer mode) override {
    if(pm->IsImmediateModeOn()) prepare();
    SubShapeOwner::HilightWithColor(pm,style,mode);
  }
 private:
  TopoDS_Shape m_mesh;
  opad::Ref::Kind m_kind;
};
template<class Sensitive> using MeshSensitive=Sensitive;
}

void BodyShape::ComputeSelection(const Handle(SelectMgr_Selection)& selection, const Standard_Integer mode) {
  computeSubShapes(selection, mode);
  if (m_prs && m_prs->isCloud()) return;  // no faces stand in front of a cloud's points
  if (!m_prs || m_prs->navigation.IsNull() || (mode != AIS_Shape::SelectionMode(TopAbs_EDGE) && mode != AIS_Shape::SelectionMode(TopAbs_VERTEX))) return;
  // One pixel: the faces block only what lies behind them; an edge on a face keeps its own depth tolerance, so it wins.
  Handle(OccluderSensitive) faces = new OccluderSensitive(new OccluderOwner(this), m_prs->navigation);
  faces->SetSensitivityFactor(1);
  selection->Add(faces);
}

void BodyShape::computeSubShapes(const Handle(SelectMgr_Selection)& selection, const Standard_Integer mode) {
  if (m_prs && m_prs->isCloud()) {  // points: the body and its points (as vertices) through the worker's set, nothing else
    if (mode == AIS_Shape::SelectionMode(TopAbs_VERTEX) && !m_prs->meshGroups[2].IsNull()) selection->Add(new GroupSensitive(this, TopAbs_VERTEX, m_prs->meshGroups[2]));
    else if (mode == 0 && !m_prs->whole.empty()) {
      Handle(SelectMgr_EntityOwner) owner = new BodySelectionOwner(myshape, this, 5);
      for (const auto& sensitive : m_prs->whole) selection->Add(new SharedSensitive(owner, sensitive));
    }
    return;
  }
  if(mode!=0 && opad::is_mesh_shape(myshape)) {
    const auto type=AIS_Shape::SelectionType(mode);
    const auto kind=type==TopAbs_FACE?opad::Ref::Kind::Face:type==TopAbs_EDGE?opad::Ref::Kind::Edge:opad::Ref::Kind::Vertex;
    if(m_prs && m_prs->meshPicked()) {  // the worker's set, owners made as picked (BodyPrs::meshGroups)
      selection->Add(new GroupSensitive(this,type,m_prs->meshGroups[type==TopAbs_FACE?0:type==TopAbs_EDGE?1:2]));
      if(type==TopAbs_VERTEX) for(const auto& [id,circle]:m_prs->circles) {
        // A rim's centre, and its vertices under the circle's owner too (the viewport admits circle owners only with Ctrl).
        Handle(CircleOwner) owner=new CircleOwner(circle,this,id);
        for(TopExp_Explorer vertex(circle.edge,TopAbs_VERTEX);vertex.More();vertex.Next())
          selection->Add(new Select3D_SensitivePoint(owner,BRep_Tool::Pnt(TopoDS::Vertex(vertex.Current()))));
        selection->Add(new SharedSensitive(owner,circle.sensitive));
      }
      return;
    }
    std::map<std::tuple<double,double,double>,Handle(CircleOwner)> rimVertices;
    std::map<int,Handle(CircleOwner)> circleOwners;
    if(type==TopAbs_VERTEX && m_prs) for(const auto& [id,circle]:m_prs->circles) {
      auto owner=Handle(CircleOwner)(new CircleOwner(circle,this,id));circleOwners[id]=owner;
      for(TopExp_Explorer vertex(circle.edge,TopAbs_VERTEX);vertex.More();vertex.Next()) {
        const auto p=BRep_Tool::Pnt(TopoDS::Vertex(vertex.Current()));
        rimVertices.emplace(std::make_tuple(p.X(),p.Y(),p.Z()),owner);
      }
    }
    int index=0;
    for(TopExp_Explorer faces(myshape,TopAbs_FACE);faces.More();faces.Next()) {
      TopLoc_Location location;
      const auto mesh=BRep_Tool::Triangulation(TopoDS::Face(faces.Current()),location);
      if(mesh.IsNull()) continue;
      auto point=[&](int i) { return mesh->Node(i).Transformed(location.Transformation()); };
      auto owner=[&] { return Handle(MeshOwner)(new MeshOwner(myshape,this,kind,index++)); };
      if(type==TopAbs_VERTEX) {
        for(int i=1;i<=mesh->NbNodes();++i) {
          const auto p=point(i);auto circle=rimVertices.find(std::make_tuple(p.X(),p.Y(),p.Z()));
          // Keep both targets: the viewport admits circle owners only with Ctrl.
          if(circle!=rimVertices.end()) selection->Add(new Select3D_SensitivePoint(circle->second,p));
          selection->Add(new MeshSensitive<Select3D_SensitivePoint>(owner(),p));
        }
      } else for(int i=1;i<=mesh->NbTriangles();++i) {
        int a,b,c; mesh->Triangle(i).Get(a,b,c);
        if(type==TopAbs_FACE) selection->Add(new MeshSensitive<Select3D_SensitiveTriangle>(owner(),point(a),point(b),point(c)));
        else {
          selection->Add(new MeshSensitive<Select3D_SensitiveSegment>(owner(),point(a),point(b)));
          selection->Add(new MeshSensitive<Select3D_SensitiveSegment>(owner(),point(b),point(c)));
          selection->Add(new MeshSensitive<Select3D_SensitiveSegment>(owner(),point(c),point(a)));
        }
      }
    }
    if(type==TopAbs_VERTEX && m_prs) for(const auto& [index,circle]:m_prs->circles)
      selection->Add(new SharedSensitive(circleOwners.at(index),circle.sensitive));
    return;
  }
  if(mode==AIS_Shape::SelectionMode(TopAbs_EDGE) && groupedEdges()) {  // a big drawing layer: one sensitive per group (UI-42)
    for(const auto& group:m_prs->edgeGroups) selection->Add(new GroupSensitive(this,TopAbs_EDGE,group));
    return;
  }
  if(mode==AIS_Shape::SelectionMode(TopAbs_VERTEX) && groupedVertices()) {  // its vertices too, and the circles' centres
    for(const auto& group:m_prs->vertexGroups) selection->Add(new GroupSensitive(this,TopAbs_VERTEX,group));
    for(const auto& [index,circle]:m_prs->circles) {
      Handle(CircleOwner) owner=new CircleOwner(circle,this,circle.canonical<0?index:circle.canonical);
      selection->Add(new SharedSensitive(owner,circle.sensitive));
    }
    return;
  }
  if(m_prs && !m_prs->curves.empty() && mode==AIS_Shape::SelectionMode(TopAbs_EDGE)) {
    TopTools_IndexedMapOfShape edges;TopExp::MapShapes(myshape,TopAbs_EDGE,edges);
    for(const auto& [index,points]:m_prs->curves) {
      if(points->size()<2) continue;
      Handle(SubShapeOwner) owner=new SubShapeOwner(edges(index+1),this,7,index);owner->curve=points;
      if(size_t(index)<m_prs->edgeSensitives.size() && !m_prs->edgeSensitives[size_t(index)].IsNull()) {
        selection->Add(new SharedSensitive(owner,m_prs->edgeSensitives[size_t(index)]));  // built on the worker
        continue;
      }
      TColgp_Array1OfPnt array(1,int(points->size()));for(int i=1;i<=array.Length();++i) array(i)=(*points)[i-1];
      selection->Add(new Select3D_SensitiveCurve(owner,array));
    }
    return;
  }
  if (mode == 0 && m_prs && !m_prs->whole.empty()) {  // a meshed body: its picking was built on the worker
    Handle(SelectMgr_EntityOwner) owner=new BodySelectionOwner(myshape,this,5);
    for (const auto& sensitive : m_prs->whole) selection->Add(new SharedSensitive(owner,sensitive));
    return;
  }
  AIS_Shape::ComputeSelection(selection, mode);
  if (mode == 0) {
    Handle(SelectMgr_EntityOwner) owner=new BodySelectionOwner(myshape,this,5);
    for(const auto& entity:selection->Entities()) entity->BaseSensitive()->Set(owner);
    return;
  }
  // The ordinal of each sub-shape is worked out here, once per body and mode: looking it up per selected
  // sub-shape (opad::subshape_index walks the whole body) made a big rubber band quadratic.
  TopTools_IndexedMapOfShape ordinals;
  TopExp::MapShapes(myshape, AIS_Shape::SelectionType(mode), ordinals);
  NCollection_DataMap<Handle(SelectMgr_EntityOwner), Handle(SelectMgr_EntityOwner)> swapped;  // a face has several entities
  for (const Handle(SelectMgr_SensitiveEntity)& e : selection->Entities()) {
    const Handle(Select3D_SensitiveEntity)& sens = e->BaseSensitive();
    Handle(StdSelect_BRepOwner) old = Handle(StdSelect_BRepOwner)::DownCast(sens->OwnerId());
    if (old.IsNull() || !old->ComesFromDecomposition()) continue;
    Handle(SelectMgr_EntityOwner) mine;
    if (!swapped.Find(old, mine)) {
      Handle(SubShapeOwner) o = new SubShapeOwner(old->Shape(), this, old->Priority(), ordinals.FindIndex(old->Shape()) - 1);
      o->SetHilightMode(old->Shape().ShapeType() == TopAbs_FACE ? AIS_Shaded : old->HilightMode());
      mine = o;
      swapped.Bind(old, mine);
    }
    sens->Set(mine);
  }
  if (mode == AIS_Shape::SelectionMode(TopAbs_VERTEX) && m_prs)
    for (const auto& [index, circle] : m_prs->circles) {
      Handle(CircleOwner) owner=new CircleOwner(circle,this,circle.canonical<0?index:circle.canonical);
      selection->Add(new SharedSensitive(owner,circle.sensitive));
      for(TopExp_Explorer vertex(circle.edge,TopAbs_VERTEX);vertex.More();vertex.Next())
        selection->Add(new Select3D_SensitivePoint(owner,BRep_Tool::Pnt(TopoDS::Vertex(vertex.Current()))));
    }
}

// The edges in groups of kEdgeGroup lying near each other (the Morton order of their centres in the body's box), so a
// group's box stays small and a pick tests few of them.
void BodyPrs::buildEdgeGroups(const TopTools_IndexedMapOfShape& edges, const Bnd_Box& bounds) {
  edgeShapes.reserve(size_t(edges.Extent()));
  for (int i = 1; i <= edges.Extent(); ++i) edgeShapes.push_back(edges(i));
  std::vector<std::pair<gp_XYZ, int>> centres;
  for (const auto& [index, points] : curves)
    if (points->size() >= 2) centres.emplace_back((points->front().XYZ() + (*points)[points->size() / 2].XYZ()) / 2, index);
  const auto order = mortonOrder(centres, bounds);
  for (size_t from = 0; from < order.size(); from += kEdgeGroup) {
    std::vector<gp_Pnt> pairs;
    std::vector<int> edgeOf;
    std::vector<EdgeGroupSet::Edge> group;
    for (size_t k = from; k < std::min(order.size(), from + kEdgeGroup); ++k) {
      const auto& points = *curves.at(order[k].second);
      EdgeGroupSet::Edge e{order[k].second, int(pairs.size() / 2), int(points.size() - 1), {}};
      for (size_t j = 1; j < points.size(); ++j) {
        pairs.push_back(points[j - 1]);
        pairs.push_back(points[j]);
        edgeOf.push_back(int(group.size()));
      }
      for (const auto& q : points) e.box.Add(SelectMgr_Vec3(q.X(), q.Y(), q.Z()));
      group.push_back(e);
    }
    Handle(EdgeGroupSet) set = new EdgeGroupSet(std::move(pairs), std::move(edgeOf), std::move(group));
    set->BVH();
    edgeGroups.push_back(set);
  }
}

// The same for the vertices: kEdgeGroup points a group, by the Morton order of the points.
void BodyPrs::buildVertexGroups(const TopTools_IndexedMapOfShape& vertices, const Bnd_Box& bounds) {
  vertexShapes.reserve(size_t(vertices.Extent()));
  std::vector<std::pair<gp_XYZ, int>> points;
  points.reserve(size_t(vertices.Extent()));
  for (int i = 1; i <= vertices.Extent(); ++i) {
    vertexShapes.push_back(vertices(i));
    points.emplace_back(BRep_Tool::Pnt(TopoDS::Vertex(vertices(i))).XYZ(), i - 1);
  }
  const auto order = mortonOrder(points, bounds);
  for (size_t from = 0; from < order.size(); from += kEdgeGroup) {
    std::vector<gp_Pnt> group;
    std::vector<int> ordinals;
    for (size_t k = from; k < std::min(order.size(), from + kEdgeGroup); ++k) {
      group.emplace_back(points[size_t(order[k].second)].first);
      ordinals.push_back(order[k].second);
    }
    Handle(VertexGroupSet) set = new VertexGroupSet(std::move(group), std::move(ordinals));
    set->BVH();
    vertexGroups.push_back(set);
  }
}

namespace {
// A mesh body's triangles for its Face, Edge and Vertex filters (BodyPrs::meshGroups), built on the mesh worker. The
// elements are its triangles, read from the triangulations as stored (only their BVH order is kept here). A point pick
// gathers what is in reach and takes, for a face, the nearest triangle; for an edge or a vertex, of the nearest triangle's
// sides or corners the one nearest the ray (a scan's sides lie a pixel apart: the nearest in depth alone was often one
// beside the pointer, and a scan's second layer just behind the surface is hidden). Ordinals as opad::subshape counts them:
// triangles across the faces in the explorer's order, triangle t's sides 3t..3t+2 (a-b, b-c, c-a), the nodes face by face.
class MeshPickSet : public Select3D_SensitiveSet {
  DEFINE_STANDARD_RTTI_INLINE(MeshPickSet, Select3D_SensitiveSet)
 public:
  struct Part {
    Handle(Poly_Triangulation) mesh;
    gp_Trsf trsf;
    bool moved = false;
    int firstTriangle = 0, firstNode = 0;
  };
  MeshPickSet(std::vector<Part> parts, int triangles) : Select3D_SensitiveSet(nullptr), m_parts(std::move(parts)), m_order(size_t(triangles)) {
    for (int i = 0; i < triangles; ++i) m_order[size_t(i)] = i;
    gp_XYZ sum(0, 0, 0);
    size_t n = 0;
    for (const Part& part : m_parts)
      for (int i = 1; i <= part.mesh->NbNodes(); ++i, ++n) {
        const gp_Pnt p = node(part, i);
        m_box.Add(SelectMgr_Vec3(p.X(), p.Y(), p.Z()));
        sum += p.XYZ();
      }
    if (n) m_center = gp_Pnt(sum / double(n));
  }
  Standard_Integer Size() const override { return int(m_order.size()); }
  Select3D_BndBox3d Box(const Standard_Integer i) const override {
    gp_Pnt p[3];
    int nodes[3];
    corners(m_order[size_t(i)], p, nodes);
    return Select3D_BndBox3d(SelectMgr_Vec3(std::min({p[0].X(), p[1].X(), p[2].X()}), std::min({p[0].Y(), p[1].Y(), p[2].Y()}), std::min({p[0].Z(), p[1].Z(), p[2].Z()})),
                             SelectMgr_Vec3(std::max({p[0].X(), p[1].X(), p[2].X()}), std::max({p[0].Y(), p[1].Y(), p[2].Y()}), std::max({p[0].Z(), p[1].Z(), p[2].Z()})));
  }
  Standard_Real Center(const Standard_Integer i, const Standard_Integer axis) const override {
    gp_Pnt p[3];
    int nodes[3];
    corners(m_order[size_t(i)], p, nodes);
    return (p[0].Coord(axis + 1) + p[1].Coord(axis + 1) + p[2].Coord(axis + 1)) / 3;
  }
  void Swap(const Standard_Integer i, const Standard_Integer j) override { std::swap(m_order[size_t(i)], m_order[size_t(j)]); }
  Select3D_BndBox3d BoundingBox() override { return m_box; }
  gp_Pnt CenterOfGeometry() const override { return m_center; }
  Standard_Integer NbSubElements() const override { return Size(); }

  // A point pick (UI thread): the ordinal of the face, edge or vertex taken, -1 for none; `result` its depth and point.
  int pick(TopAbs_ShapeEnum type, SelectBasics_SelectingVolumeManager& volume, SelectBasics_PickResult& result) {
    if (volume.GetActiveSelectionType() != SelectMgr_SelectionType_Point) return -1;
    m_type = type;
    m_hits.clear();
    m_surface = RealLast();
    m_front = -1;
    m_eye = volume.GetNearPickedPnt();
    m_away = volume.GetFarPickedPnt();
    SelectBasics_PickResult unused;
    Select3D_SensitiveSet::Matches(volume, unused);
    if (m_hits.empty()) return -1;
    const Hit* best = nullptr;
    if (type == TopAbs_FACE) {
      for (const Hit& h : m_hits)
        if (!best || h.depth < best->depth) best = &h;
    } else if (m_front >= 0) {
      // The sides or corners of the nearest triangle in reach, nearest the ray: they bound the surface the pointer is on,
      // so they are in sight (a side a scan's second layer holds just behind it is not, and the view drops it as hidden).
      for (const Hit& h : m_hits)
        if (h.triangle == m_front && (!best || h.ray < best->ray)) best = &h;
      if (!best) return -1;  // the pointer inside a big triangle, away from its sides
    } else {
      for (const Hit& h : m_hits)  // beside a silhouette: the nearest
        if (!best || h.depth < best->depth) best = &h;
    }
    result = SelectBasics_PickResult(best->depth, volume.DistToGeometryCenter(m_center), best->point);
    return best->ordinal;
  }

  // A box or polygon (UI thread): the ordinals it takes (crossing: any part; window: all of it), at most kTakeLimit.
  void take(TopAbs_ShapeEnum type, SelectBasics_SelectingVolumeManager& volume, std::vector<int>& out) const {
    if (Size() == 0) return;
    const bool crossing = volume.IsOverlapAllowed();
    const auto& tree = const_cast<MeshPickSet*>(this)->myContent.GetBVH();  // built by the mesh worker: only read here
    SelectBasics_PickResult unused;
    std::vector<int> pending{0};
    while (!pending.empty() && out.size() < kTakeLimit) {
      const int at = pending.back();
      pending.pop_back();
      bool inside = false;
      if (!volume.OverlapsBox(tree->MinPoint(at), tree->MaxPoint(at), &inside)) continue;
      const auto& data = tree->NodeInfoBuffer()[size_t(at)];
      if (data.x() == 0) {
        pending.push_back(data.y());
        pending.push_back(data.z());
        continue;
      }
      for (int element = data.y(); element <= data.z() && out.size() < kTakeLimit; ++element) {
        const int t = m_order[size_t(element)];
        gp_Pnt p[3];
        int nodes[3];
        corners(t, p, nodes);
        if (type == TopAbs_FACE) {
          const bool hit = inside || (crossing ? volume.OverlapsTriangle(p[0], p[1], p[2], Select3D_TOS_INTERIOR, unused)
                                               : volume.OverlapsPoint(p[0]) && volume.OverlapsPoint(p[1]) && volume.OverlapsPoint(p[2]));
          if (hit) out.push_back(t);
        } else if (type == TopAbs_EDGE) {
          for (int k = 0; k < 3; ++k) {
            const gp_Pnt &a = p[k], &b = p[(k + 1) % 3];
            if (inside || (crossing ? volume.OverlapsSegment(a, b, unused) : volume.OverlapsPoint(a) && volume.OverlapsPoint(b))) out.push_back(3 * t + k);
          }
        } else {
          for (int k = 0; k < 3; ++k)
            if (inside || volume.OverlapsPoint(p[k])) out.push_back(nodes[k]);
        }
      }
    }
    if (type == TopAbs_VERTEX) {  // a node is a corner of several triangles
      std::sort(out.begin(), out.end());
      out.erase(std::unique(out.begin(), out.end()), out.end());
    }
    if (out.size() >= kTakeLimit && BodyPrs::log) BodyPrs::log("mesh pick: a box took more than " + std::to_string(kTakeLimit) + ", the rest left out");
  }

 protected:
  Standard_Boolean overlapsElement(SelectBasics_PickResult& result, SelectBasics_SelectingVolumeManager& volume, Standard_Integer i, Standard_Boolean) override {
    const int t = m_order[size_t(i)];
    gp_Pnt p[3];
    int nodes[3];
    corners(t, p, nodes);
    SelectBasics_PickResult r;
    if (m_type == TopAbs_FACE) {
      if (!volume.OverlapsTriangle(p[0], p[1], p[2], Select3D_TOS_INTERIOR, r)) return false;
      m_hits.push_back({r.Depth(), 0, t, t, r.PickedPoint()});
      result = r;
      return true;
    }
    // The triangle the pointer is on: the nearest the ray itself meets. The volume's own test takes the pick tolerance (12
    // device pixels for a vertex), so on a fine scan a triangle up to that far off, nearer the eye, won, and none of its
    // corners was in reach: the click found nothing, more often at one display scale than another.
    if (const double along = rayHitsTriangle(m_eye, m_away, p); along >= 0 && along < m_surface) m_surface = along, m_front = t;
    bool any = false;
    for (int k = 0; k < 3; ++k) {
      SelectBasics_PickResult h;
      if (m_type == TopAbs_EDGE) {
        const gp_Pnt &a = p[k], &b = p[(k + 1) % 3];
        if (!volume.OverlapsSegment(a, b, h)) continue;
        gp_Pnt on;
        const double ray = rayDistance(m_eye, m_away, a, b, &on);
        m_hits.push_back({h.Depth(), ray, 3 * t + k, t, on});
      } else {
        if (!volume.OverlapsPoint(p[k], h)) continue;
        m_hits.push_back({h.Depth(), rayDistance(m_eye, m_away, p[k], p[k]), nodes[k], t, p[k]});
      }
      if (!any || h.Depth() < result.Depth()) result = h;
      any = true;
    }
    return any;
  }
  Standard_Boolean elementIsInside(SelectBasics_SelectingVolumeManager&, Standard_Integer, Standard_Boolean) override { return false; }  // point picks only
  Standard_Real distanceToCOG(SelectBasics_SelectingVolumeManager& volume) override { return volume.DistToGeometryCenter(m_center); }

 private:
  static constexpr size_t kTakeLimit = 250000;
  struct Hit {
    double depth, ray;
    int ordinal, triangle;
    gp_Pnt point;
  };
  static gp_Pnt node(const Part& part, int i) { return part.moved ? part.mesh->Node(i).Transformed(part.trsf) : part.mesh->Node(i); }
  // Triangle t's corners and their node ordinals.
  void corners(int t, gp_Pnt (&p)[3], int (&nodes)[3]) const {
    size_t k = 0;
    if (m_parts.size() > 1) {
      k = size_t(std::upper_bound(m_parts.begin(), m_parts.end(), t, [](int v, const Part& part) { return v < part.firstTriangle; }) - m_parts.begin()) - 1;
    }
    const Part& part = m_parts[k];
    int a, b, c;
    part.mesh->Triangle(t - part.firstTriangle + 1).Get(a, b, c);
    const int v[] = {a, b, c};
    for (int j = 0; j < 3; ++j) {
      p[j] = node(part, v[j]);
      nodes[j] = part.firstNode + v[j] - 1;
    }
  }
  std::vector<Part> m_parts;
  std::vector<int> m_order;  // the BVH's order of the triangles
  Select3D_BndBox3d m_box;
  gp_Pnt m_center;
  // The point pick under way (UI thread only).
  TopAbs_ShapeEnum m_type = TopAbs_FACE;
  std::vector<Hit> m_hits;
  double m_surface = 0;  // how far along the ray the triangle under the pointer is (rayHitsTriangle)
  int m_front = -1;      // that triangle
  gp_Pnt m_eye, m_away;
};

// One filter's view of a MeshPickSet, the group GroupSensitive asks: its tolerance is the stock one of that kind (a
// vertex 12 px, as Select3D_SensitivePoint).
class MeshModeGroup : public Select3D_SensitiveEntity, public PickGroup {
  DEFINE_STANDARD_RTTI_INLINE(MeshModeGroup, Select3D_SensitiveEntity)
 public:
  MeshModeGroup(const Handle(MeshPickSet)& set, TopAbs_ShapeEnum type) : Select3D_SensitiveEntity(nullptr), m_set(set), m_type(type) {
    SetSensitivityFactor(type == TopAbs_VERTEX ? 12 : type == TopAbs_EDGE ? 3 : 2);
  }
  Standard_Boolean Matches(SelectBasics_SelectingVolumeManager&, SelectBasics_PickResult&) override { return false; }  // through pick and take
  Standard_Integer NbSubElements() const override { return m_set->NbSubElements(); }
  Select3D_BndBox3d BoundingBox() override { return m_set->BoundingBox(); }
  gp_Pnt CenterOfGeometry() const override { return m_set->CenterOfGeometry(); }
  Standard_Boolean ToBuildBVH() const override { return false; }
  int firstOrdinal() const override { return 0; }
  int pick(SelectBasics_SelectingVolumeManager& volume, SelectBasics_PickResult& result) override { return m_set->pick(m_type, volume, result); }
  void take(SelectBasics_SelectingVolumeManager& volume, std::vector<int>& out) const override { m_set->take(m_type, volume, out); }

 private:
  Handle(MeshPickSet) m_set;
  TopAbs_ShapeEnum m_type;
};
}  // namespace

void (*BodyPrs::log)(const std::string&) = nullptr;

void BodyPrs::buildMeshPick(const TopoDS_Shape& mesh) {
  std::vector<MeshPickSet::Part> parts;
  int triangles = 0, nodes = 0;
  for (TopExp_Explorer f(mesh, TopAbs_FACE); f.More(); f.Next()) {  // as opad::subshape walks a mesh
    TopLoc_Location loc;
    const Handle(Poly_Triangulation) t = BRep_Tool::Triangulation(TopoDS::Face(f.Current()), loc);
    if (t.IsNull()) continue;
    parts.push_back({t, loc.Transformation(), !loc.IsIdentity(), triangles, nodes});
    triangles += t->NbTriangles();
    nodes += t->NbNodes();
  }
  if (triangles == 0) return;
  Handle(MeshPickSet) set = new MeshPickSet(std::move(parts), triangles);
  set->BVH();
  meshGroups[0] = new MeshModeGroup(set, TopAbs_FACE);
  meshGroups[1] = new MeshModeGroup(set, TopAbs_EDGE);
  meshGroups[2] = new MeshModeGroup(set, TopAbs_VERTEX);
  meshCounts[0] = triangles;
  meshCounts[1] = 3 * triangles;
  meshCounts[2] = nodes;
}

GroupSensitive::GroupSensitive(BodyShape* body, TopAbs_ShapeEnum type, const Handle(Select3D_SensitiveEntity)& group)
    : Select3D_SensitiveEntity(body->groupOwner(type, dynamic_cast<PickGroup&>(*group).firstOrdinal())), m_body(body), m_type(type), m_group(group) {
  SetSensitivityFactor(group->SensitivityFactor());
}

Standard_Boolean GroupSensitive::Matches(SelectBasics_SelectingVolumeManager& mgr, SelectBasics_PickResult& result) {
  m_hits.clear();
  auto& group = dynamic_cast<PickGroup&>(*m_group);
  if (mgr.GetActiveSelectionType() == SelectMgr_SelectionType_Point) {
    const int index = group.pick(mgr, result);
    if (index < 0) return false;
    Set(owner(index));  // the selector takes the owner after this
    return true;
  }
  group.take(mgr, m_hits);
  if (m_hits.empty()) return false;
  Set(owner(m_hits.front()));
  return true;
}

Handle(SubShapeOwner) BodyShape::groupOwner(TopAbs_ShapeEnum type, int index) {
  const bool edge = type == TopAbs_EDGE;
  if (!m_prs) return nullptr;
  if (m_prs->meshPicked()) {
    const int k = type == TopAbs_FACE ? 0 : edge ? 1 : type == TopAbs_VERTEX ? 2 : -1;
    if (k < 0 || index < 0 || index >= m_prs->meshCounts[k]) return nullptr;
    Handle(SubShapeOwner)& owner = m_meshOwners[k][index];
    if (owner.IsNull()) owner = new MeshOwner(myshape, this, k == 0 ? opad::Ref::Kind::Face : edge ? opad::Ref::Kind::Edge : opad::Ref::Kind::Vertex, index);
    return owner;
  }
  const auto& shapes = edge ? m_prs->edgeShapes : m_prs->vertexShapes;
  if (index < 0 || size_t(index) >= shapes.size()) return nullptr;
  auto& owners = edge ? m_edgeOwners : m_vertexOwners;
  if (owners.empty()) owners.resize(shapes.size());
  Handle(SubShapeOwner)& owner = owners[size_t(index)];
  if (owner.IsNull()) {
    owner = new SubShapeOwner(shapes[size_t(index)], this, edge ? 7 : 8, index);  // OCCT's priorities for edges and vertices
    if (edge)
      if (const auto curve = m_prs->curves.find(index); curve != m_prs->curves.end()) owner->curve = curve->second;
  }
  return owner;
}

void NavigationShape::ComputeSelection(const Handle(SelectMgr_Selection)& selection, Standard_Integer) {
  if (!m_prototype.IsNull()) selection->Add(new SharedSensitive(new SelectMgr_EntityOwner(this), m_prototype));
}

// ---------------------------------------------------------------- point clouds
std::atomic<int> BodyPrs::cloudColorMode{0};
size_t BodyPrs::cloudBudget = 8'000'000;

namespace {
// A cloud's points for picking (BodyPrs::meshGroups[2] and the whole body): runs of kRun points lying near each other (the
// Morton order of their places in the cloud's box) are the BVH's elements, each with its box, built on the mesh worker. A
// point pick takes the nearest point in reach; a box or polygon every point it holds (at most kTakeLimit).
class CloudPickSet : public Select3D_SensitiveSet {
  DEFINE_STANDARD_RTTI_INLINE(CloudPickSet, Select3D_SensitiveSet)
 public:
  static constexpr size_t kRun = 32;
  CloudPickSet(std::shared_ptr<const opad::cloud::Points> points, const Bnd_Box& box) : Select3D_SensitiveSet(nullptr), m_points(std::move(points)) {
    const auto& p = *m_points;
    const size_t n = p.size();
    double x0 = 0, y0 = 0, z0 = 0, x1 = 1, y1 = 1, z1 = 1;
    if (!box.IsVoid()) box.Get(x0, y0, z0, x1, y1, z1);
    const double sx = 2097151.0 / std::max(x1 - x0, 1e-9), sy = 2097151.0 / std::max(y1 - y0, 1e-9), sz = 2097151.0 / std::max(z1 - z0, 1e-9);
    auto spread = [](uint64_t v) {  // 21 bits, two zeros between each
      v &= 0x1FFFFF;
      v = (v | v << 32) & 0x1F00000000FFFFull;
      v = (v | v << 16) & 0x1F0000FF0000FFull;
      v = (v | v << 8) & 0x100F00F00F00F00Full;
      v = (v | v << 4) & 0x10C30C30C30C30C3ull;
      v = (v | v << 2) & 0x1249249249249249ull;
      return v;
    };
    std::vector<std::pair<uint64_t, uint32_t>> codes(n);
    OSD_Parallel::For(0, int((n + 65535) / 65536), [&](int b) {
      for (size_t i = size_t(b) * 65536; i < std::min(n, size_t(b + 1) * 65536); ++i) {
        auto q = [&](double v, double lo, double s) { return uint64_t(std::clamp((v - lo) * s, 0.0, 2097151.0)); };
        codes[i] = {spread(q(p.xyz[3 * i], x0, sx)) | spread(q(p.xyz[3 * i + 1], y0, sy)) << 1 | spread(q(p.xyz[3 * i + 2], z0, sz)) << 2, uint32_t(i)};
      }
    });
    std::sort(codes.begin(), codes.end());
    m_order.resize(n);
    for (size_t i = 0; i < n; ++i) m_order[i] = codes[i].second;
    codes = {};
    const size_t runs = (n + kRun - 1) / kRun;
    m_runs.resize(runs);
    m_boxes.resize(runs);
    for (size_t r = 0; r < runs; ++r) m_runs[r] = int(r);
    OSD_Parallel::For(0, int((runs + 4095) / 4096), [&](int b) {
      for (size_t r = size_t(b) * 4096; r < std::min(runs, size_t(b + 1) * 4096); ++r) {
        std::array<float, 6> bb = {1e30f, 1e30f, 1e30f, -1e30f, -1e30f, -1e30f};
        for (size_t k = r * kRun; k < std::min(n, (r + 1) * kRun); ++k)
          for (size_t d = 0; d < 3; ++d) {
            const float v = p.xyz[3 * size_t(m_order[k]) + d];
            bb[d] = std::min(bb[d], v), bb[d + 3] = std::max(bb[d + 3], v);
          }
        m_boxes[r] = bb;
      }
    });
    m_box = Select3D_BndBox3d(SelectMgr_Vec3(x0, y0, z0), SelectMgr_Vec3(x1, y1, z1));
    m_center = gp_Pnt((x0 + x1) / 2, (y0 + y1) / 2, (z0 + z1) / 2);
  }
  Standard_Integer Size() const override { return int(m_runs.size()); }
  Select3D_BndBox3d Box(const Standard_Integer i) const override {
    const auto& b = m_boxes[size_t(m_runs[size_t(i)])];
    return Select3D_BndBox3d(SelectMgr_Vec3(b[0], b[1], b[2]), SelectMgr_Vec3(b[3], b[4], b[5]));
  }
  Standard_Real Center(const Standard_Integer i, const Standard_Integer axis) const override {
    const auto& b = m_boxes[size_t(m_runs[size_t(i)])];
    return 0.5 * (double(b[size_t(axis)]) + b[size_t(axis) + 3]);
  }
  void Swap(const Standard_Integer i, const Standard_Integer j) override { std::swap(m_runs[size_t(i)], m_runs[size_t(j)]); }
  Select3D_BndBox3d BoundingBox() override { return m_box; }
  gp_Pnt CenterOfGeometry() const override { return m_center; }
  Standard_Integer NbSubElements() const override { return int(m_order.size()); }

  // A point pick (UI thread): the nearest point in reach, -1 for none.
  int pick(SelectBasics_SelectingVolumeManager& volume, SelectBasics_PickResult& result) {
    if (volume.GetActiveSelectionType() != SelectMgr_SelectionType_Point) return -1;
    m_best = -1;
    m_bestDepth = RealLast();
    SelectBasics_PickResult unused;
    Select3D_SensitiveSet::Matches(volume, unused);
    if (m_best < 0) return -1;
    result = SelectBasics_PickResult(m_bestDepth, volume.DistToGeometryCenter(m_center), m_bestPoint);
    return m_best;
  }
  // A box or polygon (UI thread): the points it holds.
  void take(SelectBasics_SelectingVolumeManager& volume, std::vector<int>& out) const {
    if (Size() == 0) return;
    const auto& tree = const_cast<CloudPickSet*>(this)->myContent.GetBVH();  // built by the mesh worker: only read here
    std::vector<int> pending{0};
    while (!pending.empty() && out.size() < kTakeLimit) {
      const int at = pending.back();
      pending.pop_back();
      bool inside = false;
      if (!volume.OverlapsBox(tree->MinPoint(at), tree->MaxPoint(at), &inside)) continue;
      const auto& data = tree->NodeInfoBuffer()[size_t(at)];
      if (data.x() == 0) {
        pending.push_back(data.y());
        pending.push_back(data.z());
        continue;
      }
      for (int element = data.y(); element <= data.z() && out.size() < kTakeLimit; ++element) {
        const size_t r = size_t(m_runs[size_t(element)]);
        for (size_t k = r * kRun; k < std::min(m_order.size(), (r + 1) * kRun); ++k)
          if (inside || volume.OverlapsPoint(point(m_order[k]))) out.push_back(int(m_order[k]));
      }
    }
    std::sort(out.begin(), out.end());
    if (out.size() >= kTakeLimit && BodyPrs::log) BodyPrs::log("cloud pick: a box took more than " + std::to_string(kTakeLimit) + " points, the rest left out");
  }

 protected:
  Standard_Boolean overlapsElement(SelectBasics_PickResult& result, SelectBasics_SelectingVolumeManager& volume, Standard_Integer i, Standard_Boolean) override {
    const size_t r = size_t(m_runs[size_t(i)]);
    bool any = false;
    for (size_t k = r * kRun; k < std::min(m_order.size(), (r + 1) * kRun); ++k) {
      SelectBasics_PickResult h;
      const gp_Pnt q = point(m_order[k]);
      if (!volume.OverlapsPoint(q, h)) continue;
      if (!any || h.Depth() < result.Depth()) result = h;
      any = true;
      if (h.Depth() < m_bestDepth) m_bestDepth = h.Depth(), m_best = int(m_order[k]), m_bestPoint = q;
    }
    return any;
  }
  Standard_Boolean elementIsInside(SelectBasics_SelectingVolumeManager& volume, Standard_Integer i, Standard_Boolean) override {
    const size_t r = size_t(m_runs[size_t(i)]);
    for (size_t k = r * kRun; k < std::min(m_order.size(), (r + 1) * kRun); ++k)
      if (!volume.OverlapsPoint(point(m_order[k]))) return false;
    return true;
  }
  Standard_Real distanceToCOG(SelectBasics_SelectingVolumeManager& volume) override { return volume.DistToGeometryCenter(m_center); }

 private:
  static constexpr size_t kTakeLimit = 250000;
  gp_Pnt point(uint32_t i) const { return gp_Pnt(m_points->xyz[3 * size_t(i)], m_points->xyz[3 * size_t(i) + 1], m_points->xyz[3 * size_t(i) + 2]); }
  std::shared_ptr<const opad::cloud::Points> m_points;
  std::vector<uint32_t> m_order;               // point ordinals in Morton order
  std::vector<int> m_runs;                     // the BVH's order of the runs
  std::vector<std::array<float, 6>> m_boxes;   // per run
  Select3D_BndBox3d m_box;
  gp_Pnt m_center;
  int m_best = -1;  // the point pick under way (UI thread only)
  double m_bestDepth = 0;
  gp_Pnt m_bestPoint;
};

class CloudModeGroup : public Select3D_SensitiveEntity, public PickGroup {
  DEFINE_STANDARD_RTTI_INLINE(CloudModeGroup, Select3D_SensitiveEntity)
 public:
  explicit CloudModeGroup(const Handle(CloudPickSet)& set) : Select3D_SensitiveEntity(nullptr), m_set(set) { SetSensitivityFactor(8); }
  Standard_Boolean Matches(SelectBasics_SelectingVolumeManager&, SelectBasics_PickResult&) override { return false; }  // through pick and take
  Standard_Integer NbSubElements() const override { return m_set->NbSubElements(); }
  Select3D_BndBox3d BoundingBox() override { return m_set->BoundingBox(); }
  gp_Pnt CenterOfGeometry() const override { return m_set->CenterOfGeometry(); }
  Standard_Boolean ToBuildBVH() const override { return false; }
  int firstOrdinal() const override { return 0; }
  int pick(SelectBasics_SelectingVolumeManager& volume, SelectBasics_PickResult& result) override { return m_set->pick(volume, result); }
  void take(SelectBasics_SelectingVolumeManager& volume, std::vector<int>& out) const override { m_set->take(volume, out); }

 private:
  Handle(CloudPickSet) m_set;
};

// A colour for a scalar between lo and hi: blue, cyan, green, yellow, red.
Graphic3d_Vec4ub ramp(float v, float lo, float hi) {
  const float t = hi > lo ? std::clamp((v - lo) / (hi - lo), 0.f, 1.f) : 0.5f;
  const float r = std::clamp(1.5f - std::abs(4 * t - 3), 0.f, 1.f), g = std::clamp(1.5f - std::abs(4 * t - 2), 0.f, 1.f), b = std::clamp(1.5f - std::abs(4 * t - 1), 0.f, 1.f);
  return Graphic3d_Vec4ub(uint8_t(r * 255), uint8_t(g * 255), uint8_t(b * 255), 255);
}
}  // namespace

Handle(Graphic3d_ArrayOfPoints) BodyPrs::cloudArray(const opad::cloud::Points& p, const std::vector<uint32_t>* only, int mode, size_t budget, size_t* drawn,
                                                    const std::vector<uint32_t>* overrides, const std::array<double, 3>* own, const opad::cloud::Edit* edit) {
  const size_t base = p.size();
  const opad::cloud::Points* added = edit && !edit->added.empty() ? &edit->added : nullptr;
  const size_t n = only ? only->size() : base;
  if (n == 0 && !added) return nullptr;
  // Which colour: the scan's own, shaded by the normals (grey), the scalar's ramp, or none (the body's colour).
  if (mode == 0) mode = p.colored() ? 1 : p.has_normals() ? 2 : 4;
  if (mode == 1 && !p.colored()) mode = 4;
  if (mode == 2 && !p.has_normals()) mode = 4;
  if (mode == 3 && !p.has_scalar()) mode = 4;
  const bool colours = mode != 4 || overrides;  // an overlay colours its points, the rest take the body's colour
  const Graphic3d_Vec4ub body = own ? Graphic3d_Vec4ub(uint8_t(std::clamp((*own)[0], 0.0, 1.0) * 255), uint8_t(std::clamp((*own)[1], 0.0, 1.0) * 255), uint8_t(std::clamp((*own)[2], 0.0, 1.0) * 255), 255) : Graphic3d_Vec4ub(204, 204, 204, 255);
  const size_t m = std::min(n, std::max<size_t>(budget, 1));
  // An even sample of a bigger cloud: a stride through a pseudo-random order, so scan lines do not beat with it.
  auto pick = [&](size_t k) -> size_t {
    const size_t j = m == n ? k : size_t((uint64_t(k) * 2654435761ull) % n);
    return only ? (*only)[j] : j;
  };
  // An edit's points: moved ones found by a bit, then their offset by search; deleted ones by a bit.
  std::vector<uint64_t> movedBits, deletedBits;
  if (edit) {
    const size_t all = base + (added ? added->size() : 0);
    movedBits.assign(base / 64 + 1, 0);
    for (uint32_t i : edit->moved)
      if (i < base) movedBits[i / 64] |= uint64_t(1) << (i % 64);
    deletedBits.assign(all / 64 + 1, 0);
    for (const auto& r : edit->deleted.ranges)
      for (uint64_t i = r[0]; i <= r[1] && i < all; ++i) deletedBits[size_t(i / 64)] |= uint64_t(1) << (i % 64);
  }
  auto gone = [&](size_t i) { return !deletedBits.empty() && (deletedBits[i / 64] >> (i % 64) & 1); };
  float lo = 0, hi = 1;
  if (mode == 3) {
    std::vector<float> s;
    for (size_t k = 0; k < std::min<size_t>(m, 20000); ++k)
      if (const size_t i = pick(k * std::max<size_t>(1, m / 20000)); i < base) s.push_back(p.scalar[i]);
    std::sort(s.begin(), s.end());
    if (!s.empty()) lo = s[s.size() / 50], hi = s[s.size() - 1 - s.size() / 50];
  }
  // Added points are drawn after the sample, all of them (a few, by hand), unless `only` names its own.
  const size_t extra = added && !only ? added->size() : 0;
  if (m + extra == 0) return nullptr;
  Handle(Graphic3d_ArrayOfPoints) a = new Graphic3d_ArrayOfPoints(int(m + extra), colours ? Graphic3d_ArrayFlags_VertexColor : Graphic3d_ArrayFlags_None);
  const double light[3] = {0.32, 0.45, 0.83};
  auto put = [&](size_t i) {
    if (gone(i)) return;
    const opad::cloud::Points& from = i < base ? p : *added;
    const size_t j = i < base ? i : i - base;
    if (i >= base && (!added || j >= added->size())) return;
    float x = from.xyz[3 * j], y = from.xyz[3 * j + 1], z = from.xyz[3 * j + 2];
    if (i < base && !movedBits.empty() && (movedBits[i / 64] >> (i % 64) & 1)) {
      const auto at = std::lower_bound(edit->moved.begin(), edit->moved.end(), uint32_t(i));
      const float* o = &edit->offsets[3 * size_t(at - edit->moved.begin())];
      x += o[0], y += o[1], z += o[2];
    }
    const int v = a->AddVertex(x, y, z);
    if (!colours) return;
    Graphic3d_Vec4ub c;
    if (overrides && i < overrides->size() && ((*overrides)[i] >> 24) != 0) {
      const uint32_t o = (*overrides)[i];
      c = Graphic3d_Vec4ub(uint8_t(o >> 16), uint8_t(o >> 8), uint8_t(o), 255);
    } else if (mode == 4 || (mode == 1 && !from.colored()) || (mode == 2 && !from.has_normals()) || (mode == 3 && !from.has_scalar())) c = body;
    else if (mode == 1) c = Graphic3d_Vec4ub(from.rgb[3 * j], from.rgb[3 * j + 1], from.rgb[3 * j + 2], 255);
    else if (mode == 2) {
      const float* nn = &from.normals[3 * j];
      const double d = std::abs(nn[0] * light[0] + nn[1] * light[1] + nn[2] * light[2]);
      const uint8_t g = uint8_t(std::clamp(70.0 + 175.0 * d, 0.0, 255.0));
      c = Graphic3d_Vec4ub(g, g, uint8_t(std::min(255, g + 10)), 255);
    } else {
      c = ramp(from.scalar[j], lo, hi);
    }
    a->SetVertexColor(v, c);
  };
  for (size_t k = 0; k < m; ++k) put(pick(k));
  for (size_t k = 0; k < extra; ++k) put(base + k);
  if (a->VertexNumber() == 0) return nullptr;
  if (drawn) *drawn = size_t(a->VertexNumber());
  return a;
}

std::shared_ptr<BodyPrs> BodyPrs::buildCloud(const TopoDS_Shape& shape, const Bnd_Box& box, bool drawingOnly) {
  auto p = std::make_shared<BodyPrs>();
  p->box = box;
  const auto start = std::chrono::steady_clock::now();
  auto points = std::make_shared<const opad::cloud::Points>(opad::cloud::from_shape(shape));
  p->cloudData = points;
  p->cloudMode = cloudColorMode.load();
  p->cloudPoints = cloudArray(*points, nullptr, p->cloudMode, cloudBudget, &p->cloudDrawn);
  p->cloudSpacing = opad::cloud::spacing(*points);
  if (!drawingOnly && points->size()) {
    Handle(CloudPickSet) set = new CloudPickSet(points, box);
    set->BVH();
    p->meshGroups[2] = new CloudModeGroup(set);
    p->meshCounts[2] = int(points->size());
    set->SetSensitivityFactor(6);
    p->whole.push_back(set);
    p->navigation = set;  // the orbit's pivot and the hovered point land on the points
  }
  if (log && points->size() > 1000000)
    log("cloud prs: " + std::to_string(points->size()) + " points, " + std::to_string(p->cloudDrawn) + " drawn, " +
        std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count()) + " ms");
  return p;
}

float BodyShape::pointSize() const {
  return myDrawer->HasOwnPointAspect() ? float(myDrawer->PointAspect()->Aspect()->Scale()) : 1.f;
}

bool BodyShape::setPointSize(float pixels) {
  pixels = std::clamp(std::round(pixels * 2) / 2, 1.f, 12.f);
  if (myDrawer->HasOwnPointAspect() && myDrawer->PointAspect()->Aspect()->Type() == Aspect_TOM_POINT && myDrawer->PointAspect()->Aspect()->Scale() == pixels) return false;
  Quantity_Color colour = myDrawer->HasOwnPointAspect() ? myDrawer->PointAspect()->Aspect()->Color() : myDrawer->ShadingAspect()->Color();
  if (!myDrawer->HasOwnPointAspect()) myDrawer->SetPointAspect(new Prs3d_PointAspect(Aspect_TOM_POINT, colour, pixels));
  myDrawer->PointAspect()->SetTypeOfMarker(Aspect_TOM_POINT);
  myDrawer->PointAspect()->SetScale(pixels);
  SynchronizeAspects();
  return true;
}
