#include "opad/agent.hpp"
#include "opad/assets.hpp"
#include "opad/checks.hpp"
#include "opad/deviation.hpp"
#include "opad/geometry.hpp"
#include "opad/inspect.hpp"
#include "opad/mass.hpp"
#include "opad/mesh_edit.hpp"
#include "opad/recognize.hpp"
#include "opad/design/dimensions.hpp"
#include "opad/design/feature.hpp"
#include "opad/design/provenance.hpp"
#include "opad/design/sketch_geom.hpp"
#include "opad/design/sketch_modify.hpp"
#include "opad/design/sketch_reference.hpp"
#include <BRepCheck_Analyzer.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <set>
#include <map>

namespace opad::agent {
namespace {
size_t limit(const json& args){return size_t(std::clamp(args.value("limit",25),1,100));}
size_t offset(const json& args){return size_t(std::max(0,args.value("offset",0)));}
json page(json items,size_t count,const json& args) {
  return {{"items",std::move(items)},{"offset",offset(args)},{"limit",limit(args)},{"total",count},
    {"next_offset",offset(args)+limit(args)<count?json(offset(args)+limit(args)):json(nullptr)}};
}
json slice(const json& values,const json& args) {
  json items=json::array();for(size_t i=offset(args);i<values.size()&&items.size()<limit(args);++i)items.push_back(values[i]);return page(std::move(items),values.size(),args);
}
json signature(json info) {
  json result=json::object();for(const char* key:{"type","surface","curve","point","center","normal","axis","radius","area","length","bbox"})if(info.contains(key))result[key]=info[key];return result;
}
bool same_signature(const json& a,const json& b) {
  if(a.is_number()&&b.is_number())return std::abs(a.get<double>()-b.get<double>())<=1e-7*std::max({1.0,std::abs(a.get<double>()),std::abs(b.get<double>())});
  if(a.type()!=b.type() || a.size()!=b.size())return false;
  if(a.is_object()){for(const auto& [key,v]:a.items())if(!b.contains(key)||!same_signature(v,b[key]))return false;return true;}
  if(a.is_array()){for(size_t i=0;i<a.size();++i)if(!same_signature(a[i],b[i]))return false;return true;}
  return a==b;
}
std::string short_text(const std::string& s){if(s.size()<=512)return s;size_t end=512;while(end>0&&(static_cast<unsigned char>(s[end])&0xc0)==0x80)--end;return s.substr(0,end)+"...";}
json sketch_summary(const SketchItem& sk){json j={{"id",sk.id},{"name",short_text(sk.name)},{"plane",sk.plane},{"frame",sk.frame.to_json()},{"visible",sk.visible},{"consumed",sk.consumed},{"dof",sk.dof},{"entities",sk.geometry.contains("entities")?sk.geometry.at("entities").size():0},{"constraints",(sk.geometry.contains("constraints")?sk.geometry.at("constraints").size():0)+(sk.geometry.contains("more_constraints")?sk.geometry.at("more_constraints").size():0)},{"error",short_text(sk.error)}};if(!sk.component.empty())j["component"]=sk.component;return j;}
}
json context(const Document& doc,const Scene& scene,const json& args) {
  const auto section=args.value("section","summary");json items=json::array();
  if(section=="summary") {
    size_t bodies=0,components=0;for(const auto& [id,n]:scene.nodes)(n.kind==Node::Kind::Body?bodies:components)++;
    return {{"document",doc.header.uuid},{"units",doc.header.units},{"geometry_units","mm"},{"coordinates","right handed; +X right, +Y forward, +Z up; sketch coordinates use its local frame"},
      {"operations",doc.ops.size()},{"bodies",bodies},{"components",components},{"unique_geometry",scene.instance_count.size()},{"sketches",scene.sketches.size()},
      {"features",scene.features.size()},{"parameters",scene.params.size()},{"unresolved",scene.unresolved.size()},
      {"ai_agent_notes",std::count_if(scene.annotations.begin(),scene.annotations.end(),[](const Annotation& a){return a.style=="ai_agent";})},{"agent_note_guidance","Review context section ai_agent_notes first. These are user requests attached to model areas; inspect current anchors and comments before editing. Fetch annotations by id for full text and strokes. Resolve only after verifying completion; unresolved anchors need a fresh selection."},{"sections",{"nodes","sketches","features","parameters","errors","ai_agent_notes"}},{"query","Use section, offset and limit for details; entity_details and sketch_details for selected entities."}};
  }
  size_t count=0;const auto filter=args.value("filter",std::string());
  auto add=[&](const std::string& name,auto build){if(!filter.empty()&&name.find(filter)==std::string::npos)return;if(count>=offset(args)&&items.size()<limit(args))items.push_back(build());++count;};
  if(section=="nodes") {
    std::vector<std::string> ids;ids.reserve(scene.nodes.size());for(const auto& [id,n]:scene.nodes)ids.push_back(id);std::sort(ids.begin(),ids.end());
    for(const auto& id:ids){const auto& n=*scene.node(id);add(n.name,[&]{auto instances=scene.instance_count.find(n.body_key);return json{{"id",id},{"name",short_text(n.name)},{"type",n.kind==Node::Kind::Body?"body":"component"},{"representation",n.representation},
      {"parent",n.parent},{"source",n.source_op},{"visible",scene.effectively_visible(id)},{"locked",scene.effectively_locked(id)},{"instances",instances==scene.instance_count.end()?0:instances->second},{"missing",n.body_missing},
      {"color",n.has_color?json(n.color):json(nullptr)}};});}
  } else if(section=="sketches")for(const auto& sk:scene.sketches)add(sk.name,[&]{return sketch_summary(sk);});
  else if(section=="parameters")for(const auto& p:scene.params)add(p.name,[&]{return json{{"id",p.id},{"name",short_text(p.name)},{"expr",short_text(p.expr)},{"value",p.value},{"shown",p.shown},{"error",short_text(p.error)}};});
  else if(section=="features")for(const auto& f:scene.features)add(f.name,[&]{json result={{"id",f.id},{"kind",f.kind},{"name",short_text(f.name)},{"suppressed",f.suppressed},{"error",short_text(f.error)}};if(!f.suppress_if.empty())result["suppress_if"]=f.suppress_if;
    std::set<std::string> dependencies;std::function<void(const json&)> walk=[&](const json& j){if(j.is_array())for(const auto& v:j)walk(v);else if(j.is_object())for(const auto& [key,v]:j.items()){if((key=="sketch"||key=="body"||key=="feature")&&v.is_string())dependencies.insert(v.get<std::string>());else walk(v);}else if(j.is_string())for(const auto& name:design::expr_identifiers(j.get<std::string>()))if(const auto* p=scene.param(name))dependencies.insert(p->id);};walk(f.inputs);
    result["dependencies"]=dependencies;result["input_names"]=json::array();for(const auto& [key,v]:f.inputs.items())result["input_names"].push_back(key);return result;});
  else if(section=="ai_agent_notes") {for(const auto& a:scene.annotations)if(a.style=="ai_agent")add(a.text,[&]{return json{{"id",a.id},{"text",short_text(a.text)},{"anchor",a.anchor.to_json()},{"unresolved",a.unresolved},{"has_drawing",!a.drawing.is_null()},{"comments",a.comments.size()},{"by",short_text(a.by)}};});}
  else if(section=="errors")for(const auto& e:scene.unresolved)add(e.reason,[&]{return json{{"op",e.op_id},{"type",e.op_type},{"reason",short_text(e.reason)}};});
  else throw Error("Unknown context section: "+section);
  auto out=page(std::move(items),count,args);out["document"]=doc.header.uuid;out["section"]=section;return out;
}
json sketch_details(const Document&,const Scene& scene,const json& args) {
  const auto* sk=scene.sketch(args.at("sketch").get<std::string>());if(!sk)throw Error("Sketch no longer exists. Request context section sketches.");
  const auto section=args.value("section","summary");if(section=="summary")return sketch_summary(*sk);
  // Both lists (Sketch::to_json); each dimension with its document-wide name (d7), which any numeric input can use.
  if(section=="constraints")return slice(design::named_constraint_records(design::constraint_records(sk->geometry)),args);
  if(section=="points" || section=="entities" || section=="constraints")return sk->geometry.contains(section)?slice(sk->geometry.at(section),args):slice(json::array(),args);
  if(section=="profiles") {
    const auto geometry=design::Sketch::from_json(sk->geometry);auto regions=design::sketch_regions(geometry,sk->frame);design::identify_regions(geometry,regions,sk->frame);
    json items=json::array();for(size_t i=offset(args);i<regions.size()&&items.size()<limit(args);++i){const auto& r=regions[i];items.push_back({{"sketch",sk->id},{"at",{r.u,r.v}},{"boundary",r.boundary},{"area",area_properties(r.face).mass},{"position",sk->frame.to_world(r.u,r.v)}});}return page(std::move(items),regions.size(),args);
  }
  if(section=="chain") {
    const int seed=args.at("entity").get<int>();const auto geometry=design::Sketch::from_json(sk->geometry);
    if(!geometry.entity(seed))throw Error("Unknown sketch entity. Request sketch_details section entities.");
    return slice(design::connected_entities(geometry,{seed}),args);
  }
  throw Error("Unknown sketch detail section: "+section);
}
json reference_token(const Document& doc,const Scene& scene,const Ref& ref) {
  json token={{"document",doc.header.uuid},{"ref",ref.to_json()}};
  if(ref.kind==Ref::Kind::Point)return token;
  const auto* node=scene.node(ref.body);
  if(!node)throw Error("Reference body no longer exists. Request a new selection.");
  token["geometry"]=node->body_key;token["placement"]=scene.world(ref.body).to_json();
  if(ref.kind!=Ref::Kind::Body)token["signature"]=signature(inspect_ref(doc,scene,ref));
  return token;
}
json resolve_reference(const Document& doc,const Scene& scene,const json& token,bool remap) {
  // document is optional (it is always the bound one) and so is signature (used only to remap) (TODO 10 B6).
  if(token.contains("document") && token.value("document","")!=doc.header.uuid)return {{"status","wrong_document"},{"action","Request a reference from the bound document."}};
  const auto ref=Ref::from_json(token.at("ref"));
  if(ref.kind==Ref::Kind::Point)return {{"status","resolved"},{"reference",token}};
  const auto* node=scene.node(ref.body);if(!node)return {{"status","missing"},{"action","Request a new selection; the body was deleted."}};
  const bool sameGeometry=token.value("geometry","")==node->body_key,samePlacement=token.contains("placement")&&token["placement"]==scene.world(ref.body).to_json();
  if((sameGeometry&&samePlacement) || (remap && (sameGeometry || ref.kind==Ref::Kind::Body)))return {{"status","resolved"},{"reference",reference_token(doc,scene,ref)}};
  if(!remap || !token.contains("signature"))return {{"status","stale"},{"action","Use resolve_reference with remap=true, or request a fresh selection. Geometry or placement changed."}};
  // Only unique unchanged geometric signatures may be remapped. Similarity or an
  // equal face count is insufficient evidence to silently retarget a design.
  const auto shape=node_world_shape(doc,scene,ref.body);const auto kind=ref.kind==Ref::Kind::Center?Ref::Kind::Edge:ref.kind;
  const auto count=subshape_count(shape,kind);json matches=json::array();int total=0;
  if(count>512)return {{"status","stale"},{"action","This body exceeds the bounded remapping budget. Request a fresh selection rather than guessing an index."},{"entities",count}};
  for(int i=0;i<count;++i){auto candidate=ref;candidate.index=i;try{if(same_signature(token["signature"],signature(inspect_ref(doc,scene,candidate)))){++total;if(matches.size()<10)matches.push_back(reference_token(doc,scene,candidate));}}catch(const Error&){}
  }
  if(total==1)return {{"status","resolved"},{"reference",matches[0]},{"method","unique geometric signature"}};
  return {{"status",total>1?"ambiguous":"stale"},{"candidates",matches},{"matches",total},{"action","Select the intended entity again; no unique stable match was proved."}};
}
json entity_details(const Document& doc,const Scene& scene,const json& args,design::Provenance* shared) {
  if(args.contains("feature")){
    const auto* feature=scene.feature(args["feature"].get<std::string>());if(!feature)throw Error("Unknown feature");
    return {{"id",feature->id},{"kind",feature->kind},{"name",feature->name},{"inputs",feature->inputs},{"error",feature->error}};
  }
  const auto ref=Ref::from_json(args.at("ref"));auto out=inspect_ref(doc,scene,ref);
  for(const char* key:{"edges","vertices","adjacent_faces","modified_by","path"})if(out.contains(key)&&out[key].is_array())out[key]=slice(out[key],args);
  out["reference"]=reference_token(doc,scene,ref);
  // TODO 11 UI-94: the feature that made it, so an agent can act on "the boss" (related lists its faces).
  if(ref.kind==Ref::Kind::Face || ref.kind==Ref::Kind::Edge)try{
    std::unique_ptr<design::Provenance> own;if(!shared)own=std::make_unique<design::Provenance>(doc);design::Provenance& provenance=shared?*shared:*own;
    const auto& owners=ref.kind==Ref::Kind::Face?provenance.face_owners(ref.body):provenance.edge_owners(ref.body);
    if(ref.index>=0 && size_t(ref.index)<owners.size())out["created_by"]=provenance.describe(owners[size_t(ref.index)]);
  }catch(...){}  // optional evidence: the details stand without it
  return out;
}
json query_entities(const Document& doc,const Scene& scene,const json& args,const std::function<bool()>& cancelled) {
  const auto body=args.at("body").get<std::string>();
  const auto* node=scene.node(body);
  if(!node || node->kind!=Node::Kind::Body || node->body_missing)throw Error("query_entities requires an available body");
  const auto kind=args.value("kind","edge");
  const auto refKind=kind=="face"?Ref::Kind::Face:kind=="vertex"?Ref::Kind::Vertex:Ref::Kind::Edge;
  const auto shape=node_world_shape(doc,scene,body);const int entities=subshape_count(shape,refKind);
  if(entities>10000)throw Error("Body exceeds query budget of 10000 entities");
  const auto [recognition,given]=split_recognized(args.value("filters",json::object()));
  // Expressions in the filters ("height", "w / 2") as the design reads them, so the rule it hands back means the same.
  const json filters=design::evaluate_rule_filters(design::scene_parameters(scene,{},"mm"),given);
  if(filters.contains("loop") && refKind!=Ref::Kind::Edge)throw Error("a \"loop\" filter picks edges: give kind \"edge\"");
  if(filters.contains("of_face") && refKind!=Ref::Kind::Edge)throw Error("an \"of_face\" filter picks edges: give kind \"edge\"");
  const double tolerance=args.value("tolerance_mm",1e-5);
  const std::string detailMode=args.value("detail","full");
  if(detailMode!="full" && detailMode!="compact")throw Error("detail is \"full\" (every field and a reference token per item, the default) or \"compact\"");
  const bool compact=detailMode=="compact";
  std::vector<int> recognized;  // TODO 11 UI-97: {"recognized":"hole","diameter":6} narrows the scan to those groups' faces
  if(!recognition.is_null()){if(refKind!=Ref::Kind::Face)throw Error("a \"recognized\" filter picks faces: give kind \"face\"");recognized=recognized_faces(shape,recognition,tolerance,cancelled);}
  if(filters.contains("radius_min") && filters.contains("radius_max") && filters["radius_min"].get<double>()>filters["radius_max"].get<double>())throw Error("radius_min exceeds radius_max");
  auto axis=[](const std::string& a){return a=="x"?0:a=="y"?1:2;};
  if(filters.contains("bounds"))for(int i=0;i<3;++i){const json& lo=filters["bounds"]["min"][i];const json& hi=filters["bounds"]["max"][i];if(!lo.is_null() && !hi.is_null() && lo.get<double>()>hi.get<double>())throw Error("Invalid bounding region");}
  // What the filters measure beyond inspect_ref's details: an edge's loop (inner: on a hole of a face), of_face.
  const auto describe=filters.contains("loop") || filters.contains("of_face")?entity_describer(shape,filters,tolerance):std::function<json(const TopoDS_Shape&)>();
  TopTools_IndexedMapOfShape subs;if(describe)TopExp::MapShapes(shape,TopAbs_EDGE,subs);
  // compact: the ref and a few rounded numbers per item (about a tenth of the full item); the body's key and placement once,
  // in reference, for every item (a reference token is that with the item's ref).
  auto rounded=[](const json& v)->json{
    if(v.is_number())return std::round(v.get<double>()*1e4)/1e4;
    if(v.is_array()){json out=json::array();for(const auto& x:v)out.push_back(x.is_number()?json(std::round(x.get<double>()*1e4)/1e4):x);return out;}
    return v;
  };
  auto brief=[&](const json& d){
    json j={{"ref",d.value("ref","")}};
    for(const char* key:{"curve","surface","recognized","length","area","radius","start","end","center","normal","direction","point","loop"})
      if(d.contains(key) && !d[key].is_null() && !(d[key].is_string() && d[key].get<std::string>().empty()))j[key]=rounded(d[key]);
    return j;
  };
  size_t count=0;json items=json::array();
  for(int i=0;i<entities;++i){
    if(cancelled && cancelled())throw Error("cancelled");
    if(!recognition.is_null() && !std::binary_search(recognized.begin(),recognized.end(),i))continue;
    Ref ref;ref.body=body;ref.kind=refKind;ref.index=i;
    auto detail=inspect_ref(doc,scene,ref);
    if(describe && i<subs.Extent()){const json d=describe(subs(i+1));for(const char* key:{"loop","of_face"})if(d.contains(key))detail[key]=d[key];}
    if(!entity_matches(detail,filters,tolerance))continue;  // the same filters rule selectors use (TODO 10 B7)
    if(count>=offset(args) && items.size()<limit(args)){
      if(compact)items.push_back(brief(detail));
      else {detail["reference"]=reference_token(doc,scene,ref);items.push_back(std::move(detail));}
    }
    ++count;
  }
  auto out=page(std::move(items),count,args);out["body"]=body;out["coordinates"]="world mm";out["scanned"]=entities;
  if(compact){
    Ref whole;whole.body=body;whole.kind=Ref::Kind::Body;
    auto token=reference_token(doc,scene,whole);token.erase("ref");
    out["detail"]="compact";out["reference"]=token;  // every item's token: {ref, geometry, placement}
  }
  out["status"]=count==0?"no_match":args.value("ambiguity","all")=="unique" && count!=1?"ambiguous":"matched";
  out["selection_allowed"]=count>0 && (args.value("ambiguity","all")=="all" || count==1);
  // What it matched as a ready rule reference (mcp-eval 2026-10-06): index references broke when a parameter renumbered the
  // edges, rule ones survived. A face/edge input takes it as it is and matches again whenever the feature is computed.
  if(count>0 && args.contains("filters") && args["filters"].is_object() && !args["filters"].empty()){
    json rule={{"body",body},{"kind",kind},{"select",args["filters"]},{"expect",count}};
    if(args.contains("tolerance_mm"))rule["tolerance_mm"]=args["tolerance_mm"];
    out["rule"]=rule;
    out["rule_use"]="Pass rule as one item of a face/edge input (e.g. fillet edges: [rule]): it picks these by geometry each time the feature is computed and fails when the count is no longer expect; prefer it to index references, which a topology change renumbers.";
  }
  return out;
}
json validate_design(const Document& doc,const Scene& scene,const json& args,const std::function<bool()>& cancelled) {
  // checks (TODO 10 B13, B17): "solid" (each body's validity, the default), "interference", "print".
  const json checks=args.value("checks",json::array({"solid"}));
  auto wants=[&](const char* c){for(const auto& v:checks)if(v==c)return true;return false;};
  for(const auto& v:checks)if(v!="solid" && v!="interference" && v!="print")throw Error("checks are solid, interference and print, not "+v.dump());
  json extra=json::object();
  if(wants("interference"))extra["interference"]=check_interference(doc,scene,args,cancelled);
  if(wants("print"))extra["print"]=check_print(doc,scene,args,cancelled);
  if(!wants("solid")){extra["checks"]=checks;return extra;}
  auto bodies=args.contains("select")?args["select"].get<std::vector<std::string>>():scene.all_bodies();
  // A linked file that is not loaded (missing, untrusted, unreadable) leaves its parts without geometry: they are reported
  // as not loaded and the rest is validated (mcp-eval 2026-10-06: "body entry not found" failed the whole command).
  size_t unloaded=0;for(const auto& id:scene.all_bodies())if(const auto* n=scene.node(id);n && n->body_missing && n->linked)++unloaded;
  size_t otherUnresolved=0;for(const auto& u:scene.unresolved)if(u.reason.rfind("linked file ",0)!=0)++otherUnresolved;
  json items=json::array();bool valid=otherUnresolved==0;
  for(size_t i=offset(args);i<bodies.size()&&items.size()<limit(args);++i){
    if(cancelled && cancelled())throw Error("cancelled");
    const auto* node=scene.node(bodies[i]);if(!node)throw Error("Unknown validation body: "+bodies[i]);
    if(node->body_missing){
      items.push_back({{"id",bodies[i]},{"name",node->name},{"valid",nullptr},{"loaded",false},{"representation",node->representation},
        {"reason",node->linked?"part of a linked file that is not loaded: not validated":"its body entry is missing from the document"}});
      if(!node->linked)valid=false;
      continue;
    }
    auto shape=node_world_shape(doc,scene,bodies[i]);const bool ok=!shape.IsNull()&&BRepCheck_Analyzer(shape).IsValid();valid=valid&&ok;
    int solids=0;for(TopExp_Explorer ex(shape,TopAbs_SOLID);ex.More();ex.Next())++solids;
    json volume,area,error;  // span by span (gap log #4); a body the kernel cannot walk is reported, not fatal
    try{volume=volume_properties(shape).mass;area=area_properties(shape).mass;}catch(const Error& e){error=e.what();}
    items.push_back({{"id",bodies[i]},{"valid",ok&&error.is_null()},{"solids",solids},{"volume_mm3",volume},{"area_mm2",area},{"bbox",bbox_to_json(node_tight_bbox(doc,scene,bodies[i]))},{"representation",node->representation}});
    if(!error.is_null()){items.back()["error"]=error;valid=false;}
  }
  auto out=page(std::move(items),bodies.size(),args);out["valid_page"]=valid;out["unresolved"]=scene.unresolved.size();out["scope"]="Geometry validity and exact measurements; not a manufacturing assessment.";
  if(unloaded){
    json files=json::array();
    try{for(const auto& a:asset_status(doc))if(a.state!="ok" && a.state!="embedded")files.push_back({{"import",a.import_id},{"name",a.name},{"path",a.path},{"state",a.state},{"reason",a.reason}});}catch(const std::exception&){}
    out["not_loaded"]={{"bodies",unloaded},{"files",files},{"note","Linked parts not loaded are listed with loaded=false and not validated; the rest is."}};
  }
  for(auto& [k,v]:extra.items())out[k]=v;
  return out;
}

namespace {
struct GuideSection {
  std::string id, title, text;
};
// The guide cut at its `##` headings (not inside code fences); the text before the first one is the overview. Ids are the
// headings in lower case, words joined by '-': "Units and expressions" -> units-and-expressions.
const std::vector<GuideSection>& guide_sections() {
  static const std::vector<GuideSection> sections = [] {
    std::vector<GuideSection> out{{"overview", "Overview", {}}};
    const std::string& text = guide();
    bool fence = false;
    for (size_t at = 0; at < text.size();) {
      const size_t end = std::min(text.find('\n', at), text.size());
      const std::string line = text.substr(at, end - at);
      if (line.rfind("```", 0) == 0) fence = !fence;
      if (!fence && line.rfind("## ", 0) == 0) {
        std::string title = line.substr(3), id;
        for (char c : title)
          if (std::isalnum(static_cast<unsigned char>(c))) id += char(std::tolower(static_cast<unsigned char>(c)));
          else if (!id.empty() && id.back() != '-') id += '-';
        while (!id.empty() && id.back() == '-') id.pop_back();
        out.push_back({id, title, {}});
      }
      out.back().text += text.substr(at, std::min(end + 1, text.size()) - at);
      at = end + 1;
    }
    return out;
  }();
  return sections;
}

std::string section_ids() {
  std::string out;
  for (const auto& s : guide_sections()) out += (out.empty() ? "" : ", ") + s.id;
  return out;
}
}  // namespace

json guide_index() {
  json sections = json::array();
  for (const auto& s : guide_sections())
    if (s.id != "overview") sections.push_back({{"id", s.id}, {"title", s.title}, {"bytes", s.text.size()}});
  return {{"sections", sections}, {"overview", guide_sections().front().text}, {"total_bytes", guide().size()},
          {"read", "live_diagnostics guide_section=<id> (or resources/read opad://guide/agent#<id>) returns one section; "
                   "guide_section=\"all\" or resources/read opad://guide/agent the whole guide."}};
}

json guide_section(const std::string& id) {
  if (id == "all") return {{"id", "all"}, {"title", "OPAD agent guide"}, {"text", guide()}};
  for (const auto& s : guide_sections())
    if (s.id == id) return {{"id", s.id}, {"title", s.title}, {"text", s.text}};
  throw Error("Unknown guide section " + id + "; the sections are " + section_ids() + " (or all).");
}

json resources() {
  json list = json::array({{{"uri", "opad://guide/agent"}, {"name", "agent-guide"}, {"title", "OPAD agent guide"},
    {"description", "Units and expressions, identifiers and body_ids per feature kind, base-plane frames, sketch geometry, profiles, references, feature conventions, new body names and batch references. Each section is also opad://guide/agent#<id>."},
    {"mimeType", "text/markdown"}, {"size", guide().size()}}});
  for (const auto& s : guide_sections())
    list.push_back({{"uri", "opad://guide/agent#" + s.id}, {"name", "agent-guide-" + s.id}, {"title", "OPAD agent guide: " + s.title},
                    {"mimeType", "text/markdown"}, {"size", s.text.size()}});
  return {{"resources", list}};
}

json read_resource(const std::string& uri) {
  const std::string base = "opad://guide/agent";
  if (uri == base) return {{"contents", json::array({{{"uri", uri}, {"mimeType", "text/markdown"}, {"text", guide()}}})}};
  if (uri.rfind(base + "#", 0) == 0) {
    try {
      return {{"contents", json::array({{{"uri", uri}, {"mimeType", "text/markdown"}, {"text", guide_section(uri.substr(base.size() + 1))["text"]}}})}};
    } catch (const Error& e) {
      throw Error("Unknown resource " + uri + ": " + e.what());
    }
  }
  throw Error("Unknown resource " + uri + "; resources/list names opad://guide/agent and its sections opad://guide/agent#<id>.");
}
}

namespace opad::commands {
void register_agent_commands(const std::function<void(const CommandInfo&, Handler)>& add) {
  auto bounded=[](json properties){properties["doc"]={{"type","string"}};properties["offset"]={{"type","integer"},{"minimum",0},{"default",0}};properties["limit"]={{"type","integer"},{"minimum",1},{"maximum",100},{"default",25}};return properties;};
  auto run=[](auto fn){return [fn](Document* doc,const json& args){if(!doc)throw Error("Pass a document or bind a live session");return fn(*doc,resolve(*doc),args);};};
  add({"context","Bounded document summary and pages of nodes, sketches, parameters, history and errors",bounded({{"section",{{"type","string"},{"enum",{"summary","nodes","sketches","features","parameters","errors","ai_agent_notes"}},{"default","summary"}}},{"filter",{{"type","string"}}}}),false},run(agent::context));
  add({"sketch_details","Sketch geometry, constraints, degrees of freedom, profiles and connected chains in bounded pages",bounded({{"sketch",{{"type","string"}}},{"section",{{"type","string"},{"enum",{"summary","points","entities","constraints","profiles","chain"}},{"default","summary"}}},{"entity",{{"type","integer"}}}}),false},run(agent::sketch_details));
  const json number={{"type","number"}},axis={{"type","string"},{"enum",{"x","y","z"}}};
  // Lengths may be expressions of the document's parameters ("height", "w / 2 + 1 mm"): a rule follows them.
  const json length={{"type",{"number","string"}}},area={{"type",{"number","string"}}};
  const json corner={{"type","array"},{"items",{{"type",{"number","string","null"}}}},{"minItems",3},{"maxItems",3}};
  json filters={{"type","object"},{"additionalProperties",false},{"properties",{
    {"curve",{{"type","string"},{"enum",{"line","circle","ellipse","hyperbola","parabola","bezier","bspline","offset","other"}}}},
    {"surface",{{"type","string"},{"enum",{"plane","cylinder","cone","sphere","torus","bezier","bspline","revolution","extrusion","offset","other"}}}},
    {"parallel_to",axis},{"normal",{{"type","string"},{"enum",{"+x","-x","+y","-y","+z","-z"}}}},
    {"radius_min",length},{"radius_max",length},{"length_min",length},{"length_max",length},{"area_min",area},{"area_max",area},
    {"at_plane",{{"type","object"},{"additionalProperties",false},{"properties",{{"axis",axis},{"value",length}}},{"required",{"axis","value"}}}},
    {"bounds",{{"type","object"},{"additionalProperties",false},{"properties",{{"min",corner},{"max",corner}}},{"required",{"min","max"}}}},
    {"bounds_mode",{{"type","string"},{"enum",{"inside","intersects","outside"}},{"default","inside"}}},
    {"loop",{{"type","string"},{"enum",{"inner","outer"}}}},
    {"of_face",{{"type",{"integer","object"}},{"description","Edges of these faces (index or face filters); loop is then theirs"}}}
  }}};
  filters["properties"]["bounds_mode"]["enum"].push_back("not_inside");
  add({"query_entities","Paged geometric selection with evidence and current reference tokens. Filters are ANDed in world mm. at_plane selects entities whose entire bounding box lies on an axis-aligned plane; parallel_to matches straight edges; bounds requires full containment (bounds_mode: intersects, outside = wholly out, not_inside = partly out; null = open side); loop inner: edges on a hole of a face; of_face + loop outer: a face's outer edges. detail compact: ref and a few numbers per item. Lengths may be parameter expressions. unique ambiguity mode never silently chooses among matches. Rerun after regeneration.",bounded({
    {"body",{{"type","string"}}},{"kind",{{"type","string"},{"enum",{"edge","face","vertex"}},{"default","edge"}}},{"filters",filters},
    {"ambiguity",{{"type","string"},{"enum",{"all","unique"}},{"default","all"}}},{"tolerance_mm",{{"type","number"},{"minimum",1e-7},{"maximum",1},{"default",1e-5}}},
    {"detail",{{"type","string"},{"enum",{"full","compact"}},{"default","full"}}}
  }),false},run([](const Document& d,const Scene& s,const json& a){return agent::query_entities(d,s,a);}));
  add({"entity_details","Exact geometry and paged adjacency with a checked reference token",bounded({{"ref",{{"type",{"string","object"}}}},{"feature",{{"type","string"}}}}),false},run([](const Document& d,const Scene& s,const json& a){return agent::entity_details(d,s,a);}));
  add({"resolve_reference","Check a reference token, optionally remap only a unique proven geometric match",{{"doc",{{"type","string"}}},{"reference",{{"type","object"},{"required",{"document","ref"}}}},{"remap",{{"type","boolean"},{"default",false}}}},false},run([](const Document& d,const Scene& s,const json& a){return agent::resolve_reference(d,s,a.at("reference"),a.value("remap",false));}));
  add({"validate","Exact solid counts, volumes, areas and kernel validity in bounded pages. checks adds interference (overlapping pairs with their overlap volume and box; with clearance_mm, pairs closer than that; ignore lists pairs meant to overlap; against: only pairs with one side in these, e.g. a board) and print (overhangs past overhang_deg against build_direction, walls thinner than min_wall_mm, build-plate contact, thin features)",
    bounded({{"select",{{"type","array"},{"items",{{"type","string"}}}}},{"checks",{{"type","array"},{"items",{{"type","string"},{"enum",{"solid","interference","print"}}}},{"default",{"solid"}}}},
      {"clearance_mm",{{"type","number"},{"minimum",0}}},{"against",{{"type","array"},{"items",{{"type","string"}}}}},{"ignore",{{"type","array"},{"items",{{"type","array"},{"items",{{"type","string"}}},{"minItems",2},{"maxItems",2}}}}},
      {"max_pairs",{{"type","integer"},{"minimum",1}}},{"build_direction",{{"anyOf",{{{"type","string"},{"enum",{"+x","-x","+y","-y","+z","-z"}}},{{"type","array"},{"items",{{"type","number"}}},{"minItems",3},{"maxItems",3}}}}}},
      {"overhang_deg",{{"type","number"},{"minimum",0},{"maximum",89}}},{"min_wall_mm",{{"type","number"},{"minimum",0}}}}),false},run([](const Document& d,const Scene& s,const json& a){return agent::validate_design(d,s,a);}));
  // mcp-eval 2026-10-06: an enclosure against a board assembly, body or component on either side, with the overlap volumes.
  json group=json::object();
  group["anyOf"]=json::array({{{"type","string"}},{{"type","array"},{"items",{{"type","string"}}},{"minItems",1},{"maxItems",1000}}});
  group["description"]="Body or component ids; a component stands for all its bodies.";
  add({"clearance","Read-only clearance between two groups (a, b): the smallest distance (min_distance_mm, closest pair and points) and, worst first and paged, the pairs across that intersect (overlap volume and box), touch (0 mm, no volume) or come closer than clearance_mm; status intersecting|touching|too_close|clear. Bodies of linked files not loaded are listed in not_loaded.",
    bounded({{"a",group},{"b",group},{"clearance_mm",{{"type","number"},{"minimum",0},{"default",0}}}}),false},run([](const Document& d,const Scene& s,const json& a){return check_clearance(d,s,a);}));
  // A scan against the CAD rebuilt from it, a printed part against its design, two revisions (deviation.hpp; the guide's
  // "Checking the result" says the rest, the schema stays short: tools/list is measured in test_agent).
  const json region={{"type",{"array","object"}},{"description","Faces of from (\"<body>/face/<n>\") or a world box {min, max}"}};
  add({"deviation","Read-only: signed mm from sampled points of from (scan or solid) to the nearest point of to (+ outside = material added, - inside = missing): stats, histogram, clustered worst spots, sampling. both_ways adds reverse; max_distance ignores far points; sample caps points; align best-fits from first and reports the motion without moving it.",
    {{"doc",{{"type","string"}}},{"from",group},{"to",group},{"tolerance",{{"type","number"},{"minimum",0},{"default",0.1}}},{"both_ways",{{"type","boolean"}}},
     {"max_distance",{{"type","number"},{"minimum",0}}},{"region",region},{"sample",{{"type","integer"},{"minimum",100},{"default",500000}}},{"worst",{{"type","integer"},{"minimum",0},{"default",8}}},
     {"bins",{{"type","integer"},{"minimum",2}}},{"range",{{"type","number"},{"minimum",0}}},{"align",{{"type","boolean"}}},{"exact",{{"type","boolean"}}}},false},
    run([](const Document& d,const Scene& s,const json& a){return deviation::command(d,s,a);}));
  // Mesh bodies for printing (opad/mesh_edit.hpp): what keeps each from printing; the fixes are features (mesh_repair ...).
  add({"mesh_check","Read-only printability of mesh bodies (default: every mesh): per body open edges, holes, non-manifold and flipped edges, degenerate and duplicate triangles, self-intersections (up to limit), shells, volume, closed, printable. Fix: feature mesh_repair.",
    {{"doc",{{"type","string"}}},{"bodies",group},{"self_intersections",{{"type","boolean"},{"default",true}}},{"limit",{{"type","integer"},{"minimum",1},{"default",1000}}}},false},
    run([](const Document& d,const Scene& s,const json& a){return meshops::check_command(d,s,a);}));
  // Fitted references (design/fit_refs.cpp): what a scan has instead of exact faces and edges, fitted on the worker that
  // runs the command, so an agent needs no offline maths to align a mesh.
  add({"fit_reference","Fit a plane, line or axis to a mesh body (a scan or STL has no exact face or edge) or to points. ref {fit: {body, seed (triangle index as in body/face/N), tolerance (deg)} | {body, triangles: [N | [first, last]]} | {points: [[x,y,z] | vertex refs]} | {of: intersection, planes: [p, p]}; of: plane, normal, cylinder, wall, line, auto, scan_axes}; as plane|axis. Returns the ref with its result (pass it to plane/axis inputs as it is: no refit), world (now, mm) and quality (rms_mm, used/total, grade good|fair|poor: poor = not that shape, e.g. a curved region as a plane).",
    {{"doc",{{"type","string"}}},{"ref",{{"type","object"},{"required",{"fit"}}}},{"as",{{"type","string"},{"enum",{"plane","axis"}},{"default","plane"}}}},false},
    run([](const Document& d,const Scene& s,const json& a){return design::fit_reference(d,s,a.at("ref"),a.value("as",std::string("plane")));}));
  add({"scan_axes","Candidates for standing a mesh or point cloud (a scan) on the main axes: bases (method flats: from the normals; plane: the dominant plane by position; pca: principal directions) with quality, outline (size_mm, turn_deg) and X turns (x outline: the outline rectangle's long side; walls). align_inputs stands it on XY with base 0, turn 0, centred; change from_plane.fit.base / turn, flip to turn it over.",
    {{"doc",{{"type","string"}}},{"body",{{"type","string"}}},{"x",{{"type","string"},{"enum",{"outline","walls"}},{"default","outline"}}}},false},
    run([](const Document& d,const Scene& s,const json& a){return design::scan_axes_report(d,s,a.at("body").get<std::string>(),{},a.value("x",std::string("outline")));}));
  add({"feature_schema","Input schema, defaults and an example for one supported feature kind",{{"kind",{{"type","string"}}}},false},[](Document*,const json& a){
    const auto kind=a.at("kind").get<std::string>();const auto schema=agent::feature_schema(kind);json example=json::object();
    for(const auto& input:design::feature_spec(kind)->inputs){
      if(!design::input_active(input,example))continue;
      if(!input.def.is_null()){example[input.name]=input.def;continue;}
      if(input.optional)continue;
      if(input.type=="profiles")example[input.name]=json::array({{{"sketch","<sketch-id from context>"},{"at",{5,5}}}});
      else if(input.type=="axis")example[input.name]={{"base","z"}};
      else if(input.type=="plane")example[input.name]={{"base","xy"}};
      else if(input.type=="path")example[input.name]={{"sketch","<sketch-id from context>"}};
      else if(input.type=="points")example[input.name]=json::array({{{"sketch","<sketch-id from context>"},{"point",1}}});
      else if(input.type=="region")example[input.name]={{"body","<cloud-id from context>"},{"kind","region"},{"vertices",json::array({json::array({0,99})})}};  // the cloud command's region action gives one
      else example[input.name]=json::array({{{"body","<body-id from context>"},{"kind",input.type=="faces"?"face":input.type=="edges"?"edge":"body"},{"index",0}}});
      if(example[input.name].is_array())while(example[input.name].size()<size_t(input.min_count))example[input.name].push_back(example[input.name].front());
    }
    return json{{"kind",kind},{"inputSchema",schema},{"example",{{"tool","feature"},{"arguments",{{"kind",kind},{"inputs",example}}}}},{"reference_help","Replace placeholders with current context IDs. Request sketch_details profiles for a valid at/boundary; entity_details provides face/edge tokens. Headless calls also require doc."}};
  });
  json editInputs={{"type","object"},{"additionalProperties",false},{"properties",json::object()}};
  for(const char* key:{"distance","x","y","cx","cy","angle","scale","tolerance","first","second"})editInputs["properties"][key]={{"type",{"number","string"}}};
  editInputs["properties"]["round"]={{"type","boolean"},{"default",true}};
  editInputs["properties"]["boundary"]={{"type","integer"},{"minimum",1}};
  editInputs["properties"]["at"]={{"type","array"},{"items",{{"type","number"}}},{"minItems",2},{"maxItems",2}};
  editInputs["properties"]["source"]={{"type","object"}};editInputs["properties"]["linked"]={{"type","boolean"},{"default",true}};editInputs["properties"]["relation"]={{"type","boolean"},{"default",true}};
  editInputs["properties"]["axis"]={{"type","integer"},{"minimum",1}};editInputs["properties"]["result"]={{"type","string"},{"enum",{"copy","symmetric","flip"}},{"default","copy"}};
  add({"sketch_tool","Modify sketch geometry with the desktop's offset (held by an editable offset dimension), transform, repair and chain algorithms. Coordinates are local mm; angle inputs accept degree expressions. project: inputs.source ({asset,kicad,node} of a KiCad board, a reference, {sketch}) as linked curves. mirror: about inputs.axis (a line id), else through cx,cy at half of angle; result copy, symmetric (held by constraints) or flip (moves the originals).",
    {{"doc",{{"type","string"}}},{"target",{{"type","string"}}},{"tool",{{"type","string"},{"enum",{"offset","move","copy","rotate","scale","mirror","split","extend","heal","break_intersections","chamfer","delete","project"}}}},
     {"entities",{{"type","array"},{"items",{{"type","integer"},{"minimum",1}}},{"maxItems",10000}}},{"chain",{{"type","boolean"},{"default",false}}},{"inputs",editInputs},{"by",{{"type","string"}}}},true},
    [](Document* doc,const json& a){
      if(!doc)throw Error("Pass a document or bind a live session");
      const auto scene=resolve(*doc);const auto target=a.at("target").get<std::string>();const auto* item=scene.sketch(target);if(!item)throw Error("Sketch no longer exists. Request context section sketches.");
      auto sk=design::Sketch::from_json(item->geometry);auto ids=a.value("entities",std::vector<int>{});
      for(int id:ids)if(!sk.entity(id)&&!sk.point(id)&&!sk.constraint(id))throw Error("Unknown sketch entity ID: "+std::to_string(id));
      if(a.value("chain",false))ids=design::connected_entities(sk,ids);
      const design::ParamTable parameters=design::scene_parameters(scene,target);  // earlier sketches' dimensions too
      const auto tool=a.at("tool").get<std::string>();const auto inputs=a.value("inputs",json::object());
      auto length=[&](const char* key,double fallback){return design::eval_input(parameters,inputs.value(key,json(fallback)),design::Dim::Length);};
      auto single=[&]{if(ids.size()!=1)throw Error(tool+": select exactly one entity or point");return ids.front();};
      if(tool=="offset"){  // held by an offset relationship unless inputs.relation is false: its distance (d<id>) edits later
        const double distance=length("distance",5);const bool round=inputs.value("round",true);
        const std::string expr=inputs.contains("distance")&&inputs["distance"].is_string()?inputs["distance"].get<std::string>():std::string();
        const auto groups=design::offset_groups(sk,ids);  // each chain of the selection offset on its own, as the desktop does
        if(groups.empty())throw Error("select a connected curve chain first");
        for(const auto& g:groups)if(inputs.value("relation",true))design::offset_relationship(sk,g.ids,distance,round,expr);else design::offset_entities(sk,g.ids,distance,round);
      }
      else if(tool=="mirror"){  // a plain copy unless inputs.result says symmetric or flip, as the desktop's Mirror offers
        design::SketchTransform transform;transform.cx=length("cx",0);transform.cy=length("cy",0);transform.angle=design::eval_input(parameters,inputs.value("angle",json(0)),design::Dim::Angle);
        const auto result=inputs.value("result",std::string("copy"));
        if(result!="copy" && result!="symmetric" && result!="flip")throw Error("mirror: inputs.result is copy, symmetric or flip");
        design::mirror_entities(sk,ids,inputs.value("axis",0),transform,result=="flip"?design::MirrorResult::Flip:result=="symmetric"?design::MirrorResult::Symmetric:design::MirrorResult::Copy);
      }
      else if(tool=="move" || tool=="copy" || tool=="rotate" || tool=="scale") {
        design::SketchTransform transform;transform.x=length("x",0);transform.y=length("y",0);transform.cx=length("cx",0);transform.cy=length("cy",0);
        transform.angle=design::eval_input(parameters,inputs.value("angle",json(0)),design::Dim::Angle);transform.scale=design::eval_input(parameters,inputs.value("scale",json(1)),design::Dim::None);
        design::transform_entities(sk,ids,transform,tool=="copy");
      }else if(tool=="heal"){const auto tolerance=length("tolerance",.01);design::heal_endpoints(sk,tolerance);design::heal_to_curves(sk,tolerance);}
      else if(tool=="split" || tool=="extend") {const auto at=inputs.at("at").get<std::array<double,2>>();if(tool=="split")design::split_entity(sk,single(),at[0],at[1]);else design::extend_entity(sk,single(),inputs.at("boundary").get<int>(),at[0],at[1]);}
      else if(tool=="break_intersections")design::break_intersections(sk,ids);
      else if(tool=="chamfer")design::chamfer_corner(sk,single(),length("first",1),length("second",1));
      else if(tool=="delete")for(int id:ids)sk.remove(id);
      else if(tool=="project"){  // UI-134: a board's outline, holes or parts by node, kept by a sync, as the desktop projects them
        const auto source=inputs.value("source",json());if(!source.is_object())throw Error("project: inputs.source names the geometry to project");
        design::append_reference(sk,design::derive_sketch(*doc,scene,item->frame,source,"project"),source,"project",inputs.value("linked",true));
      }
      else throw Error("Unsupported sketch tool: "+tool);
      sk.validate();auto out=design::apply_ops(*doc,{design::make_edit_op(target,{{"geometry_delta",design::sketch_delta(item->geometry,sk.to_json())}})},a.value("by",""));
      if(json names=design::sketch_dimension_names(*doc,target);!names.empty())out["dimension_names"]=std::move(names);
      return out;
    });
}
}
