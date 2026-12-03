#include "opad/agent.hpp"
#include "opad/design/feature.hpp"
#include "opad/design/sketch_shapes.hpp"
#include <algorithm>
#include <cmath>
#include <map>
#include <set>

namespace opad::agent {
namespace {
json type(const char* name){return {{"type",name}};}
json array(json items,int minimum=0,int maximum=0){json out={{"type","array"},{"items",std::move(items)}};if(minimum)out["minItems"]=minimum;if(maximum)out["maxItems"]=maximum;return out;}
json object(json properties,json required=json::array(),bool extra=false){
  if(required.is_null())required=json::array();
  if(properties.is_null())properties=json::object();
  return {{"type","object"},{"properties",std::move(properties)},{"required",std::move(required)},{"additionalProperties",extra}};
}
json choice(json choices){return {{"type","string"},{"enum",std::move(choices)}};}
json vector(int n){return array(type("number"),n,n);}
json expression(const std::string& units={}) {
  json out={{"type",{"number","string"}},{"description","A numeric value or named-parameter expression. Lengths use mm internally, angles use degrees in expressions."}};
  if(!units.empty())out["x-units"]=units;return out;
}
json ref() {
  auto value=object({{"body",type("string")},{"kind",choice({"body","face","edge","vertex","center","point"})},{"index",{{"type","integer"},{"minimum",0}}},{"point",vector(3)},{"hint",type("object")},
    {"select",type("object")},{"expect",{{"type","integer"},{"minimum",1}}},{"ambiguity",choice({"all","unique"})},{"tolerance_mm",type("number")}}, {},false);
  value["anyOf"]={{{"required",{"body"}}},{{"required",{"point"}}}};
  return {{"anyOf",{type("string"),value}},{"description","Body UUID or body/face/N, body/edge/N, body/vertex/N (zero-based); structured {body,kind,index,hint}; or a rule {body,kind,select,expect?,ambiguity?} that picks every face/edge/vertex of the body matching the query_entities filters in select (curve, surface, radius_min, radius_max, parallel_to, normal, at_plane, bounds) when the feature is computed, and fails when the count is not expect. Use references from the current document revision."}};
}
// A fitted reference (design/fit_refs.cpp): its fields are fit_reference's to describe (this schema is in every plane
// and axis input of every feature kind).
json fit_ref(bool){return type("object");}
json plane() {
  auto frame=object({{"origin",vector(3)},{"x",vector(3)},{"y",vector(3)}},{"origin","x","y"});
  auto p=object({{"base",choice({"xy","xz","yz"})},{"face",ref()},{"feature",type("string")},{"frame",frame},{"origin",vector(3)},{"normal",vector(3)},{"x",vector(3)},
    {"fit",fit_ref(false)},{"result",type("object")}},{},false);
  p["anyOf"]={{{"required",{"base"}}},{{"required",{"face"}}},{{"required",{"feature"}}},{{"required",{"frame"}}},{{"required",{"origin","normal"}}},{{"required",{"fit"}}}};
  p["description"]="A base plane, a planar face, a construction plane feature, origin + normal [x,y,z] (x optional: world X laid onto the plane, or world Y when X is the normal), or {fit, result?}: fitted on a mesh or to points (see fit_reference). The resolved frame is returned and stored.";
  return p;
}
json sketch_geometry() {
  // One id space for points, entities, constraints, images and patterns (mcp-eval 2026-10-06: only the refusal said so).
  auto id=json{{"type","integer"},{"minimum",1},{"description","Unique across all of the sketch's items (one id space)."}};
  auto point=object({{"id",id},{"x",type("number")},{"y",type("number")},{"fixed",type("boolean")}},{"x","y"});
  auto entity=object({{"id",id},{"type",choice({"point","line","circle","arc","ellipse","spline"})},{"p",array(id,1)},{"r",{{"type","number"},{"exclusiveMinimum",0}}},
    {"construction",type("boolean")},{"fixed",type("boolean")},{"degree",type("integer")},{"knots",array(type("number"))},{"multiplicities",array(type("integer"))},
    {"weights",array(type("number"))},{"periodic",type("boolean")},{"start_tangent",vector(2)},{"end_tangent",vector(2)},{"source",type("object")},
    {"equation",object({{"x",type("string")},{"y",type("string")},{"t0",{{"type",{"string","number"}}}},{"t1",{{"type",{"string","number"}}}},{"tolerance",type("number")},{"min_points",type("integer")}},{"x","y"})}},{"type"});
  entity["description"]="p contains stable point IDs: line [start,end], circle [center] plus r, arc [center,start,end] counterclockwise, spline fit points (control poles when degree is given; knots, multiplicities and weights are then optional: uniform, clamped or periodic, weights 1). A fit spline is closed and smooth through its seam with periodic, a repeated first id, or a last point on the first; start_tangent/end_tangent [dx,dy] set an open one's end directions. A spline with equation {x, y (expressions in t and parameters), t0, t1, tolerance mm} is sampled when the sketch is computed; its p may be left out. Coordinates are local to the sketch frame, in mm.";
  auto constraint=object({{"id",id},{"type",choice({"coincident","horizontal","vertical","parallel","perpendicular","collinear","tangent","equal","concentric","midpoint","symmetric","fix","smooth","curvature","distance","hdistance","vdistance","radius","diameter","angle","arc_length","major_radius","minor_radius"})},
    {"refs",array(id,1)},{"anchors",array(id)},{"value",type("number")},{"expr",type("string")},{"reference",type("boolean")},{"signed",type("boolean")},{"pos",vector(2)}},{"type","refs"});
  constraint["description"]="refs are point/entity IDs in this sketch. Dimensions require value (numeric initial value) and optionally expr (e.g. width or thickness/2). hdistance/vdistance: [point, point] is the size of the difference, or with signed: true the signed q - p; [point] is its coordinate from the sketch origin, signed. An ellipse takes major_radius (centre to the end of its major axis) and minor_radius (its r), not radius or diameter.";
  json kinds=json::array();for(const auto& k:design::sketch_shape_kinds())kinds.push_back(k);
  auto shape=object({{"kind",choice(kinds)},{"picks",array(array({{"type",{"number","string"}}},2,2))},{"options",type("object")},{"first_id",id}},{"kind"});
  shape["description"]="Expanded into ordinary points, entities and constraints (the result's id_map lists them per shape). picks are [u,v] in sketch mm, numbers or parameter expressions (as are length options), evaluated once. point [p]; line [a,b]; circle [centre] + options.radius|diameter; rect2 [corner,corner]; rect_center [centre,corner]; rect3 [a,b,height point]; rounded_rect [corner,corner] + options.radius (options.center: [centre,corner]); arc3 [start,middle,end]; arc_radius [start,end] + options.radius, direction ccw|cw, large; slot [centre,centre] + options.width; path [points...] + options.closed (default true), fillet (radius at every straight corner), fillets [per point], segments [per segment: line|tangent|tangent_next|signed radius]; offset + options.shape (index of an earlier shape) or entity|entities, distance (+ outward, - inward), round; text [baseline start] + options.text, height, style outline|stroke, weight, align left|center|right. first_id: this shape's ids run consecutively from it.";
  auto out=object({{"points",array(point)},{"entities",array(entity)},{"constraints",array(constraint)},{"shapes",array(shape)},{"images",array(type("object"))},{"patterns",array(type("object"))},{"id_watermark",type("integer")}});
  out["description"]="Every id is unique across the whole sketch: points, entities, constraints, images and patterns share one id space, so point 1 and entity 1 collide (number them e.g. points 1-99, entities 100-199, constraints 200+). An item without an id gets the next free one. shapes are added after the listed items.";
  return out;
}
json input_schema(const design::InputSpec& in) {
  json out;
  if(in.type=="length" || in.type=="angle" || in.type=="number" || in.type=="count")out=expression(in.type=="length"?"mm":in.type=="angle"?"deg":"");
  else if(in.type=="bool")out=type("boolean");
  else if(in.type=="choice")out=choice(in.choices);
  else if(in.type=="text")out=type("string");
  else if(in.type=="names"){  // words swapped in names (a mirror's copies)
    out={{"anyOf",{type("string"),{{"type","object"},{"additionalProperties",type("string")}}}}};
    out["description"]="Whole words swapped in copy names: \"R=L, Right=Left\" or {\"R\":\"L\"}; also picks the sibling component so named.";}
  else if(in.type=="plane")out=plane();
  else if(in.type=="region"){  // a region of a point cloud's points (opad/point_cloud.hpp)
    out=object({{"body",type("string")},{"kind",choice({"region"})},{"vertices",array({{"anyOf",{type("integer"),array(type("integer"),2,2)}}},1)},{"count",type("integer")}},{"body","vertices"});
    out["description"]="Points of a cloud body by ordinal: {\"body\": <cloud>, \"kind\": \"region\", \"vertices\": [[first, last], ...]} (inclusive ranges), as the cloud command's region action returns.";}
  else if(in.type=="cloud_edit"){  // the changes of Edit point cloud (opad/cloud_edit.hpp): written by the app's mode
    out=object({{"base",type("integer")},{"moved",array({{"anyOf",{type("integer"),array(type("integer"),2,2)}}})},{"offsets",type("string")},{"deleted",array({{"anyOf",{type("integer"),array(type("integer"),2,2)}}})},{"added",type("object")},{"strokes",type("integer")}},{},false);
    out["description"]="Changes made by hand against the cloud as it was (base = its number of points): moved point ranges with their offsets (base64 float32 x y z each, the cloud's frame, mm), deleted ranges, added points {count, xyz, rgb?, normals?, scalar?} (base64) numbered after the cloud's. Made by the app's Edit point cloud mode; {} changes nothing.";}
  else if(in.type=="axis"){out=object({{"base",choice({"x","y","z"})},{"edge",ref()},{"face",ref()},{"sketch",type("string")},{"entity",type("integer")},{"feature",type("string")},{"direction",vector(3)},{"origin",vector(3)},{"fit",fit_ref(true)},{"result",type("object")}},{},false);
    out["description"]="A base axis; a straight or circular edge (its line or centre axis); a face (a cylinder's, cone's or torus's axis, or a planar face's normal); a sketch line {sketch, entity}; a construction axis feature; written out {direction: [x,y,z], origin?: [x,y,z]}; or {fit, result?}: fitted on a mesh or to points (see fit_reference).";}
  else if(in.type=="path")out={{"anyOf",{object({{"sketch",type("string")},{"entities",array(type("integer"))}},{"sketch"}),object({{"edges",array(ref(),1)}},{"edges"}),array(ref(),1)}}};
  else if(in.type=="profiles")out=array({{"anyOf",{ref(),object({{"sketch",type("string")},{"at",vector(2)},{"boundary",array(type("integer"))},{"all",type("boolean")}},{"sketch"})}}},in.min_count,in.max_count);
  else if(in.type=="points"){  // a vertex, a sketch point, or a point in space written out (gap log #14)
    out=array({{"anyOf",{ref(),object({{"sketch",type("string")},{"point",type("integer")}},{"sketch","point"}),object({{"point",vector(3)}},{"point"}),vector(3)}}},in.min_count,in.max_count);
    out["description"]="Vertices (\"<body>/vertex/N\"), sketch points {sketch, point}, or points in space: \"point/x,y,z\", {\"point\": [x, y, z]} or [x, y, z] (mm).";}
  else if(in.planes){  // To face: a face, a vertex or sketch point (the plane through it parallel to the profile), or a plane
    out=array({{"anyOf",{ref(),plane(),object({{"sketch",type("string")},{"point",type("integer")}},{"sketch","point"})}}},in.min_count,in.max_count);
    out["description"]="A face (\"<body>/face/N\"; curved too), a vertex (\"<body>/vertex/N\") or a sketch point {sketch, point} (the plane through it parallel to the profile), or a plane: {base}, {feature} (a construction plane), {face} or {origin, normal}.";}
  else if(in.faces){  // fillet and chamfer: a face stands for its sharp edges
    out=array(ref(),in.min_count,in.max_count);
    out["description"]="Edges (\"<body>/edge/N\") or faces (\"<body>/face/N\"): a face stands for all of its sharp edges (not seams, nor edges where it meets its neighbour tangentially); an edge given twice or shared by two faces counts once.";}
  else out=array(ref(),in.min_count,in.max_count);
  out["title"]=in.label;
  if(!in.def.is_null())out["default"]=in.def;
  if(!in.show_if.empty())out["x-active-when"]=in.show_if;  // "a=x,b=y|z": all of them
  if(!in.pairs_with.empty())out["description"]=out.value("description",std::string())+" Paired by position with "+in.pairs_with+
    ": item i and its item i are one pair (as many items in both; three pairs or more).";
  return out;
}
json inferred(const std::string& description) {
  const auto prefix=description.substr(0,description.find(" - "));
  json out;
  if(prefix=="bool")out=type("boolean");
  else if(prefix=="int")out=type("integer");
  else if(prefix.starts_with("number"))out=type("number");
  else if(prefix=="string|array" || prefix=="array|csv")out={{"anyOf",{type("string"),array(type("string"))}}};
  else if(prefix=="uuid|null")out={{"type",{"string","null"}}};
  else if(prefix.starts_with("[16]"))out=vector(16);
  else if(prefix.starts_with("["))out=vector(3);
  else if(prefix.starts_with("array"))out=array(type("object"));
  else if(prefix.starts_with("object"))out=type("object");
  else if(prefix.find('|')!=std::string::npos) {
    json values=json::array();size_t start=0;
    do{auto end=prefix.find('|',start);values.push_back(prefix.substr(start,end==std::string::npos?end:end-start));if(end==std::string::npos)break;start=end+1;}while(true);
    out=choice(values);
  } else out=type("string");
  out["description"]=description;return out;
}
}

json feature_schema(const std::string& kind) {
  const auto* spec=design::feature_spec(kind);if(!spec)throw Error("Unsupported feature kind: "+kind+". Request feature_kinds.");
  auto out=object(json::object());
  for(const auto& input:spec->inputs){out["properties"][input.name]=input_schema(input);
    if(!input.optional && input.def.is_null() && input.show_if.empty())out["required"].push_back(input.name);
    if(!input.optional && input.def.is_null() && !input.show_if.empty()){
      // "a=x,b=y|z": required when every condition holds
      json properties=json::object(),keys=json::array();size_t from=0;
      while(true){
        const auto comma=input.show_if.find(',',from);const auto condition=input.show_if.substr(from,comma==std::string::npos?comma:comma-from);
        const auto equal=condition.find('=');const auto key=condition.substr(0,equal),choices=condition.substr(equal+1);json values=json::array();size_t start=0;
        do{const auto end=choices.find('|',start);const auto value=choices.substr(start,end==std::string::npos?end:end-start);values.push_back(value=="true"?json(true):value=="false"?json(false):json(value));if(end==std::string::npos)break;start=end+1;}while(true);
        properties[key]={{"enum",values}};keys.push_back(key);
        if(comma==std::string::npos)break;from=comma+1;
      }
      if(!out.contains("allOf"))out["allOf"]=json::array();
      out["allOf"].push_back({{"if",{{"properties",properties},{"required",keys}}},{"then",{{"required",{input.name}}}}});
    }
  }
  out["description"]=spec->hint;return out;
}
json command_schema(const commands::CommandInfo& command,bool live) {
  json properties=json::object(),required=json::array();
  for(const auto& [key,value]:command.args.items())properties[key]=value.is_object()?value:inferred(value.get<std::string>());
  const auto& name=command.name;
  if(name=="drawing_to_sketch")properties["doc"]=type("string");
  if(properties.contains("doc")){if(live)properties.erase("doc");else required.push_back("doc");}
  if(command.mutates)properties["save"]={{"type","boolean"},{"default",true}};
  const std::map<std::string,std::vector<std::string>> needed={
    {"properties",{"node"}},{"import",{"file"}},{"export",{"format","out"}},{"render",{"out"}},{"diff",{"b"}},
    {"annotate",{"anchor","text"}},{"delete_annotation",{"target"}},{"delete",{"target"}},{"rename",{"name"}},{"transform",{"target","matrix"}},{"section",{"origin","normal"}},{"view",{"camera"}},{"param",{"name"}},{"param_delete",{"name"}},
    {"sketch_edit",{"target"}},{"align_sketch",{"target","inputs"}},{"feature",{"kind"}},{"feature_edit",{"target"}},{"drawing_to_sketch",{"layers"}},{"mesh_to_solid",{"body"}},
    {"query_entities",{"body"}},{"clearance",{"a","b"}},{"deviation",{"from","to"}},{"feature_schema",{"kind"}},{"sketch_details",{"sketch"}},{"resolve_reference",{"reference"}},{"fit_reference",{"ref"}},{"scan_axes",{"body"}},{"sketch_tool",{"target","tool"}},
    {"sheet_view",{"sheet"}},{"sheet_item",{"sheet"}},{"sheet_edit",{"target","set"}},{"part_properties",{"set"}},{"related",{"refs"}}
  };
  if(auto it=needed.find(name);it!=needed.end())for(const auto& key:it->second)required.push_back(key);
  if(properties.contains("ref"))properties["ref"]=ref();
  if(properties.contains("refs"))properties["refs"]=array(ref(),1,100);
  if(name=="measure"){  // several measurements in one call (gap log #4)
    properties["kind"]=choice({"distance","angle","radius","diameter","bbox","area","length"});
    properties["mode"]=choice({"min","center","max"});
    properties["mode"]["description"]="distance only: the shortest (default), between the centres, or the largest";
    properties["at"]=vector(3);
    properties["at"]["description"]="area: where one drawing object was clicked; its cell is measured on that part of it";
    properties["queries"]=array(object({{"kind",choice({"distance","angle","radius","diameter","bbox","area","length"})},{"refs",array(ref(),1,100)},
                                        {"mode",choice({"min","center","max"})},{"at",vector(3)}},{"refs"}),1,200);
    properties["queries"]["description"]="Several measurements, answered in order as results; a failed one carries error. Instead of kind and refs.";
  }
  if(properties.contains("anchor"))properties["anchor"]=ref();
  if(name=="annotate") {
    auto stroke=object({{"color",choice({"red","green","blue","white"})},{"width",{{"type","integer"},{"enum",{1,2,4,6,8}}}},{"points",array(vector(2),2,8192)}},{"color","width","points"});
    stroke["properties"]["plane"]=object({{"origin",vector(3)},{"x",vector(3)},{"y",vector(3)}},{"origin","x","y"});
    properties["drawing"]=object({{"plane",object({{"origin",vector(3)},{"x",vector(3)},{"y",vector(3)}},{"origin","x","y"})},{"strokes",array(stroke,1,128)}},{"plane","strokes"});
    properties["drawing"]["description"]="World frames: origin in mm, orthonormal x/y axes; each stroke may override plane for multi-plane 2.5D drawing. Otherwise it inherits drawing.plane. Stroke points [u,v] in plane mm. Width is in screen pixels (legacy 6 accepted). Maximum 8192 points total. This is review markup, not CAD sketch geometry.";
  }
  if(name=="annotations") {
    properties["offset"]={{"type","integer"},{"minimum",0},{"default",0}};
    properties["limit"]={{"type","integer"},{"minimum",1},{"maximum",100},{"default",25}};
  }
  if(properties.contains("select"))properties["select"]={{"anyOf",{type("string"),array(type("string"))}}};
  if(name=="sketch" || name=="sketch_edit"){
    properties["geometry"]=sketch_geometry();properties["plane"]=plane();
  }
  if(name=="feature") {
    json kinds=json::array();for(const auto& spec:design::feature_specs())kinds.push_back(spec.kind);
    properties["kind"]=choice(kinds);properties["inputs"]={{"type","object"},{"description","Request feature_schema for this kind before supplying inputs. Unknown input names are rejected."}};
  }
  if(name=="export"){properties["format"]=choice(commands::exporter_formats());
    // As validate print takes it (the print check's build_direction).
    properties["build_direction"]={{"anyOf",{{{"type","string"},{"enum",{"+x","-x","+y","-y","+z","-z"}}},{{"type","array"},{"items",{{"type","number"}}},{"minItems",3},{"maxItems",3}}}},
                                   {"description",command.args.at("build_direction")}};
    properties["bed_face"]={{"type",{"string","object"}},{"description",command.args.at("bed_face")}};}
  if(name.starts_with("sheet")){for(const char* key:{"at","place"})if(properties.contains(key)){auto d=properties[key]["description"];properties[key]=vector(2);properties[key]["description"]=d;}
    if(properties.contains("aspects"))properties["aspects"]=array(choice({"start","end","mid","center"}));
    if(name=="sheet_item")properties["refs"]={{"type","array"},{"items",{{"type",{"string","object"}}}},{"maxItems",2},{"description",command.args.at("refs")}};}
  if(name=="import_brep")properties["brep"]=type("string");
  if(name=="drawing_to_sketch")properties["layers"]=array(object({{"id",type("string")},{"construction",{{"type","boolean"},{"default",false}}}},{"id"}),1);
  if(name=="param")properties["expr"]={{"type","string"},{"description","A dimension expression such as 20 mm or width/2. Explicit units are recommended."}};
  if(name=="render" || name=="view")properties["camera"]=object({{"eye",vector(3)},{"target",vector(3)},{"up",vector(3)},
    {"projection",choice({"orthographic","perspective"})},{"scale",type("number")},{"fov_deg",type("number")},{"view",type("string")},{"absolute",type("boolean")}},{});
  if((name=="measure" || name=="render") && properties.contains("explode"))
    properties["explode"]={{"anyOf",{type("string"),type("object")}},{"description",command.args.at("explode")}};
  if(name=="explode"){
    properties["groups"]=array(array(type("string"),1));properties["groups"]["description"]=command.args.at("groups");
    properties["offsets"]={{"type","object"},{"additionalProperties",vector(3)},{"description",command.args.at("offsets")}};
    properties["levels"]["minimum"]=0;properties["t"]["minimum"]=0;properties["t"]["maximum"]=1;
  }
  if(name=="render"){
    properties["fit"]=type("boolean");properties["ignore_visibility"]=type("boolean");properties["supersample"]={{"type","integer"},{"minimum",1},{"maximum",4}};
    for(const char* key:{"width","height"})properties[key]={{"type","integer"},{"minimum",16},{"maximum",4096}};
    properties["cloud_color"]=choice({"own","height"});properties["cloud_color"]["description"]=command.args.at("cloud_color");
    properties["height_plane"]={{"type","object"},{"description",command.args.at("height_plane")}};
  }
  if(live)properties.erase("save");
  auto out=object(properties,required);
  if(name=="entity_details")out["anyOf"]={{{"required",{"ref"}}},{{"required",{"feature"}}}};
  if(name=="rename" || name=="appearance" || name=="reparent" || name=="part_properties"){
    auto targets=array(type("string"),1,1000);targets["description"]=command.args.at("targets");
    out["properties"]["targets"]=targets;out["anyOf"]={{{"required",{"target"}}},{{"required",{"targets"}}}};
    if(name=="part_properties")out["anyOf"].push_back({{"required",{"document"}}});
  }
  if(name=="inspect" || name=="append" || name=="import_brep"){
    const auto keys=name=="inspect"?std::vector<std::string>{"ref","refs"}:name=="append"?std::vector<std::string>{"op","ops"}:std::vector<std::string>{"brep","file"};
    out["anyOf"]=json::array();for(const auto& key:keys)out["anyOf"].push_back({{"required",{key}}});
  }
  return out;
}

void validate_input(const json& schema,const json& value,const std::string& path) {
  auto fail=[&](const std::string& why){throw Error(path+": "+why);};
  if(schema.contains("allOf"))for(const auto& rule:schema["allOf"])validate_input(rule,value,path);
  if(schema.contains("if")){bool applies=true;try{validate_input(schema["if"],value,path);}catch(const Error&){applies=false;}if(applies&&schema.contains("then"))validate_input(schema["then"],value,path);}
  if(schema.contains("anyOf")) {
    bool valid=false;for(const auto& option:schema["anyOf"])try{validate_input(option,value,path);valid=true;break;}catch(const Error&){}
    if(!valid)fail("does not match a supported input format (see the tool schema)");
  }
  if(schema.contains("type")) {
    const auto types=schema["type"].is_array()?schema["type"]:json::array({schema["type"]});bool match=false;
    for(const auto& t:types){const auto s=t.get<std::string>();match=match || (s=="object"&&value.is_object()) || (s=="array"&&value.is_array()) || (s=="string"&&value.is_string()) || (s=="number"&&value.is_number()) || (s=="integer"&&value.is_number_integer()) || (s=="boolean"&&value.is_boolean()) || (s=="null"&&value.is_null());}
    if(!match)fail("expected "+schema["type"].dump());
  }
  if(schema.contains("enum") && std::find(schema["enum"].begin(),schema["enum"].end(),value)==schema["enum"].end())fail("expected one of "+schema["enum"].dump());
  if(value.is_number()){
    const auto n=value.get<double>();if(!std::isfinite(n))fail("must be finite");
    if(schema.contains("minimum")&&n<schema["minimum"].get<double>())fail("below minimum");
    if(schema.contains("maximum")&&n>schema["maximum"].get<double>())fail("above maximum");
    if(schema.contains("exclusiveMinimum")&&n<=schema["exclusiveMinimum"].get<double>())fail("must be greater than "+schema["exclusiveMinimum"].dump());
  }
  if(value.is_array()){
    if(value.size()<schema.value("minItems",size_t(0)))fail("too few items");
    if(schema.contains("maxItems")&&value.size()>schema["maxItems"].get<size_t>())fail("too many items");
    if(schema.contains("items"))for(size_t i=0;i<value.size();++i)validate_input(schema["items"],value[i],path+"["+std::to_string(i)+"]");
  }
  if(value.is_string()){
    const auto length=value.get_ref<const std::string&>().size();
    if(schema.contains("minLength")&&length<schema["minLength"].get<size_t>())fail("string is too short");
    if(schema.contains("maxLength")&&length>schema["maxLength"].get<size_t>())fail("string is too long");
  }
  if(value.is_object()){
    for(const auto& key:schema.value("required",json::array()))if(!value.contains(key.get<std::string>()))fail("missing required field "+key.get<std::string>());
    const auto properties=schema.value("properties",json::object());
    for(const auto& [key,item]:value.items()){
      if(properties.contains(key))validate_input(properties.at(key),item,path+"."+key);
      else if(schema.contains("additionalProperties")&&schema["additionalProperties"]==false)fail("unknown field "+key);
      else if(schema.contains("additionalProperties")&&schema["additionalProperties"].is_object())validate_input(schema["additionalProperties"],item,path+"."+key);
    }
  }
}
}
