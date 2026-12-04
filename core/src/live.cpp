#include "opad/live.hpp"
#include <array>
#include <set>
namespace opad::agent {
namespace {
// Drawings are file-level for live agents, all of them alike (like project): the sheet commands' schemas would add a fifth to
// the live tool list (about 20 KB) that every session pays for; the CLI, Python and the headless MCP server have them.
// Linked assets, KiCad models and canvases are file-level too.
const std::set<std::string> excluded={"new","append","diff","cache","gc","optimize","mesh","render","project","sheet","sheet_view","sheet_item","sheet_edit","sheet_info",
                                      "part_properties","materials","bom","sheet_datum_dimensions","holes","sheet_balloons","sheet_issue",
                                      "kicad_models","kicad_sync_preview","asset","canvas"};
json object(json properties={},json required=json::array()) {
  if(properties.is_null())properties=json::object();
  return {{"type","object"},{"properties",properties},{"required",required},{"additionalProperties",false}};
}
json str(){return {{"type","string"},{"minLength",1},{"maxLength",200}};}
json revision(){return {{"type","integer"},{"minimum",0}};}
json brief_geometry(){return {{"type","object"},{"description","Sketch geometry as the sketch tool's schema gives it: points, entities, constraints and shapes; points, entities, constraints, images and patterns share one id space (point 1 and entity 1 collide); checked in full by the server."}};}
json verbosity(){return {{"type","string"},{"enum",{"full","compact"}},{"default","full"},{"description","compact: this command's own changes as counts (ids up to 20, else created_roots; a line per linked file), result lists over 20 as <key>_count, no signatures."}};}
}
bool live_mutation(const std::string& name) {
  if(name=="model_batch" || name=="save" || name=="open_document" || name=="new_document" || name=="transaction_begin" || name=="transaction_commit" || name=="preview_commit" || name=="undo" || name=="redo")return true;
  for(const auto& c:commands::list())if(c.name==name)return c.mutates || name=="export";
  return false;
}
bool live_mutation(const std::string& name,const json& args) {
  // A measurement only writes when pinned; otherwise it is a read and leaves the revision alone (gap log #4).
  if(name=="measure")return args.value("pin",false);
  if(name=="explode")return args.contains("name") || args.value("update",false);  // otherwise a read, like measure
  if(name=="joint_set")return !args.value("preview",false);
  return live_mutation(name);
}
json transaction_policy() {
  return {{"scope","connection"},{"disconnect","Uncommitted transactions and previews are discarded when this MCP connection closes."},
    {"expected_revision","Use base_revision for every staged command and commit; staging does not advance the live revision."},
    {"recovery","After reconnect, bind the same target and query request_status for any uncertain commit. Discarded transactions cannot resume: inspect current context, begin a new transaction and replan with new request IDs."}};
}
json live_read_defaults(const std::string& name, json args) {
  if (name != "features" && name != "ops") return args;
  if (!args.contains("limit")) args["limit"] = live_page_limit;
  if (!args.contains("detail")) args["detail"] = "compact";
  return args;
}
void add_guide(json& out, const json& args) {
  if (args.value("include_example", false)) out["guide"] = live_guide();
  if (args.value("include_guide", false)) out["agent_guide"] = guide_index();
  if (const auto id = args.value("guide_section", std::string()); !id.empty()) {
    try {
      out["agent_guide_section"] = guide_section(id);
    } catch (const std::exception& e) {
      json ids = json::array();
      const json index = guide_index();
      for (const auto& s : index["sections"]) ids.push_back(s["id"]);
      out["agent_guide_section"] = {{"error", e.what()}, {"sections", ids}};
    }
  }
}
json live_guide() {
  return {{"transactions",transaction_policy()},{"identifiers","result.feature_id identifies a history operation; result.body_ids identifies its output bodies; result.sketch_id identifies a sketch. Legacy result.ids contains operation IDs, not body IDs."},
    {"changes","changes.scope=transaction means cumulative changes since transaction_begin; command means this command only. result identifies the last modeling command, including at transaction_commit."},
    {"batch_references","In model_batch, @{<step id>#/<path>} (or @{<step id>/<path>}) is replaced by a value from that earlier step's result; the path starts at the result itself, without /result/. @{cabin#/body_ids/0} is the first body made by the step with id cabin; @{cabin#/body_ids/*} is all of them, wherever a list is accepted (targets, or an element of one)."},
    {"new_bodies","A feature's new bodies are named after the feature (numbered \"<name> 1\", \"<name> 2\" when it makes several); copies and pieces (pattern, mirror, move with copy, split) are named after their source and go into its component with its colour. body_name, color [r,g,b] and parent on a feature step name, colour and place its new bodies in the same step; model_batch's parent is the default for every feature step. rename, appearance and reparent take targets (a list) instead of target; rename then numbers the names, \"{n}\" marking where."},
    {"body_ids","body_ids lists the bodies a feature made or changed: one per new body (an extrude of several separate profiles makes several), the target body for join/cut/intersect and for modifying features (fillet, shell, ...). Mirror and patterns list only the new copies; all_body_ids adds the picked bodies. Removed bodies are not listed."},
    {"example",json::array({
      {{"tool","live_instances"},{"arguments",json::object()},{"use","Explicitly choose instance and target from instances."}},
      {{"tool","live_bind"},{"arguments",{{"instance","$chosen.instance"},{"target","$chosen.target"}}}},
      {{"tool","transaction_begin"},{"arguments",{{"label","Cube"},{"expected_revision","$bind.revision"},{"request_id","unique-begin"}}},{"save","tx=transaction; base=base_revision"}},
      {{"tool","feature"},{"arguments",{{"kind","box"},{"inputs",{{"length",40},{"width",40},{"height",40}}},{"transaction","$tx"},{"expected_revision","$base"},{"request_id","unique-box"}}},{"save","feature=result.feature_id; body=result.body_ids[0]"}},
      {{"tool","model_batch"},{"arguments",{{"steps",json::array({
          {{"id","group"},{"command","component"},{"arguments",{{"name","Housing"}}}},
          {{"id","cabin"},{"command","feature"},{"arguments",{{"kind","box"},{"name","Cabin"},{"inputs",{{"length",20},{"width",12},{"height",10}}},{"color",{0.2,0.4,0.8}}}}},
          {{"id","row"},{"command","feature"},{"arguments",{{"kind","pattern_rect"},{"inputs",{{"bodies",{"@{cabin#/body_ids/0}"}},{"count",3},{"spacing",25}}}}}},
          {{"id","label"},{"command","rename"},{"arguments",{{"targets",{"@{cabin#/body_ids/0}","@{row#/body_ids/*}"}},{"name","Cabin {n}"}}}}})},
        {"parent","@{group#/component_id}"},{"transaction","$tx"},{"expected_revision","$base"},{"request_id","unique-batch"}}},
        {"use","Several steps in one call. @{cabin#/body_ids/0} is the first body made by the step with id cabin (@{cabin/body_ids/0} is the same); @{row#/body_ids/*} is every body of step row. The batch parent puts the bodies of every feature step into the new component."}},
      {{"tool","validate"},{"arguments",{{"transaction","$tx"}}},{"use","Check validity and volume before commit."}},
      {{"tool","transaction_commit"},{"arguments",{{"id","$tx"},{"expected_revision","$base"},{"request_id","unique-commit"}}}},
      {{"tool","entity_details"},{"arguments",{{"ref","$body"}}},{"use","Use checked reference tokens for subsequent face/edge operations."}},
      {{"tool","save"},{"arguments",{{"path","$absolute_output.opad"},{"expected_revision","$commit.revision"},{"request_id","unique-save"}}},{"use","Persist committed work. Omit path on subsequent saves; an existing different destination requires overwrite=true."}}
    })},{"example_notation","$ variables refer to structuredContent fields from earlier calls, not literal argument values. Keep one persistent MCP connection for the entire transaction."}};
}
json live_output_schema(const std::string& name) {
  const json ids={{"type","array"},{"items",{{"type","string"}}}};
  // The reply envelope, briefly (TODO 10 B12): the full one repeated on every tool was nearly half of tools/list.
  // error: {code, message, next}; changes: {scope, created, modified, deleted, bodies, validation}.
  json props={{"state",{{"type","string"}}},{"revision",{{"type","integer"}}},{"base_revision",{{"type","integer"}}},{"transaction",{{"type","string"}}},
    {"preview_id",{{"type","string"}}},{"error",{{"type","object"},{"required",{"code","message"}}}},{"changes",{{"type","object"}}},{"elapsed_ms",{{"type","integer"}}}};
  if(name=="feature" || name=="sketch") {
    json result={{"type","object"},{"properties",{{"ids",ids},{"operation_ids",ids},{"feature_id",str()},{"body_ids",ids},{"sketch_id",str()}}}};
    result["required"]=name=="feature"?json{"feature_id","body_ids"}:json{"sketch_id"};props["result"]=result;
  } else if(name=="component")props["result"]={{"type","object"},{"properties",{{"component_id",str()},{"operation_ids",ids}}},{"required",{"component_id","operation_ids"}}};
  else if(name=="save")props["result"]={{"type","object"},{"properties",{{"path",{{"type","string"},{"minLength",1}}},{"saved_revision",revision()},{"dirty",{{"type","boolean"}}}}},{"required",{"path","saved_revision","dirty"}}};
  else props["result"]=json::object();
  if(name=="live_instances")props["instances"]={{"type","array"}};
  if(name=="live_diagnostics"){props["connection"]={{"type","string"}};props["next_calls"]={{"type","array"}};}
  // Optional envelope fields accommodate errors and request-status receipts. Payload IDs
  // are required whenever a successful feature/sketch result is present.
  return {{"type","object"},{"properties",props},{"additionalProperties",true}};
}
const json& live_tools() {
  static const json tools=[] {
  json out=json::array();
  auto add=[&](const std::string& name,const std::string& description,json schema){out.push_back({{"name",name},{"description",description},{"inputSchema",schema},{"outputSchema",live_output_schema(name)},{"annotations",{{"readOnlyHint",!live_mutation(name)},{"openWorldHint",false}}}});};
  add("live_diagnostics","Start here: compact read-only connection, target, permissions, units, revision, transaction state and next calls. Set include_example for a typed-ID workflow and include_guide for the agent guide's index (units, frames, sketch geometry, references, feature conventions), then guide_section=<id> for one section (\"all\": the whole guide, also the MCP resource opad://guide/agent; one section: opad://guide/agent#<id>).",object({{"include_example",{{"type","boolean"},{"default",false}}},{"include_guide",{{"type","boolean"},{"default",false}}},{"guide_section",{{"type","string"}}}}));
  add("live_instances","List running OPAD windows. Choose the intended instance and document explicitly.",object());
  add("live_bind","Bind this connection to exactly one instance and document target; never follows a newly opened document.",object({{"instance",str()},{"target",str()}},{"instance","target"}));
  add("live_state","Current revision (revision_change: what moved it; view edits such as hides do not), camera, selection, edit session and the last command's changes.",
      object({{"change_history",{{"type","boolean"},{"default",false},{"description","All kept changes (up to 20), not only the last."}}}}));
  add("wait_for_idle","Wait without blocking the UI, up to 10 seconds, for this connection to be ready. Human editors return immediately with idle=false. Does not cancel work or reserve an edit lock; check revision before writing.",object({{"timeout_ms",{{"type","integer"},{"minimum",0},{"maximum",10000},{"default",2000}}}}));
  add("save","Save the committed live document to disk without a dialog. Omit path to save to its current file; an unsaved document needs an absolute .opad path. Saving to another existing file requires overwrite=true. Finish active editors and commit/cancel previews or transactions first. Requires edit access. Does not add an Undo step or change revision. Reuse request_id only to retrieve the same save receipt.",object({{"path",{{"type","string"},{"minLength",1},{"maxLength",32767}}},{"overwrite",{{"type","boolean"},{"default",false}}},{"expected_revision",revision()},{"request_id",str()}},{"expected_revision","request_id"}));
  // An agent starts without a person or the CLI: a document opened or made in the bound window (also from its start page).
  const json file={{"type","string"},{"minLength",1},{"maxLength",32767}};
  add("open_document","Open a file in the bound window as File > Open does (.opad; STEP, STL, DXF, ... in viewer mode, read-only). Refuses unsaved_changes (nothing is discarded: save first or ask the user). Binds this connection to it.",object({{"path",file},{"request_id",str()}},{"path","request_id"}));
  add("new_document","Make an empty .opad at path (absolute, new) and open it as open_document does.",object({{"path",file},{"request_id",str()}},{"path","request_id"}));
  add("live_select","Select up to 25 bodies or subshapes of the same kind in the viewport. Selection is applied asynchronously; inspect live_state afterwards. Does not edit geometry.",object({{"refs",{{"type","array"},{"items",{{"type",{"string","object"}}}},{"minItems",1},{"maxItems",25}}},{"expected_revision",revision()}},{"refs","expected_revision"}));
  add("request_status","Find an earlier request's committed, failed, cancelled or pending receipt after reconnecting.",object({{"request_id",str()}},{"request_id"}));
  add("stop","Cancel unfinished agent work and remove temporary previews. Completed edits remain undoable.",object());
  // What the assistant is working on, in its own few words: OPAD's AI chip and a heading in the AI activity panel (the
  // panel's rows give the details). Changes nothing in the document.
  add("set_phase","Tell the user in a few words what you are working on, e.g. \"Designing the mounting bracket\". Shown in OPAD's AI chip and as a heading in its activity panel until the next call. Call it at each new stage, not each step; empty clears. Changes nothing.",
      object({{"title",{{"type","string"},{"maxLength",80},{"description","At most about 6 words, in the user's language."}}}},{"title"}));
  // Gap log #14: the document's own undo and redo, one step each (an agent's commit, a batch or a person's edit).
  for(const auto name:{"undo","redo"})
    add(name,std::string(name)=="undo"?"Undo the document's last step (whoever made it), as Edit > Undo does; not during a transaction. The reply names the step.":"Redo the step undo took back, as Edit > Redo does.",
        object({{"expected_revision",revision()},{"request_id",str()}},{"expected_revision","request_id"}));
  add("transaction_begin","Start a connection-scoped group for one Undo step. Disconnect discards it. Keep expected_revision=base_revision while staging and committing; pass transaction to dependent commands.",object({{"label",str()},{"expected_revision",revision()},{"request_id",str()}},{"label","expected_revision","request_id"}));
  for(const auto name:{"transaction_commit","transaction_cancel","preview_commit","preview_cancel"}) {
    auto schema=object({{"id",str()}},{"id"});
    if(live_mutation(name)){schema["properties"]["expected_revision"]=revision();schema["properties"]["request_id"]=str();schema["required"].push_back("expected_revision");schema["required"].push_back("request_id");}
    add(name,std::string(name).find("commit")!=std::string::npos?"Commit the prepared result if the live revision still matches.":"Discard the prepared result without changing the document.",schema);
  }
  add("viewport_image","Render the live or prepared geometry on a worker; returns PNG plus revision. Optional fit uses an isometric fitted camera without moving the user's view.",object({{"width",{{"type","integer"},{"minimum",64},{"maximum",2048},{"default",960}}},{"height",{{"type","integer"},{"minimum",64},{"maximum",2048},{"default",640}}},{"fit",{{"type","boolean"},{"default",false}}},{"transaction",str()},{"preview_id",str()}}));
  out.back()["inputSchema"]["properties"]["view"]={{"type","string"},{"enum",{"iso","top","bottom","front","back","left","right"}},{"description","Optional fitted rendering direction; leaves the user's camera unchanged."}};
  auto& render=out.back()["inputSchema"]["properties"];
  const json vector={{"type","array"},{"items",{{"type","number"}}},{"minItems",3},{"maxItems",3}};
  render["select"]={{"type","array"},{"items",str()},{"minItems",1},{"maxItems",100},{"description","Isolate these body/component IDs. fit=true fits only the rendered selection."}};
  render["ignore_visibility"]={{"type","boolean"},{"default",false},{"description","Include hidden selected bodies without changing document visibility."}};
  render["hide"]={{"type","array"},{"items",str()},{"maxItems",100},{"description","Temporarily exclude these bodies/components, even with ignore_visibility."}};
  render["camera"]=object({{"eye",vector},{"target",vector},{"up",vector},{"absolute",{{"type","boolean"}}},{"projection",{{"type","string"},{"enum",{"orthographic","perspective"}}}},{"scale",{{"type","number"},{"minimum",0}}},{"fov_deg",{{"type","number"},{"exclusiveMinimum",0},{"maximum",179.9}}}},{"eye","target","up"});
  render["camera"]["description"]="Custom camera; absolute defaults true. Cannot combine with view. fit defaults false for a custom camera.";
  // TODO 10 B9: better pictures; every option is off by default, so earlier images are unchanged.
  render["views"]={{"type","array"},{"items",{{"type","string"},{"enum",{"iso","top","bottom","front","back","left","right","iso-back"}}}},{"minItems",1},{"maxItems",9},
    {"description","Several fitted views in one labelled grid image, e.g. [\"iso\",\"front\",\"top\",\"right\"]; result.views gives each view's camera and cell."}};
  render["edges"]={{"type","boolean"},{"default",false},{"description","Draw the model's edges as dark lines (same as edge_lines)."}};
  render["edge_lines"]={{"type","boolean"},{"default",false},{"description","Draw the model's edges as dark lines, hidden behind nearer surfaces."}};
  render["highlight"]={{"type","array"},{"items",{{"type","string"}}},{"maxItems",200},{"description","Face and edge references to tint in orange, e.g. [\"<body>/face/3\", \"<body>/edge/7\"]."}};
  render["shading"]={{"type","string"},{"enum",{"flat","smooth"}},{"default","flat"},{"description","smooth shades with vertex normals, so curved surfaces look curved."}};
  render["cloud_color"]={{"type","string"},{"enum",{"own","height"}},{"default","own"},{"description","Point clouds: own colours, or by height above height_plane (legend)."}};
  render["height_plane"]={{"type","object"},{"description","Plane input for cloud_color height; default: each cloud's dominant plane. result.cloud_height gives the range."}};
  render["visible_ids"]={{"type","boolean"},{"default",false},{"description","List the rendered bodies' ids (result.visible_ids); by default only visible_count."}};
  json batchSteps=json::array();
  const std::set<std::string> batchCommands={"component","param","sketch","sketch_edit","align_sketch","feature","feature_edit","rename","reparent","appearance","transform","joint"};
  for(const auto& command:commands::list())if(batchCommands.count(command.name)){
    auto arguments=command_schema(command,true);
    // The sketch geometry schema is on the sketch tool; here it is named, and the batch validates it in full (B12).
    if(arguments["properties"].contains("geometry"))arguments["properties"]["geometry"]=brief_geometry();
    // A list argument may also be one whole-list reference, @{step#/body_ids/*}; the batch checks it once expanded.
    for(auto& [key,property]:arguments["properties"].items())if(property.contains("type") && property["type"]=="array"){
      json list=property;list.erase("description");
      property={{"anyOf",{list,{{"type","string"},{"description","@{<step id>#/<list path>/*}, e.g. @{row#/body_ids/*}"}}}},{"description",property.value("description","")}};
    }
    batchSteps.push_back(object({{"id",str()},{"command",{{"enum",{command.name}}}},{"arguments",arguments},{"references",{{"type","array"},{"items",{{"type","object"}}},{"maxItems",100}}}},{"id","command","arguments"}));
  }
  add("model_batch","Execute 1-100 typed modeling steps atomically with per-step receipts. An identifier string may refer to an earlier step's result as @{<step id>#/<path in that step's result>}: with a step {\"id\":\"cabin\",\"command\":\"feature\",...}, @{cabin#/body_ids/0} is its first body and @{cabin/body_ids/0} is the same. Paths start at the step's result, without /result/: feature steps have feature_id and body_ids (mirror and patterns also all_body_ids), sketch steps sketch_id, component steps component_id. @{pat#/body_ids/*} is the whole list wherever a list is accepted, e.g. targets:[\"@{pat#/body_ids/*}\"]. A reference may also name a step of an earlier batch on the same connection when this batch has no step with that id. Feature steps take body_name, color and parent for the bodies they make; parent here is the default component for all of them. Validates all inputs/dependencies first. Each step's new and changed solids are validated as one feature call's are. Failure discards this whole batch, retaining previous staged work; failed_step names the failing step. Uses normal transaction/preview, revision, Stop and Undo semantics. Commit and save remain explicit separate checkpoints; computed receipts do not imply persistence. No file operations or nested batches.",object({
    {"steps",{{"type","array"},{"items",{{"anyOf",batchSteps}}},{"minItems",1},{"maxItems",100}}},
    {"transaction",str()},{"preview",{{"type","boolean"},{"default",false}}},{"expected_revision",revision()},{"request_id",str()},{"verbosity",verbosity()},
    {"validate",{{"type","string"},{"enum",{"each","final"}},{"default","each"},{"description","final: steps may pass through regenerate errors; only the end state is checked (final_check)"}}},
    {"parent",{{"type",{"string","null"}},{"description","Default component for every body the feature steps make (a step's own parent wins); a component id or @{step#/component_id} of an earlier component step."}}},
    {"component",{{"type",{"string","null"}},{"description","Default component for feature and sketch steps (a step's own wins)."}}}
  },{"steps","expected_revision","request_id"}));
  for(const auto& tool:git_tools(true)){out.push_back(tool);out.back()["outputSchema"]=live_output_schema(tool["name"]);}
  for(const auto& c:commands::list())if(!excluded.count(c.name)) {
    auto schema=command_schema(c,true);
    if(c.name=="sketch_edit")schema["properties"]["geometry"]=brief_geometry();  // the sketch tool has the full schema (B12)
    if(c.name=="features" || c.name=="ops"){  // pages of compact items by default (live_read_defaults)
      schema["properties"]["offset"]={{"type","integer"},{"minimum",0},{"default",0}};
      schema["properties"]["limit"]={{"type","integer"},{"minimum",1},{"maximum",500},{"default",live_page_limit},{"description","result: items, total, next_offset (null at the end)"}};
      schema["properties"]["detail"]["default"]="compact";
    }
    schema["properties"]["transaction"]=str();
    if(live_mutation(c.name)) {
      schema["properties"]["expected_revision"]=revision();schema["properties"]["request_id"]=str();
      schema["properties"]["preview"]={{"type","boolean"},{"default",false}};
      schema["properties"]["references"]={{"type","array"},{"items",{{"type","object"}}},{"maxItems",100}};
      schema["properties"]["verbosity"]=verbosity();
      // measure writes only with pin, explode only with name or update: then (and only then) they need the revision
      // and a request id.
      if(c.name=="measure")schema["properties"]["pin"]={{"type","boolean"},{"default",false},{"description","Append a measurement op; then expected_revision and request_id are required. Without pin, measure is a read."}};
      // joint_set likewise writes only without preview (a preview only reports, #26).
      else if(c.name!="explode" && c.name!="joint_set"){schema["required"].push_back("expected_revision");schema["required"].push_back("request_id");}
    }
    add(c.name,c.description,schema);
  }
  return out;
  }();return tools;
}
// Git for agents (app/GitAgent.cpp runs them). Branch protection is the user's: Preferences > Version control.
bool git_tool(const std::string& name){return name.rfind("git_",0)==0;}
const json& git_tools(bool live) {
  static const std::array<json,2> lists=[] {
    json out[2];
    for(int l=0;l<2;++l) {
      const bool isLive=l==1;out[l]=json::array();
      const std::string where=isLive?"the bound document's repository":"repo's repository";
      const std::string noForce=" Force push, reset, rebase, branch or tag deletion, clean, stash drop and discarding changes are not offered: if one is truly needed, it can be done with the git CLI, but only after asking the user and getting explicit confirmation, and only when needed.";
      const std::string follows=isLive?" The open document then follows the file (when that reloads it, as after another branch's history: live_instances and live_bind again).":"";
      const std::string saved=isLive?" Refuses (unsaved_document) while the open document has unsaved changes: save first.":"";
      const std::string prot=" (the user's protected branches, OPAD Preferences > Version control; code protected_branch: work on a branch from git_branch_create instead)";
      auto text=[](const std::string& d){return json{{"type","string"},{"minLength",1},{"maxLength",250},{"description",d}};};
      const json message={{"type","string"},{"minLength",1},{"maxLength",20000}};
      auto add=[&](const std::string& tool,const std::string& description,json properties,json required,bool write,bool network=false) {
        // A merge or pull preview and a resolve that only lists change nothing: their request_id is optional (needed otherwise).
        const bool previews=tool=="git_merge" || tool=="git_pull" || tool=="git_resolve";
        if(isLive && write){properties["request_id"]=str();if(previews)properties["request_id"]["description"]=tool=="git_resolve"?"Needed with keep or choices.":"Needed unless preview.";else required.push_back("request_id");}
        if(!isLive){properties["repo"]={{"type","string"},{"minLength",1},{"maxLength",32767},{"description",tool=="git_init"?"Absolute path of the folder to make a repository (created when missing).":"Absolute path of a folder or file inside the repository."}};required.push_back("repo");}
        out[l].push_back({{"name",tool},{"description",description},{"inputSchema",object(properties,required)},
          {"annotations",{{"readOnlyHint",!write},{"destructiveHint",false},{"openWorldHint",network}}}});
      };
      add("git_status","Git state of "+where+": branch, head, upstream with ahead/behind, staged/unstaged (path, change), untracked and conflicted paths, merging, and protected with the policy"+prot+". Paths are relative to the repository's top."+noForce,json::object(),json::array(),false);
      add("git_log","Commits newest first: hash, short, author, email, date, subject, parents, refs. next_skip when more follow.",
          {{"limit",{{"type","integer"},{"minimum",1},{"maximum",200},{"default",20}}},{"skip",{{"type","integer"},{"minimum",0},{"default",0}}},
           {"branch",text("Branch or revision to list (default HEAD).")},{"path",text("Only commits that touched this path.")}},json::array(),false);
      add("git_branches","Local branches (current, upstream, ahead/behind, protected, merged: every commit already in the current branch) and remote-tracking ones, merged_into_current (branches that could be tidied away: report them, deleting is the user's), the remotes and the protection policy.",json::object(),json::array(),false);
      add("git_diff","What changed from from to to: per file added/deleted line counts (git diff --numstat), and for each .opad (up to 10) OPAD's semantic diff (summary, relation, changes: parameters, sketches, features, bodies). Untracked files are not listed."+std::string(isLive?" The work tree side is the file on disk: the open document's unsaved changes are not in it.":""),
          {{"from",text("Revision (default HEAD).")},{"to",text("Revision (default: the work tree).")},{"path",text("Only this path.")}},json::array(),false);
      add("git_fetch","Fetch remote (default: every remote) so ahead/behind are current. Changes no local branch or file; nothing is pruned.",{{"remote",text("A remote's name.")}},json::array(),true,true);
      const json ignore={{"type",json::array({"array","boolean"})}};  // .gitignore groups (guide), false: none
      add("git_init","Make "+std::string(isLive?"folder (default: the open document's folder, which must hold the document)":"repo")+" a git repository as OPAD's Set up repository does: initial branch (default the user's setting, main), .gitattributes routing .opad to OPAD's merge and diff driver, .gitignore, Git LFS for assets/ when installed, and this OPAD as the driver. Refuses (already_a_repository) a folder inside a work tree."+std::string(isLive?" Refuses (shared_folder) the document's folder shared with other files unless own_folder (ask the user): true moves the document into a new folder of its own first (moved_to), false keeps the folder.":"")+" paths: commit them (with .gitattributes and .gitignore) as the first commit; refused while the initial branch is protected and commits there are refused"+prot+".",
          isLive?json{{"folder",text("Absolute folder.")},{"own_folder",{{"type","boolean"},{"description","Shared folder: true moves the document out first, false keeps it."}}},{"branch",text("Initial branch.")},{"ignore",ignore},{"paths",{{"type","array"},{"items",text("Path relative to the folder.")},{"minItems",1},{"maxItems",1000}}},{"message",message}}
                :json{{"branch",text("Initial branch.")},{"ignore",ignore},{"paths",{{"type","array"},{"items",text("Path relative to the folder.")},{"minItems",1},{"maxItems",1000}}},{"message",message}},json::array(),true);
      add("git_branch_create","Create branch name at from (default HEAD) and switch to it (switch=false: only create). From HEAD uncommitted changes stay as they are; from another commit it refuses uncommitted changes."+saved+" Refuses an existing name (branch_exists), an invalid one, and a protected name"+prot+" (branching from a protected one is fine).",
          {{"name",text("New branch name.")},{"from",text("Branch or revision to start at.")},{"switch",{{"type","boolean"},{"default",true}}}},{"name"},true);
      add("git_switch","Switch to branch; a remote-tracking one (origin/x) switches to its local branch, made to follow it when missing. Refuses (uncommitted_changes, never discarding them) while tracked files have changes, and while a merge is in progress."+saved+follows,{{"branch",text("Branch to switch to.")}},{"branch"},true);
      add("git_commit","Commit message with exactly paths (relative to the repository's top; their new, changed or deleted state), or every change with all=true (git add -A: untracked files too, ignored ones not). Refuses: nothing_to_commit, conflicts (git_resolve first), detached_head, identity_missing, protected_branch"+prot+"."+std::string(isLive?" Refuses (unsaved_document) to commit the open document with unsaved changes: save first.":"")+" During a merge it commits the merge as a whole. A staged file over 100 MB is refused (file_too_large, unstaged) unless allow_large; from 50 MB: size_warnings.",
          {{"message",message},{"paths",{{"type","array"},{"items",text("Path.")},{"minItems",1},{"maxItems",1000}}},{"all",{{"type","boolean"},{"default",false}}},
           {"allow_large",{{"type","boolean"},{"default",false}}}},{"message"},true);
      add("git_merge","Merge source into the current branch; .opad files merge through OPAD's record-aware driver. ff: auto (fast-forward when possible, else a merge commit), no_ff, only. preview=true changes nothing and reports the commits that come in, fast_forward, and per .opad its merged summary or the conflicts to decide the driver would stop on (stops; derived_conflicts, results recomputed from those, are only counted: they regenerate). State merged, up_to_date or conflicts (then git_resolve each file and git_commit, or git_merge_abort). Refuses uncommitted_changes, merge_in_progress, and merging into a protected branch"+prot+"."+saved+follows,
          {{"source",text("Branch or revision to merge.")},{"ff",{{"type","string"},{"enum",{"auto","no_ff","only"}},{"default","auto"}}},{"preview",{{"type","boolean"},{"default",false}}},{"message",message}},{"source"},true);
      add("git_merge_abort","Abort the merge in progress (git merge --abort): files go back to before it began; only the merge's own changes are undone. Refuses no_merge."+saved+follows,json::object(),json::array(),true);
      add("git_resolve","Settle path, a conflicted file of a stopped merge, then git_commit. Without keep or choices it only lists: for an .opad each conflict to decide (index, name, field, both sides' effect); derived_conflicts (results recomputed from them) are counted, not decided. keep ours|theirs: that side wins every conflict, both sides' other changes kept (another file: that side's whole version). choices (an .opad): ours|theirs per listed index. whole_file=true with keep: that side's whole .opad. The file is written (regenerated when both sides changed the design) and staged."+saved+follows,
          {{"path",text("Conflicted path.")},{"keep",{{"type","string"},{"enum",{"ours","theirs"}}}},{"choices",{{"type","array"},{"items",{{"type","string"},{"enum",{"ours","theirs"}}}},{"maxItems",10000}}},{"whole_file",{{"type","boolean"},{"default",false}}}},{"path"},true);
      add("git_pull","Fetch the current branch's upstream and bring its commits in. ff_only (default true) refuses not_fast_forward when both sides have commits; ff_only=false merges through OPAD's driver, refused into a protected branch"+prot+" (a fast-forward is allowed there). preview=true fetches and reports like git_merge's preview, changing nothing. Refuses no_upstream, uncommitted_changes, merge_in_progress."+saved+follows,
          {{"ff_only",{{"type","boolean"},{"default",true}}},{"preview",{{"type","boolean"},{"default",false}}}},json::array(),true,true);
      add("git_push","Push the current branch to its upstream, or with remote (default origin, else the only remote) set the upstream on a first push; tags: also push these local tags. Never forced: a rejected push (rejected) means git_pull first. Refuses protected_branch when the user's preference refuses pushes"+prot+", and large_files (over 50 MB in history, or LFS uploads over 500 MB) unless allow_large=true after asking the user."+noForce,
          {{"remote",text("Remote's name.")},{"tags",{{"type","array"},{"items",text("Tag name.")},{"maxItems",100}}},{"allow_large",{{"type","boolean"},{"default",false}}}},json::array(),true,true);
      add("git_tag","Tag HEAD: lightweight, or annotated with message. Never moves or replaces a tag: refuses tag_exists. git_push with tags publishes it.",
          {{"name",text("Tag name.")},{"message",message}},{"name"},true);
    }
    return std::array<json,2>{out[0],out[1]};
  }();
  return lists[live?1:0];
}
json live_schema(const std::string& name){
  for(const auto& t:live_tools())if(t["name"]==name){
    json schema=t["inputSchema"];
    // What tools/list names briefly is still checked in full (B12); batch steps are checked per command by the batch.
    if(name=="sketch_edit")schema["properties"]["geometry"]=live_schema("sketch")["properties"]["geometry"];
    return schema;
  }
  throw Error("Unsupported live tool: "+name);
}
json live_result(const json& output,bool error) {return {{"content",json::array()},{"structuredContent",output.is_object()?output:json{{"result",output}}},{"isError",error}};}
json live_error(const std::string& code,const std::string& message){return live_result({{"error",{{"code",code},{"message",message}}}},true);}
}
