#include "opad/design/sketch_edit.hpp"
#include <BRepAdaptor_Curve.hxx>
#include <BRepBndLib.hxx>
#include <Bnd_Box.hxx>
#include <GeomAPI_ProjectPointOnCurve.hxx>
#include <GeomConvert.hxx>
#include <Geom_BSplineCurve.hxx>
#include <Geom_TrimmedCurve.hxx>
#include <algorithm>
#include <cmath>
#include <map>
#include <regex>
#include <set>
#include <unordered_map>

namespace opad::design {
int add_cubic_spline(Sketch& sk,const std::vector<int>& nodes,bool construction) {
  if(nodes.size()<2) throw Error("A spline needs at least two nodes");
  std::vector<gp_Pnt> p;for(int id:nodes) {const auto* n=sk.point(id);if(!n)throw Error("Missing spline node");p.emplace_back(n->x,n->y,0);}
  const bool closed=nodes.size()>2 && nodes.front()==nodes.back();
  auto tangent=[&](size_t i) {
    if(closed && (i==0 || i==p.size()-1)) return gp_Vec(p[p.size()-2],p[1])*0.5;
    if(i==0) return gp_Vec(p[0],p[1]);
    if(i==p.size()-1) return gp_Vec(p[i-1],p[i]);
    return gp_Vec(p[i-1],p[i+1])*0.5;
  };
  SkEntity e;e.type=SkEntity::Type::Spline;e.degree=3;e.construction=construction;e.p.push_back(nodes[0]);
  for(size_t i=1;i<p.size();++i) {
    const auto out=p[i-1].Translated(tangent(i-1)/3),in=p[i].Translated(-tangent(i)/3);
    e.p.push_back(sk.add_point(out.X(),out.Y()));e.p.push_back(sk.add_point(in.X(),in.Y()));e.p.push_back(nodes[i]);
  }
  for(size_t i=0;i<p.size();++i) {e.knots.push_back(double(i));e.multiplicities.push_back(i==0 || i==p.size()-1?4:3);}
  e.weights.assign(e.p.size(),1);e.id=sk.next_id();sk.entities.push_back(e);return e.id;
}
int insert_spline_node(Sketch& sk,int entity,double u,double v) {
  auto* e=sk.entity(entity);if(!e || e->type!=SkEntity::Type::Spline || e->fixed) throw Error("Select an editable spline");
  BRepAdaptor_Curve adaptor(entity_edge(sk,*e,Frame{}));
  auto curve=GeomConvert::CurveToBSplineCurve(new Geom_TrimmedCurve(adaptor.Curve().Curve(),adaptor.FirstParameter(),adaptor.LastParameter()));
  GeomAPI_ProjectPointOnCurve projection(gp_Pnt(u,v,0),curve);if(!projection.NbPoints()) throw Error("Cannot locate spline node");
  const double t=projection.LowerDistanceParameter();const auto at=curve->Value(t);
  if(t<=curve->FirstParameter()+1e-9 || t>=curve->LastParameter()-1e-9) throw Error("Pick inside the spline, away from its endpoints");
  curve->InsertKnot(t,curve->Degree(),1e-10,false);
  const auto old=e->p;e->p.clear();e->knots.clear();e->weights.clear();e->multiplicities.clear();e->degree=curve->Degree();e->periodic=curve->IsPeriodic();
  int inserted=0;double closest=1e100;
  for(int i=1;i<=curve->NbPoles();++i) {
    const auto p=curve->Pole(i);int id=0;
    for(int candidate:old) {const auto* q=sk.point(candidate);if(q && std::hypot(q->x-p.X(),q->y-p.Y())<1e-9) {id=candidate;break;}}
    if(!id) id=sk.add_point(p.X(),p.Y());
    e->p.push_back(id);e->weights.push_back(curve->Weight(i));
    if(p.Distance(at)<closest) {closest=p.Distance(at);inserted=id;}
  }
  for(int i=1;i<=curve->NbKnots();++i) {e->knots.push_back(curve->Knot(i));e->multiplicities.push_back(curve->Multiplicity(i));}
  for(int id:old) {
    bool constrained=false;for(const auto& c:sk.constraints) constrained|=std::find(c.refs.begin(),c.refs.end(),id)!=c.refs.end();
    if(!constrained) sk.remove(id);
  }
  return inserted;
}
std::vector<int> dangling_vertices(const Sketch& sk,double tolerance) {
  struct Curve {int id;Handle(Geom_Curve) curve;double first,last;Bnd_Box box;};
  std::vector<Curve> curves;std::vector<std::pair<int,int>> ends;
  for(const auto& e:sk.entities) {
    if(e.construction || e.type==SkEntity::Type::Point) continue;
    auto edge=entity_edge(sk,e,Frame{});if(edge.IsNull()) continue;
    BRepAdaptor_Curve c(edge);Curve item{e.id,c.Curve().Curve(),c.FirstParameter(),c.LastParameter(),{}};BRepBndLib::Add(edge,item.box);item.box.Enlarge(tolerance);curves.push_back(item);
    if(e.type==SkEntity::Type::Line) {ends.push_back({e.p[0],e.id});ends.push_back({e.p[1],e.id});}
    else if(e.type==SkEntity::Type::Arc) {ends.push_back({e.p[1],e.id});ends.push_back({e.p[2],e.id});}
    else if(e.type==SkEntity::Type::Spline && !c.IsClosed() && !c.IsPeriodic()) {ends.push_back({e.p.front(),e.id});ends.push_back({e.p.back(),e.id});}  // a closed spline has no ends
  }
  std::set<int> result;
  for(const auto& [id,owner]:ends) {
    const auto* p=sk.point(id);if(!p)continue;const gp_Pnt at(p->x,p->y,0);bool joined=false;
    for(const auto& c:curves) {
      if(c.id==owner || c.box.IsOut(at)) continue;
      GeomAPI_ProjectPointOnCurve nearest(at,c.curve,c.first,c.last);
      if(nearest.NbPoints() && nearest.LowerDistance()<=tolerance) {joined=true;break;}
    }
    if(!joined) result.insert(id);
  }
  return {result.begin(),result.end()};
}
json copy_entities(const Sketch& sk,const std::vector<int>& ids,double bx,double by) {
  // The curve each id names (itself, or a point's point curves), gathered once: a box selection names every point too, and
  // a point's id missed the curves' binary search and scanned them per point (30,000 segments: seconds).
  std::set<int> curves,kept;std::unordered_multimap<int,int> names;
  for(const auto& e:sk.entities){names.emplace(e.id,e.id);if(e.type==SkEntity::Type::Point && !e.p.empty())names.emplace(e.p[0],e.id);}
  for(int id:ids)for(auto [it,end]=names.equal_range(id);it!=end;++it)curves.insert(it->second);
  if(curves.empty())throw Error("select curves to copy");
  Sketch out;
  for(const auto& e:sk.entities)if(curves.count(e.id)) {
    SkEntity c=e;c.fixed=false;c.source=json();c.equation=json();out.entities.push_back(c);kept.insert(e.id);
    for(int id:e.p)if(kept.insert(id).second){SkPoint p=*sk.point(id);p.fixed=false;out.points.push_back(p);}
  }
  auto inside=[&](const std::vector<int>& refs){return std::all_of(refs.begin(),refs.end(),[&](int id){return kept.count(id)>0;});};
  using T=SkConstraint::Type;
  for(const auto& c:sk.constraints) {
    const bool coordinate=(c.type==T::HDistance || c.type==T::VDistance) && c.refs.size()==1;
    if(c.type!=T::Fix && !coordinate && inside(c.refs) && inside(c.anchors))out.constraints.push_back(c);
  }
  out.validate();
  return {{"format","opad.sketch.clipboard"},{"version",1},{"base",{bx,by}},{"sketch",out.to_json()}};
}

std::vector<int> paste_entities(Sketch& sk,const json& clip,double x,double y,const ParamTable& params,int* next_dimension) {
  if(!clip.is_object() || clip.value("format",std::string())!="opad.sketch.clipboard" || !clip.contains("sketch") || !clip.contains("base"))throw Error("the clipboard holds no sketch curves");
  const Sketch from=Sketch::from_json(clip.at("sketch"));
  const double dx=x-clip.at("base").at(0).get<double>(),dy=y-clip.at("base").at(1).get<double>();
  if(!std::isfinite(dx) || !std::isfinite(dy))throw Error("the clipboard holds no sketch curves");
  std::map<int,int> ids;std::vector<int> made;
  for(const auto& p:from.points)ids[p.id]=sk.add_point(p.x+dx,p.y+dy);
  for(auto e:from.entities){const int old=e.id;e.id=sk.next_id();for(int& p:e.p)p=ids.at(p);ids[old]=e.id;made.push_back(e.id);sk.entities.push_back(std::move(e));}
  // Each copied dimension takes a new document-wide number (from `next_dimension`, else past the sketch's own), and an
  // expression naming a copied dimension names its copy; one naming a dimension that stayed behind keeps that name.
  int local=1;
  for(const auto& c:sk.constraints)if(c.is_dimension())local=std::max(local,(c.num>0?c.num:c.id)+1);  // an unnumbered one is still d<id>
  int& next=next_dimension?*next_dimension:local;
  next=std::max(next,local);
  std::vector<int> dimensions;std::map<std::string,std::string> renames;
  for(auto c:from.constraints) {
    const int old=c.id;c.id=sk.next_id();
    for(int& r:c.refs)r=ids.at(r);
    for(int& r:c.anchors)r=ids.at(r);
    if(c.pos[0]!=0 || c.pos[1]!=0){c.pos[0]+=dx;c.pos[1]+=dy;}  // a placed label moves with it (0, 0: never placed)
    ids[old]=c.id;
    if(c.is_dimension()) {
      const std::string was="d"+std::to_string(c.num>0?c.num:old);  // its name in the clip (the id was changed above)
      c.num=next++;
      renames[was]=dimension_name(c);
      if(!c.expr.empty())dimensions.push_back(c.id);
    }
    sk.constraints.push_back(std::move(c));
  }
  for(int id:dimensions) {
    SkConstraint* c=sk.constraint(id);
    c->expr=expr_rename(c->expr,renames);
  }
  const auto table=sketch_parameters(sk,params);
  for(int id:dimensions) {
    SkConstraint* c=sk.constraint(id);
    try{table.as(c->type==SkConstraint::Type::Angle?Dim::Angle:Dim::Length,c->expr);}catch(const std::exception&){c->expr.clear();}
  }
  return made;
}
}
