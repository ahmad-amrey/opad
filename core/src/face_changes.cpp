#include "opad/face_changes.hpp"

#include <BRepAdaptor_Surface.hxx>
#include <BRepBndLib.hxx>
#include <Bnd_Box.hxx>
#include <TopExp.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopoDS.hxx>
#include <algorithm>
#include <array>
#include <cmath>

namespace opad {
namespace {

// One face's surface as numbers: its kind and the values that place it, with a point and an axis direction kept apart so
// they compare unoriented (a plane's normal either way round, a cylinder's axis anywhere along its line).
struct Surface {
  GeomAbs_SurfaceType kind = GeomAbs_OtherSurface;
  gp_Pnt at;                      // a point on the axis or the plane; a sphere's or torus's centre; a cone's apex
  gp_Dir dir;                     // the normal or axis
  std::array<double, 2> size{};   // radii, a cone's semi-angle; for others nothing
  std::array<double, 6> box{};    // other surfaces: the face's box
};

Surface surface_of(const TopoDS_Face& face) {
  Surface s;
  const BRepAdaptor_Surface a(face, Standard_False);
  s.kind = a.GetType();
  switch (s.kind) {
    case GeomAbs_Plane: s.at = a.Plane().Location(), s.dir = a.Plane().Axis().Direction(); break;
    case GeomAbs_Cylinder: s.at = a.Cylinder().Location(), s.dir = a.Cylinder().Axis().Direction(), s.size = {a.Cylinder().Radius(), 0}; break;
    case GeomAbs_Cone: s.at = a.Cone().Apex(), s.dir = a.Cone().Axis().Direction(), s.size = {a.Cone().SemiAngle(), 0}; break;
    case GeomAbs_Sphere: s.at = a.Sphere().Location(), s.size = {a.Sphere().Radius(), 0}; break;
    case GeomAbs_Torus: s.at = a.Torus().Location(), s.dir = a.Torus().Axis().Direction(), s.size = {a.Torus().MajorRadius(), a.Torus().MinorRadius()}; break;
    default: {
      Bnd_Box b;
      BRepBndLib::Add(face, b, Standard_False);
      if (!b.IsVoid()) b.Get(s.box[0], s.box[1], s.box[2], s.box[3], s.box[4], s.box[5]);
    }
  }
  return s;
}

bool same(const Surface& a, const Surface& b, double tol) {
  if (a.kind != b.kind) return false;
  const double angular = 1e-9;
  auto parallel = [&] { return std::abs(std::abs(a.dir.Dot(b.dir)) - 1) < angular; };
  auto on_line = [&] { return gp_Vec(a.dir).Crossed(gp_Vec(a.at, b.at)).Magnitude() < tol; };  // b's point on a's axis
  auto sizes = [&](double t) { return std::abs(a.size[0] - b.size[0]) < t && std::abs(a.size[1] - b.size[1]) < t; };
  switch (a.kind) {
    case GeomAbs_Plane: return parallel() && std::abs(gp_Vec(a.at, b.at).Dot(gp_Vec(a.dir))) < tol;
    case GeomAbs_Cylinder: return parallel() && on_line() && sizes(tol);
    case GeomAbs_Cone: return parallel() && a.at.Distance(b.at) < tol && sizes(1e-9);
    case GeomAbs_Sphere: return a.at.Distance(b.at) < tol && sizes(tol);
    case GeomAbs_Torus: return parallel() && a.at.Distance(b.at) < tol && sizes(tol);
    default:
      for (size_t i = 0; i < a.box.size(); ++i)
        if (std::abs(a.box[i] - b.box[i]) > tol) return false;
      return true;
  }
}

}  // namespace

std::vector<TopoDS_Face> new_surface_faces(const TopoDS_Shape& before, const TopoDS_Shape& after) {
  std::vector<TopoDS_Face> out;
  if (after.IsNull()) return out;
  TopTools_IndexedMapOfShape was, now;
  if (!before.IsNull()) TopExp::MapShapes(before, TopAbs_FACE, was);
  TopExp::MapShapes(after, TopAbs_FACE, now);
  Bnd_Box box;
  if (!before.IsNull()) BRepBndLib::Add(before, box, Standard_False);
  BRepBndLib::Add(after, box, Standard_False);
  const double tol = box.IsVoid() ? 1e-7 : std::max(1e-7, 1e-6 * std::sqrt(box.SquareExtent()));
  std::vector<Surface> old;
  old.reserve(was.Extent());
  for (int i = 1; i <= was.Extent(); ++i) old.push_back(surface_of(TopoDS::Face(was(i))));
  for (int i = 1; i <= now.Extent(); ++i) {
    const TopoDS_Face face = TopoDS::Face(now(i));
    const Surface s = surface_of(face);
    if (std::none_of(old.begin(), old.end(), [&](const Surface& o) { return same(o, s, tol); })) out.push_back(face);
  }
  return out;
}

}  // namespace opad
