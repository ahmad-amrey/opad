#pragma once
#include <vector>

#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>

namespace opad {

// The faces of `after` that lie on no surface of `before`: what a feature added to a body (a fillet's rounds, a cut's walls,
// a shell's inner skin), not the faces it only trimmed or extended (a fillet's flat neighbours keep their planes). Planes,
// cylinders, cones, spheres and tori are compared by their geometry (unoriented, to 1e-6 of the bodies' size); other
// surfaces by kind and bounding box, so a trimmed free-form face counts as new. Both shapes in one frame. A feature preview
// draws an existing body in its own look and tints these.
std::vector<TopoDS_Face> new_surface_faces(const TopoDS_Shape& before, const TopoDS_Shape& after);

}  // namespace opad
