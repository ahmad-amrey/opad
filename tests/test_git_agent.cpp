// AI agents' git tools (app/GitAgent.cpp) through the real headless MCP server (opad-cli mcp, stdio) against temporary
// repositories and a local bare remote: status, branches, commits refused on a protected branch while the preference
// says so and allowed after it is turned off or on a branch, merges into a protected branch refused or allowed by the
// preference, two branches that both changed an .opad merged by OPAD's driver (given to git for that command only), a
// stopped merge listed, aborted and resolved, push (the first sets the upstream; never forced; the protected-push
// preference) and a fast-forward pull with its preview, and no destructive tool in tools/list. The preferences are the
// app's QSettings: OPAD_BENCH_SETTINGS points the server at an INI file the test writes, as Preferences would.
// git's global and system config are left out; nothing outside the temporary folder is touched.
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QSettings>
#include <QTemporaryDir>
#include <functional>

#include "Git.hpp"
#include "GitAgent.hpp"
#include "check.hpp"
#include "opad/core.hpp"
#include "opad/live.hpp"
#include "opad/repo_readme.hpp"

using opad::json;

namespace {
QString bin(const QString& name) {
#ifdef _WIN32
  return QCoreApplication::applicationDirPath() + "/" + name + ".exe";
#else
  return QCoreApplication::applicationDirPath() + "/" + name;
#endif
}

QTemporaryDir* g_root = nullptr;
QString root() { return g_root->path(); }
QString settingsFile() { return root() + "/settings/opad/OPAD.ini"; }  // where the server's QSettings live (OPAD_BENCH_SETTINGS)

void setPref(const char* key, const QVariant& value) {
  QSettings s(settingsFile(), QSettings::IniFormat);
  s.setValue(QString::fromLatin1(key), value);
  s.sync();
}

QByteArray gitIn(const QString& dir, const QStringList& args) {
  git::Context c;
  c.program = git::findProgram();
  c.dir = dir;
  const git::Result r = git::run(c, args);
  if (!r.ok()) throw check::Failure(("git " + args.join(' ') + ": " + r.error()).toStdString());
  return r.out;
}

// One headless MCP server for the whole test, as an agent's client keeps one.
class Server {
 public:
  Server() {
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("OPAD_BENCH_SETTINGS", root() + "/settings");
    m_p.setProcessEnvironment(env);
    m_p.start(bin("opad-cli"), {"mcp"});
    if (!m_p.waitForStarted(20000)) throw check::Failure("opad-cli mcp did not start");
    const json init = request("initialize", {{"protocolVersion", "2025-11-25"}, {"capabilities", json::object()}, {"clientInfo", {{"name", "test"}, {"version", "1"}}}});
    m_instructions = init.at("result").value("instructions", "");
  }
  ~Server() {
    m_p.closeWriteChannel();
    if (!m_p.waitForFinished(10000)) {
      m_p.kill();
      m_p.waitForFinished(5000);
    }
  }
  json request(const std::string& method, const json& params = json::object()) {
    m_p.write(QByteArray::fromStdString(json{{"jsonrpc", "2.0"}, {"id", ++m_id}, {"method", method}, {"params", params}}.dump()) + '\n');
    while (!m_buffer.contains('\n')) {
      if (!m_p.waitForReadyRead(120000)) throw check::Failure("no answer from opad-cli mcp to " + method + ": " + m_p.readAllStandardError().toStdString());
      m_buffer += m_p.readAllStandardOutput();
    }
    const auto end = m_buffer.indexOf('\n');
    const json answer = json::parse(m_buffer.left(end).toStdString());
    m_buffer.remove(0, end + 1);
    return answer;
  }
  // A tool call: its structuredContent; `ok` false expects isError.
  json call(const std::string& tool, const json& args, bool ok = true) {
    const json r = request("tools/call", {{"name", tool}, {"arguments", args}}).at("result");
    if (r.value("isError", false) == ok) throw check::Failure(tool + " " + args.dump() + (ok ? " failed: " : " did not fail: ") + r.dump());
    return r.value("structuredContent", json::object());
  }
  // A refusal with this code.
  json refused(const std::string& tool, const json& args, const std::string& code) {
    const json r = call(tool, args, false);
    if (r["error"].value("code", "") != code) throw check::Failure(tool + ": expected " + code + ", got " + r.dump());
    return r["error"];
  }
  const std::string& instructions() const { return m_instructions; }
 private:
  QProcess m_p;
  QByteArray m_buffer;
  int m_id = 0;
  std::string m_instructions;
};

Server* g_server = nullptr;
Server& mcp() { return *g_server; }

std::string s(const QString& t) { return t.toStdString(); }

json box(const QString& doc, int x) {
  return mcp().call("feature", {{"doc", s(doc)}, {"kind", "box"}, {"inputs", {{"x", std::to_string(x) + " mm"}, {"length", "5 mm"}, {"width", "5 mm"}, {"height", "5 mm"}}}});
}

size_t ops(const QString& doc, const char* type) {
  size_t n = 0;
  for (const auto& op : opad::Document::load(doc.toStdU16String()).ops) n += op.type == type;
  return n;
}

// A repository with OPAD's attributes (as Set up repository writes them, the driver config left out) and one document.
QString repository(const QString& name) {
  const QString dir = root() + "/" + name;
  QDir().mkpath(dir);
  gitIn(dir, {"init", "-q", "-b", "main"});
  QFile attributes(dir + "/.gitattributes");
  if (!attributes.open(QIODevice::WriteOnly)) throw check::Failure("attributes");
  attributes.write("*.opad text eol=lf merge=opad diff=opad\n");
  attributes.close();
  mcp().call("new", {{"doc", s(dir + "/model.opad")}});
  return dir;
}

void defaults() {
  setPref("git/initialBranch", "main");
  setPref("git/protectedBranches", "main, master");
  setPref("git/protectCommits", true);
  setPref("git/protectMerges", true);
  setPref("git/protectPushes", false);
  setPref("git/readme", false);  // the file lists below are exact; readme_kept_through_merges turns it on
}
}  // namespace

TEST(tools_listed_none_destructive) {
  const json tools = mcp().request("tools/list").at("result").at("tools");
  std::set<std::string> git;
  for (const auto& t : tools) {
    const std::string name = t.at("name");
    if (name.rfind("git_", 0) != 0) continue;
    git.insert(name);
    for (const char* word : {"force", "reset", "rebase", "clean", "stash", "delete", "drop", "restore", "checkout", "amend", "gc", "prune"}) {
      CHECK(name.find(word) == std::string::npos);
      CHECK(!t["inputSchema"]["properties"].contains(word));
    }
    CHECK(t["inputSchema"]["required"].dump().find("repo") != std::string::npos);  // headless: the repository is named
    CHECK(!t["annotations"].value("destructiveHint", true));
  }
  const std::set<std::string> expected{"git_status", "git_log", "git_branches", "git_diff", "git_init", "git_fetch", "git_branch_create", "git_switch",
                                       "git_commit", "git_merge", "git_merge_abort", "git_resolve", "git_pull", "git_push", "git_tag"};
  CHECK(git == expected);
  // The live server lists the same tools, on the bound document's repository (no repo), writes with a request_id.
  std::set<std::string> live;
  for (const auto& t : opad::agent::live_tools())
    if (opad::agent::git_tool(t.at("name"))) {
      live.insert(t.at("name").get<std::string>());
      CHECK(!t["inputSchema"]["properties"].contains("repo"));
    }
  CHECK(live == expected);
  CHECK(opad::agent::live_schema("git_commit")["required"].dump().find("request_id") != std::string::npos);
  CHECK(opad::agent::live_schema("git_status")["required"].empty());
  // A merge or pull preview and a resolve that only lists change nothing: no request_id needed (live), and a merge preview
  // or a listing is a read (no edit permission, no receipt); a pull preview still fetches.
  for (const char* name : {"git_merge", "git_pull", "git_resolve"}) CHECK(opad::agent::live_schema(name)["required"].dump().find("request_id") == std::string::npos);
  opad::agent::validate_input(opad::agent::live_schema("git_merge"), {{"source", "develop"}, {"preview", true}});
  opad::agent::validate_input(opad::agent::live_schema("git_pull"), {{"preview", true}});
  opad::agent::validate_input(opad::agent::live_schema("git_resolve"), {{"path", "model.opad"}});
  CHECK(!gitagent::writes("git_merge", {{"source", "develop"}, {"preview", true}}) && gitagent::receipted("git_merge", {{"source", "develop"}}));
  CHECK(!gitagent::writes("git_resolve", {{"path", "model.opad"}}) && gitagent::receipted("git_resolve", {{"path", "model.opad"}, {"keep", "ours"}}));
  CHECK(gitagent::writes("git_pull", {{"preview", true}}) && !gitagent::receipted("git_pull", {{"preview", true}}) && gitagent::receipted("git_pull"));
  for (const char* name : {"git_commit", "git_switch", "git_branch_create", "git_tag", "git_fetch", "git_push", "git_merge_abort", "git_init"})
    CHECK(opad::agent::live_schema(name)["required"].dump().find("request_id") != std::string::npos && gitagent::receipted(name));
  // The instructions and the push tool say what is not offered and how it may still happen.
  CHECK(mcp().instructions().find("explicit confirmation") != std::string::npos);
  for (const auto& t : tools)
    if (t["name"] == "git_push") CHECK(t["description"].get<std::string>().find("only after asking the user") != std::string::npos);
  std::printf("git tools listed: %zu, none destructive PASS\n", git.size());
}

TEST(status_commit_and_protection) {
  defaults();
  const QString repo = repository("commits"), doc = repo + "/model.opad";
  json st = mcp().call("git_status", {{"repo", s(repo)}});
  CHECK(st["branch"] == "main" && st["protected"] == true && st["no_commits_yet"] == true && st["untracked"].size() == 2);
  CHECK(st["policy"]["refuse_commits"] == true && st["policy"]["protected_branches"] == json({"main", "master"}));
  // Refused on main while the preference is on: the sentence names it and says how to work instead.
  const json no = mcp().refused("git_commit", {{"repo", s(repo)}, {"message", "first"}, {"all", true}}, "protected_branch");
  CHECK(no["message"].get<std::string>().find("Refuse commits to a protected branch") != std::string::npos);
  CHECK(no["message"].get<std::string>().find("git_branch_create") != std::string::npos && no["next"] == "git_branch_create");
  CHECK(mcp().call("git_status", {{"repo", s(repo)}})["staged"].empty());  // nothing was staged by the refusal
  // The preference off (as Preferences writes it): allowed on main, read again at the next call.
  setPref("git/protectCommits", false);
  json c = mcp().call("git_commit", {{"repo", s(repo)}, {"message", "first"}, {"all", true}});
  CHECK(c["state"] == "committed" && c["branch"] == "main" && c["files"].size() == 2);
  setPref("git/protectCommits", true);
  mcp().refused("git_commit", {{"repo", s(repo)}, {"message", "again"}, {"all", true}}, "protected_branch");
  // On a branch of its own: allowed; exactly the paths named are committed; an empty commit is refused.
  json b = mcp().call("git_branch_create", {{"repo", s(repo)}, {"name", "agent/box"}});
  CHECK(b["switched"] == true && b["branch"] == "agent/box" && b["protected"] == false);
  mcp().refused("git_branch_create", {{"repo", s(repo)}, {"name", "agent/box"}}, "branch_exists");
  box(doc, 0);
  QFile other(repo + "/notes.txt");
  CHECK(other.open(QIODevice::WriteOnly));
  other.write("not for this commit\n");
  other.close();
  c = mcp().call("git_commit", {{"repo", s(repo)}, {"message", "A box"}, {"paths", {"model.opad"}}});
  CHECK(c["branch"] == "agent/box" && c["files"].size() == 1 && c["files"][0]["path"] == "model.opad");
  st = mcp().call("git_status", {{"repo", s(repo)}});
  CHECK(st["untracked"] == json({"notes.txt"}) && st["protected"] == false);
  mcp().refused("git_commit", {{"repo", s(repo)}, {"message", "nothing"}, {"paths", {"model.opad"}}}, "nothing_to_commit");
  mcp().refused("git_commit", {{"repo", s(repo)}, {"message", "outside"}, {"paths", {s(root() + "/elsewhere.txt")}}}, "invalid_arguments");
  // Log and branches.
  const json log = mcp().call("git_log", {{"repo", s(repo)}, {"limit", 5}});
  CHECK(log["commits"].size() == 2 && log["commits"][0]["subject"] == "A box" && log["commits"][1]["subject"] == "first");
  CHECK(mcp().call("git_log", {{"repo", s(repo)}, {"branch", "main"}})["commits"].size() == 1);
  mcp().refused("git_log", {{"repo", s(repo)}, {"branch", "--all"}}, "invalid_arguments");  // never an option
  const json br = mcp().call("git_branches", {{"repo", s(repo)}});
  CHECK(br["current"] == "agent/box" && br["branches"].size() == 2);
  for (const auto& x : br["branches"]) CHECK(x["protected"] == (x["name"] == "main"));
  // A switch refuses uncommitted changes rather than discard them.
  box(doc, 10);
  const json dirty = mcp().refused("git_switch", {{"repo", s(repo)}, {"branch", "main"}}, "uncommitted_changes");
  CHECK(dirty["message"].get<std::string>().find("explicit confirmation") != std::string::npos);
  CHECK(ops(doc, "feature") == 2);  // still there
  mcp().call("git_commit", {{"repo", s(repo)}, {"message", "Second box"}, {"paths", {"model.opad"}}});
  const json sw = mcp().call("git_switch", {{"repo", s(repo)}, {"branch", "main"}});
  CHECK(sw["state"] == "switched" && sw["branch"] == "main" && sw["files_changed"]["documents"] == json({"model.opad"}) && ops(doc, "feature") == 0);
  // agent/box has commits main lacks: not merged, nothing to tidy.
  const json unmerged = mcp().call("git_branches", {{"repo", s(repo)}});
  CHECK(unmerged["merged_into_current"].empty());
  for (const auto& x : unmerged["branches"]) CHECK(x["merged"] == false);
  std::printf("status, branches, commits refused on main and allowed off it or with the preference off PASS\n");
}

// GitHub refuses files over 100 MB: git_commit refuses one (unstaged again) unless allow_large, and warns from 50 MB.
TEST(commit_refuses_files_over_100_mb) {
  defaults();
  setPref("git/protectCommits", false);
  const QString repo = repository("sizes");
  auto write = [&](const QString& name, qint64 mib) {
    QFile f(repo + "/" + name);
    CHECK(f.open(QIODevice::WriteOnly));
    const QByteArray block(1 << 20, 'x');
    for (qint64 i = 0; i < mib; ++i) f.write(block);
  };
  write("scan.bin", 101);
  write("half.bin", 51);
  const json no = mcp().refused("git_commit", {{"repo", s(repo)}, {"message", "big"}, {"all", true}}, "file_too_large");
  CHECK(no["message"].get<std::string>().find("scan.bin") != std::string::npos && no["next"] == "size");
  json st = mcp().call("git_status", {{"repo", s(repo)}});
  bool staged = false;
  for (const auto& p : st["staged"]) staged = staged || p.value("path", "") == "scan.bin";
  CHECK(!staged);  // unstaged again: nothing of it in the history
  CHECK(mcp().call("git_log", {{"repo", s(repo)}}).value("commits", json::array()).empty());
  json c = mcp().call("git_commit", {{"repo", s(repo)}, {"message", "half"}, {"paths", {"half.bin", "model.opad"}}});
  CHECK(c["state"] == "committed" && c["size_warnings"].size() == 1 && c["size_warnings"][0]["path"] == "half.bin" && c["size_warnings"][0]["over_limit"] == false);
  c = mcp().call("git_commit", {{"repo", s(repo)}, {"message", "big anyway"}, {"paths", {"scan.bin"}}, {"allow_large", true}});
  CHECK(c["state"] == "committed" && c["size_warnings"][0]["over_limit"] == true);
  defaults();
  std::printf("files over 100 MB refused unless allowed, over 50 MB warned PASS\n");
}

TEST(merge_protection_and_driver) {
  defaults();
  const QString repo = repository("merges"), doc = repo + "/model.opad";
  setPref("git/protectCommits", false);
  mcp().call("param", {{"doc", s(doc)}, {"name", "w"}, {"expr", "5 mm"}});
  mcp().call("git_commit", {{"repo", s(repo)}, {"message", "base"}, {"all", true}});
  setPref("git/protectCommits", true);
  // Two branches change the same document in different ways.
  mcp().call("git_branch_create", {{"repo", s(repo)}, {"name", "left"}});
  box(doc, 0);
  mcp().call("git_commit", {{"repo", s(repo)}, {"message", "left box"}, {"all", true}});
  mcp().call("git_branch_create", {{"repo", s(repo)}, {"name", "right"}, {"from", "main"}});
  box(doc, 20);
  mcp().call("git_commit", {{"repo", s(repo)}, {"message", "right box"}, {"all", true}});
  mcp().call("git_switch", {{"repo", s(repo)}, {"branch", "main"}});
  // Into a protected branch: refused while the preference is on (a preview is still allowed).
  const json no = mcp().refused("git_merge", {{"repo", s(repo)}, {"source", "left"}}, "protected_branch");
  CHECK(no["message"].get<std::string>().find("Refuse merges into a protected branch") != std::string::npos);
  const json preview = mcp().call("git_merge", {{"repo", s(repo)}, {"source", "left"}, {"preview", true}});
  CHECK(preview["state"] == "preview" && preview["fast_forward"] == true && preview["commits"].size() == 1 && preview["protected"] == true);
  CHECK(preview["documents"].size() == 1 && preview["documents"][0]["path"] == "model.opad" && !preview["documents"][0]["summary"].get<std::string>().empty());
  // Into a branch that is not protected: allowed with the preference on. left gets right's box through OPAD's driver.
  mcp().call("git_switch", {{"repo", s(repo)}, {"branch", "left"}});
  const json ahead = mcp().call("git_merge", {{"repo", s(repo)}, {"source", "right"}, {"preview", true}});
  CHECK(ahead["fast_forward"] == false && ahead["stops"] == false && ahead["documents"][0]["changed_here"] == true);
  const json m = mcp().call("git_merge", {{"repo", s(repo)}, {"source", "right"}});
  CHECK(m["state"] == "merged" && m["fast_forward"] == false);
  CHECK(!m.contains("warnings"));  // the attributes route .opad to the driver
  CHECK(ops(doc, "feature") == 2);  // both boxes: merged record by record, no conflict markers
  CHECK(QString::fromUtf8(gitIn(repo, {"log", "-1", "--format=%P"})).trimmed().split(' ').size() == 2);
  CHECK(!QString::fromUtf8(gitIn(repo, {"config", "--local", "--list"})).contains("merge.opad"));  // the driver was given for the command only
  // The preference off: merging into main is allowed.
  mcp().call("git_switch", {{"repo", s(repo)}, {"branch", "main"}});
  setPref("git/protectMerges", false);
  const json ff = mcp().call("git_merge", {{"repo", s(repo)}, {"source", "left"}});
  CHECK(ff["state"] == "merged" && ff["fast_forward"] == true && ops(doc, "feature") == 2);
  setPref("git/protectMerges", true);
  // Branch hygiene without deleting: left and right are in main now, reported as merged (main itself is the current one).
  const json tidy = mcp().call("git_branches", {{"repo", s(repo)}});
  if (tidy["merged_into_current"] != json({"left", "right"})) throw check::Failure("merged branches: " + tidy.dump());
  for (const auto& x : tidy["branches"])
    if (x["remote"] == false) CHECK(x["merged"] == (x["name"] != "main"));
  std::printf("merges into main refused and allowed by the preference, both branches' boxes merged by the driver PASS\n");
}

TEST(conflicts_listed_aborted_resolved) {
  defaults();
  const QString repo = repository("conflicts"), doc = repo + "/model.opad";
  setPref("git/protectedBranches", "release/*");  // main is not protected here; patterns are
  mcp().call("param", {{"doc", s(doc)}, {"name", "w"}, {"expr", "5 mm"}});
  mcp().call("git_commit", {{"repo", s(repo)}, {"message", "base"}, {"all", true}});
  mcp().refused("git_branch_create", {{"repo", s(repo)}, {"name", "release/1"}, {"switch", false}}, "protected_branch");  // a protected name
  setPref("git/protectCommits", false);
  setPref("git/protectMerges", false);
  mcp().call("git_branch_create", {{"repo", s(repo)}, {"name", "release/1"}, {"switch", false}});
  setPref("git/protectCommits", true);
  setPref("git/protectMerges", true);
  CHECK(mcp().call("git_branches", {{"repo", s(repo)}})["branches"][1]["protected"] == true);
  mcp().call("git_branch_create", {{"repo", s(repo)}, {"name", "theirs"}});
  mcp().call("param", {{"doc", s(doc)}, {"name", "w"}, {"expr", "20 mm"}});
  mcp().call("git_commit", {{"repo", s(repo)}, {"message", "w 20"}, {"all", true}});
  mcp().call("git_switch", {{"repo", s(repo)}, {"branch", "main"}});
  mcp().call("param", {{"doc", s(doc)}, {"name", "w"}, {"expr", "10 mm"}});
  mcp().call("git_commit", {{"repo", s(repo)}, {"message", "w 10"}, {"all", true}});
  const json preview = mcp().call("git_merge", {{"repo", s(repo)}, {"source", "theirs"}, {"preview", true}});
  if (!(preview["stops"] == true && preview["documents"][0]["conflicts"].size() == 1 && preview["documents"][0]["conflicts"][0]["name"] == "w"))
    throw check::Failure("the preview of a conflicting merge: " + preview.dump());
  json m = mcp().call("git_merge", {{"repo", s(repo)}, {"source", "theirs"}});
  CHECK(m["state"] == "conflicts" && m["conflicts"] == json({"model.opad"}));
  mcp().refused("git_commit", {{"repo", s(repo)}, {"message", "too early"}, {"all", true}}, "conflicts");
  mcp().refused("git_switch", {{"repo", s(repo)}, {"branch", "theirs"}}, "merge_in_progress");
  const json listed = mcp().call("git_resolve", {{"repo", s(repo)}, {"path", "model.opad"}});
  CHECK(listed["mergeable"] == true && listed["conflicts"].size() == 1 && listed["conflicts"][0]["index"] == 0);
  CHECK(mcp().call("git_merge_abort", {{"repo", s(repo)}})["state"] == "aborted");
  CHECK(mcp().call("git_status", {{"repo", s(repo)}})["merging"] == false);
  mcp().refused("git_merge_abort", {{"repo", s(repo)}}, "no_merge");
  m = mcp().call("git_merge", {{"repo", s(repo)}, {"source", "theirs"}});
  CHECK(m["state"] == "conflicts");
  const json r = mcp().call("git_resolve", {{"repo", s(repo)}, {"path", "model.opad"}, {"choices", {"theirs"}}});
  CHECK(r["state"] == "resolved" && r["remaining_conflicts"].empty());
  const json done = mcp().call("git_commit", {{"repo", s(repo)}, {"message", "merge theirs"}, {"all", true}});
  CHECK(done["state"] == "committed" && mcp().call("git_status", {{"repo", s(repo)}})["merging"] == false);
  const json params = mcp().call("params", {{"doc", s(doc)}});
  CHECK(params.dump().find("20 mm") != std::string::npos);
  std::printf("a stopped merge listed, aborted, resolved for theirs and committed PASS\n");
}

// One parameter changed on two branches, a box made from it: the driver stops on the parameter and on the box's recomputed
// result (derived), but the preview and git_resolve list the one decision only, count the derived one, and resolving
// regenerates the file so the box follows the value kept.
TEST(derived_conflicts_regenerate) {
  defaults();
  setPref("git/protectedBranches", "release/*");
  const QString repo = repository("derived"), doc = repo + "/model.opad";
  auto volume = [&] { return mcp().call("validate", {{"doc", s(doc)}})["items"][0]["volume_mm3"].get<double>(); };
  mcp().call("param", {{"doc", s(doc)}, {"name", "w"}, {"expr", "5 mm"}});
  mcp().call("feature", {{"doc", s(doc)}, {"kind", "box"}, {"inputs", {{"length", "w"}, {"width", "5 mm"}, {"height", "5 mm"}}}});
  mcp().call("git_commit", {{"repo", s(repo)}, {"message", "base"}, {"all", true}});
  mcp().call("git_branch_create", {{"repo", s(repo)}, {"name", "theirs"}});
  mcp().call("param", {{"doc", s(doc)}, {"name", "w"}, {"expr", "20 mm"}});
  mcp().call("git_commit", {{"repo", s(repo)}, {"message", "w 20"}, {"all", true}});
  mcp().call("git_switch", {{"repo", s(repo)}, {"branch", "main"}});
  mcp().call("param", {{"doc", s(doc)}, {"name", "w"}, {"expr", "10 mm"}});
  CHECK(std::abs(volume() - 250) < 1e-6);
  mcp().call("git_commit", {{"repo", s(repo)}, {"message", "w 10"}, {"all", true}});
  const json preview = mcp().call("git_merge", {{"repo", s(repo)}, {"source", "theirs"}, {"preview", true}});
  const json& d = preview["documents"][0];
  if (!(preview["stops"] == true && d["conflicts"].size() == 1 && d["conflicts"][0]["name"] == "w" && d["derived_conflicts"].get<int>() >= 1 && d["will_regenerate"] == true))
    throw check::Failure("the preview lists the one decision, the derived ones counted: " + preview.dump());
  CHECK(mcp().call("git_merge", {{"repo", s(repo)}, {"source", "theirs"}})["state"] == "conflicts");
  const json listed = mcp().call("git_resolve", {{"repo", s(repo)}, {"path", "model.opad"}});
  if (!(listed["conflicts"].size() == 1 && listed["conflicts_total"] == 1 && listed["derived_conflicts"].get<int>() >= 1 && listed["will_regenerate"] == true))
    throw check::Failure("git_resolve lists the one decision: " + listed.dump());
  // Ours (10 mm) for the parameter: the box regenerated to it, though theirs' recomputed result came later in the merge.
  const json r = mcp().call("git_resolve", {{"repo", s(repo)}, {"path", "model.opad"}, {"choices", {"ours"}}});
  CHECK(r["state"] == "resolved" && r["regeneration"]["regenerated"].get<int>() >= 1 && r["regeneration"]["errors"].empty());
  CHECK(mcp().call("params", {{"doc", s(doc)}}).dump().find("10 mm") != std::string::npos);
  if (std::abs(volume() - 250) > 1e-6) throw check::Failure("the box follows the kept value: " + std::to_string(volume()));
  CHECK(mcp().call("git_commit", {{"repo", s(repo)}, {"message", "merge theirs, w 10"}, {"all", true}})["state"] == "committed");
  CHECK(mcp().call("git_status", {{"repo", s(repo)}})["clean"] == true);  // the regenerated file is what was committed
  std::printf("a parameter changed on both sides: one decision listed, the derived results counted and regenerated PASS\n");
}

TEST(protected_branch_never_created) {
  defaults();
  const QString repo = repository("creates");
  setPref("git/protectCommits", false);
  mcp().call("git_commit", {{"repo", s(repo)}, {"message", "base"}, {"all", true}});
  setPref("git/protectCommits", true);
  mcp().call("git_branch_create", {{"repo", s(repo)}, {"name", "develop"}});
  // A protected name made by an agent at a commit of its choosing would hold its commits: refused while commits or merges
  // into protected branches are, nothing made, the preference named.
  const json no = mcp().refused("git_branch_create", {{"repo", s(repo)}, {"name", "master"}, {"from", "develop"}}, "protected_branch");
  CHECK(no["message"].get<std::string>().find("Refuse commits to a protected branch") != std::string::npos && no["next"] == "git_branch_create");
  CHECK(QString::fromUtf8(gitIn(repo, {"branch", "--list", "master"})).trimmed().isEmpty());
  CHECK(mcp().call("git_status", {{"repo", s(repo)}})["branch"] == "develop");
  setPref("git/protectedBranches", "main, master, release/*");
  setPref("git/protectCommits", false);  // merges into them still refused: still no creating them
  const json merges = mcp().refused("git_branch_create", {{"repo", s(repo)}, {"name", "release/2"}, {"switch", false}}, "protected_branch");
  CHECK(merges["message"].get<std::string>().find("Refuse merges into a protected branch") != std::string::npos);
  // A branch from a protected one is fine.
  const json from = mcp().call("git_branch_create", {{"repo", s(repo)}, {"name", "feature/x"}, {"from", "main"}});
  CHECK(from["branch"] == "feature/x" && from["protected"] == false);
  // Both preferences off: the user allows it.
  setPref("git/protectMerges", false);
  CHECK(mcp().call("git_branch_create", {{"repo", s(repo)}, {"name", "master"}, {"switch", false}})["created"] == "master");
  defaults();
  std::printf("protected branches never created by an agent while protected, branching from them allowed PASS\n");
}

TEST(push_pull_never_forced) {
  defaults();
  const QString repo = repository("pushes"), doc = repo + "/model.opad", remote = root() + "/remote.git", other = root() + "/other";
  gitIn(root(), {"init", "-q", "--bare", "-b", "main", remote});
  gitIn(repo, {"remote", "add", "origin", remote});
  setPref("git/protectCommits", false);
  box(doc, 0);
  mcp().call("git_commit", {{"repo", s(repo)}, {"message", "one"}, {"all", true}});
  // The first push sets the upstream; pushing main is allowed while the push preference is off (its default).
  json p = mcp().call("git_push", {{"repo", s(repo)}});
  CHECK(p["state"] == "pushed" && p["upstream_set"] == true && p["upstream"] == "origin/main");
  setPref("git/protectPushes", true);
  box(doc, 10);
  mcp().call("git_commit", {{"repo", s(repo)}, {"message", "two"}, {"all", true}});
  const json no = mcp().refused("git_push", {{"repo", s(repo)}}, "protected_branch");
  CHECK(no["message"].get<std::string>().find("Refuse pushes of a protected branch") != std::string::npos);
  setPref("git/protectPushes", false);
  p = mcp().call("git_push", {{"repo", s(repo)}});
  CHECK(p["upstream_set"] == false && p["ahead"] == 0);
  // Someone else pushes; pull previews it, then fast-forwards (into protected main: a fast-forward is no merge into it).
  gitIn(root(), {"clone", "-q", remote, other});
  box(other + "/model.opad", 20);
  gitIn(other, {"commit", "-q", "-am", "theirs"});
  gitIn(other, {"push", "-q"});
  const json preview = mcp().call("git_pull", {{"repo", s(repo)}, {"preview", true}});
  CHECK(preview["state"] == "preview" && preview["fast_forward"] == true && preview["commits"].size() == 1 && preview["commits"][0]["subject"] == "theirs");
  CHECK(ops(doc, "feature") == 2);  // a preview changes nothing
  const json pulled = mcp().call("git_pull", {{"repo", s(repo)}});
  CHECK(pulled["state"] == "merged" && pulled["fast_forward"] == true && ops(doc, "feature") == 3);
  CHECK(mcp().call("git_pull", {{"repo", s(repo)}})["state"] == "up_to_date");
  // The remote moves on while this clone commits too: the push is rejected, never forced, and pull is fast-forward only.
  box(other + "/model.opad", 30);
  gitIn(other, {"commit", "-q", "-am", "theirs again"});
  gitIn(other, {"push", "-q"});
  box(doc, 40);
  mcp().call("git_commit", {{"repo", s(repo)}, {"message", "mine"}, {"all", true}});
  const json rejected = mcp().refused("git_push", {{"repo", s(repo)}}, "rejected");
  CHECK(rejected["message"].get<std::string>().find("Force pushing is not offered") != std::string::npos && rejected["next"] == "git_pull");
  mcp().refused("git_pull", {{"repo", s(repo)}}, "not_fast_forward");
  mcp().refused("git_pull", {{"repo", s(repo)}, {"ff_only", false}}, "protected_branch");  // a merge commit into protected main
  CHECK(QString::fromUtf8(gitIn(remote, {"log", "-1", "--format=%s", "main"})).trimmed() == "theirs again");  // the remote kept its commit
  setPref("git/protectMerges", false);
  const json merged = mcp().call("git_pull", {{"repo", s(repo)}, {"ff_only", false}});
  CHECK(merged["state"] == "merged" && merged["fast_forward"] == false && ops(doc, "feature") == 5);
  CHECK(mcp().call("git_push", {{"repo", s(repo)}})["state"] == "pushed");
  // A tag goes up with tags; an existing one is never moved.
  CHECK(mcp().call("git_tag", {{"repo", s(repo)}, {"name", "v1"}})["state"] == "tagged");
  mcp().refused("git_push", {{"repo", s(repo)}, {"tags", {"v9"}}}, "unknown_tag");
  CHECK(mcp().call("git_push", {{"repo", s(repo)}, {"tags", {"v1"}}})["tags"] == json({"v1"}));
  CHECK(QString::fromUtf8(gitIn(remote, {"tag"})).trimmed() == "v1");
  std::printf("push (upstream set, protected-push preference), pull preview and fast-forward, a rejected push never forced PASS\n");
}

// git_init on the live document's folder (gitagent::initFolder, called in this process as the live server calls it; the
// document's move itself is AppDocument::moveTo there, done here by hand): a folder holding only the document and its
// sidecars is made a repository as before; other files there refuse it (shared_folder, nothing changed) unless own_folder
// says: false makes the repository in that folder anyway, true names a new folder beside it ("model" taken: "model 2") to
// move the document into first, where git_init then runs. own_folder without the document's folder is refused.
TEST(init_shared_folder) {
  auto call = [](const QString& repo, const QString& document) {
    gitagent::Call c;
    c.repo = repo;
    c.document = document;
    c.program = git::findProgram();
    return c;
  };
  auto touch = [](const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) throw check::Failure("cannot write " + path.toStdString());
    f.write("x");
  };
  auto refusedCode = [](const std::function<void()>& run) {
    try {
      run();
    } catch (const gitagent::Refused& e) {
      return e.code + ": " + e.what();
    }
    return std::string("no refusal");
  };
  const json main = {{"branch", "main"}};  // the initial branch named: this process reads no OPAD settings
  // Alone with a sidecar: as before.
  const QString alone = root() + "/shared/alone", aloneDoc = alone + "/model.opad";
  QDir().mkpath(alone);
  mcp().call("new", {{"doc", s(aloneDoc)}});
  touch(aloneDoc + ".orig");
  CHECK(gitagent::initFolder(main, call(alone, aloneDoc)) == alone);
  CHECK(gitagent::run("git_init", main, call(alone, aloneDoc))["state"] == "initialized" && QFileInfo::exists(alone + "/.git"));
  // Beside other files: refused, nothing made.
  const QString shared = root() + "/shared/both", doc = shared + "/model.opad";
  QDir().mkpath(shared + "/model");  // a folder of the document's name: the new folder takes the next free one
  mcp().call("new", {{"doc", s(doc)}});
  touch(shared + "/notes.txt");
  const std::string no = refusedCode([&] { gitagent::run("git_init", main, call(shared, doc)); });
  CHECK(no.rfind("shared_folder: ", 0) == 0 && no.find("notes.txt") != std::string::npos && no.find("own_folder: true") != std::string::npos &&
        no.find("own_folder: false") != std::string::npos && no.find("Nothing was changed") != std::string::npos);
  CHECK(!QFileInfo::exists(shared + "/.git"));
  // own_folder: true names the new folder, and git_init there (the document moved in) makes the repository there alone.
  json move = main;
  move["own_folder"] = true;
  const QString target = gitagent::initFolder(move, call(shared, doc));
  CHECK(QDir::cleanPath(target) == QDir::cleanPath(shared + "/model 2"));
  CHECK(refusedCode([&] { gitagent::run("git_init", move, call(shared, doc)); }).rfind("invalid_arguments: ", 0) == 0);  // not moved: refused
  QDir().mkpath(target);
  CHECK(QFile::rename(doc, target + "/model.opad"));
  const json made = gitagent::run("git_init", move, call(target, target + "/model.opad"));
  CHECK(made["state"] == "initialized" && QFileInfo::exists(target + "/.git") && !QFileInfo::exists(shared + "/.git"));
  CHECK(QFileInfo::exists(shared + "/notes.txt") && QFileInfo::exists(shared + "/model"));
  // own_folder: false: the repository takes in the shared folder.
  const QString stay = root() + "/shared/stay", stayDoc = stay + "/model.opad";
  QDir().mkpath(stay);
  mcp().call("new", {{"doc", s(stayDoc)}});
  touch(stay + "/notes.txt");
  json here = main;
  here["own_folder"] = false;
  CHECK(gitagent::initFolder(here, call(stay, stayDoc)) == stay);
  CHECK(gitagent::run("git_init", here, call(stay, stayDoc))["state"] == "initialized" && QFileInfo::exists(stay + "/.git"));
  // own_folder about another folder than the document's: refused.
  const QString other = root() + "/shared/other";
  QDir().mkpath(other);
  CHECK(refusedCode([&] { gitagent::initFolder(move, call(other, stayDoc)); }).rfind("invalid_arguments: ", 0) == 0);
  // The live schema offers own_folder.
  CHECK(opad::agent::live_schema("git_init")["properties"].contains("own_folder"));
}

TEST(init_tag_diff) {
  defaults();
  // A new repository as Set up repository makes it: the initial branch, OPAD's attributes and ignore file, this OPAD as the driver.
  const QString fresh = root() + "/fresh/project";
  QDir().mkpath(fresh);  // outside a repository git_status points at git_init (agents may make one)
  const json none = mcp().refused("git_status", {{"repo", s(fresh)}}, "not_a_repository");
  CHECK(none["next"] == "git_init" && none["message"].get<std::string>().find("git_init") != std::string::npos);
  CHECK(none["message"].get<std::string>().find("user's call") == std::string::npos);
  const json made = mcp().call("git_init", {{"repo", s(fresh)}});
  CHECK(made["state"] == "initialized" && made["branch"] == "main" && made["attributes"] == true && made["ignore"] == true && made["protected"] == true);
  CHECK(made["driver"].get<std::string>().find("merge-driver") != std::string::npos);
  {  // the diff driver is set up without git's textconv cache (its notes ref shows in git log --all as a commit)
    git::Context c;
    c.program = git::findProgram();
    c.dir = fresh;
    CHECK(git::run(c, {"config", "--local", "--get", "diff.opad.textconv"}).ok());
    CHECK(!git::run(c, {"config", "--local", "--get", "diff.opad.cachetextconv"}).ok());
  }
  QFile attributes(fresh + "/.gitattributes");
  CHECK(attributes.open(QIODevice::ReadOnly) && attributes.readAll().contains("*.opad text eol=lf merge=opad diff=opad"));
  mcp().refused("git_init", {{"repo", s(fresh)}}, "already_a_repository");
  QDir().mkpath(fresh + "/sub");
  mcp().refused("git_init", {{"repo", s(fresh + "/sub")}}, "already_a_repository");
  // A first commit on a protected initial branch is refused before anything is made; on another branch it is made.
  const QString second = root() + "/second", doc = second + "/model.opad";
  QDir().mkpath(second);
  mcp().call("new", {{"doc", s(doc)}});
  const json no = mcp().refused("git_init", {{"repo", s(second)}, {"paths", {"model.opad"}}}, "protected_branch");
  CHECK(no["message"].get<std::string>().find("Nothing was changed") != std::string::npos && !QFileInfo::exists(second + "/.git"));
  setPref("git/initialBranch", "trunk");
  const json first = mcp().call("git_init", {{"repo", s(second)}, {"paths", {"model.opad"}}});
  CHECK(first["branch"] == "trunk" && first["protected"] == false && first["commit"]["files"].size() == 3 && first["commit"]["subject"] == "Add model.opad");
  setPref("git/initialBranch", "main");
  // Tags: lightweight, annotated, never moved.
  CHECK(mcp().call("git_tag", {{"repo", s(second)}, {"name", "v1"}})["annotated"] == false);
  mcp().refused("git_tag", {{"repo", s(second)}, {"name", "v1"}}, "tag_exists");
  mcp().refused("git_tag", {{"repo", s(second)}, {"name", "bad name"}}, "invalid_arguments");
  CHECK(mcp().call("git_tag", {{"repo", s(second)}, {"name", "v2"}, {"message", "Second release"}})["annotated"] == true);
  CHECK(QString::fromUtf8(gitIn(second, {"cat-file", "-t", "v2"})).trimmed() == "tag");
  // The diff: line counts and OPAD's semantic diff, of the work tree and between commits.
  box(doc, 0);
  json d = mcp().call("git_diff", {{"repo", s(second)}});
  CHECK(d["to"] == "work tree" && d["files"].size() == 1 && d["files"][0]["path"] == "model.opad" && d["files"][0]["added"].get<int>() > 0);
  CHECK(d["documents"].size() == 1 && !d["documents"][0]["summary"].get<std::string>().empty() && d["documents"][0]["changes_total"].get<int>() > 0);
  mcp().call("git_commit", {{"repo", s(second)}, {"message", "A box"}, {"all", true}});
  d = mcp().call("git_diff", {{"repo", s(second)}, {"from", "v1"}, {"to", "HEAD"}, {"path", "model.opad"}});
  CHECK(d["files"].size() == 1 && d["documents"][0]["summary"] == mcp().call("git_diff", {{"repo", s(second)}, {"from", "HEAD~1"}, {"to", "HEAD"}})["documents"][0]["summary"]);
  mcp().refused("git_diff", {{"repo", s(second)}, {"from", "nowhere"}}, "unknown_revision");
  std::printf("init as Set up repository (refused inside a work tree, first commit on a protected branch refused), tags never moved, diffs PASS\n");
}

// git_init's .gitignore (ignore: groups or false) and a document's linked files kept tracked whatever their type: an
// exported STEP stays out, the same kind of file linked into the document goes in with the commit and its .gitignore line.
TEST(init_ignore_and_linked_files) {
  defaults();
  setPref("git/initialBranch", "work");  // not protected: the first commits are the agent's
  auto read = [](const QString& path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
  };
  const QString some = root() + "/ignore/some";
  QDir().mkpath(some);
  const json made = mcp().call("git_init", {{"repo", s(some)}, {"ignore", {"opad", "system"}}});
  CHECK(made["ignore"] == true && made["ignore_groups"] == json({"opad", "system"}));
  CHECK(read(some + "/.gitignore").contains("*.opad.tmp\n") && !read(some + "/.gitignore").contains("*.step"));
  const QString none = root() + "/ignore/none";
  QDir().mkpath(none);
  CHECK(mcp().call("git_init", {{"repo", s(none)}, {"ignore", false}})["ignore"] == false && !QFileInfo::exists(none + "/.gitignore"));
  const QString bad = root() + "/ignore/bad";
  QDir().mkpath(bad);
  const json refused = mcp().refused("git_init", {{"repo", s(bad)}, {"ignore", {"models", "nope"}}}, "invalid_arguments");
  CHECK(refused["message"].get<std::string>().find("simulation") != std::string::npos && !QFileInfo::exists(bad + "/.git"));

  // The default groups; a box exported to STEP twice: one copy linked into a second document, the other left an export.
  const QString dir = root() + "/ignore/linked", doc = dir + "/model.opad", user = dir + "/user.opad";
  QDir().mkpath(dir);
  mcp().call("new", {{"doc", s(doc)}});
  box(doc, 0);
  mcp().call("export", {{"doc", s(doc)}, {"format", "step"}, {"out", s(dir + "/part.step")}});
  mcp().call("export", {{"doc", s(doc)}, {"format", "step"}, {"out", s(dir + "/export.step")}});
  mcp().call("new", {{"doc", s(user)}});
  mcp().call("import", {{"doc", s(user)}, {"file", s(dir + "/part.step")}, {"link", true}});
  const json first = mcp().call("git_init", {{"repo", s(dir)}, {"paths", {"model.opad", "user.opad", "part.step"}}});
  CHECK(first["ignore_groups"] == json({"models", "drawings", "images", "opad", "system"}));
  const QString ignore = read(dir + "/.gitignore");
  CHECK(ignore.contains("# linked by user.opad\n!/part.step\n"));
  const QString tracked = QString::fromUtf8(gitIn(dir, {"ls-files"}));
  CHECK(tracked.contains("part.step") && tracked.contains(".gitignore") && !tracked.contains("export.step"));
  const json status = mcp().call("git_status", {{"repo", s(dir)}});
  CHECK(status.dump().find("export.step") == std::string::npos);  // the export: not even untracked
  // The export linked later (a third document): git_commit keeps it tracked and commits the .gitignore line with it.
  const QString later = dir + "/later.opad";
  mcp().call("new", {{"doc", s(later)}});
  mcp().call("import", {{"doc", s(later)}, {"file", s(dir + "/export.step")}, {"link", true}});
  const json committed = mcp().call("git_commit", {{"repo", s(dir)}, {"message", "Link the export"}, {"paths", {"later.opad", "export.step"}}});
  std::set<std::string> files;
  for (const auto& f : committed["files"]) files.insert(f["path"].get<std::string>());
  CHECK(files == std::set<std::string>({".gitignore", "export.step", "later.opad"}));
  CHECK(read(dir + "/.gitignore").contains("# linked by later.opad\n!/export.step\n"));
  // A document removed: its section goes at the next commit that touches the block.
  QFile::remove(later);
  gitIn(dir, {"rm", "-q", "--cached", "later.opad"});
  mcp().call("git_commit", {{"repo", s(dir)}, {"message", "Drop later"}, {"all", true}});
  mcp().call("import", {{"doc", s(user)}, {"file", s(dir + "/export.step")}, {"link", true}});
  mcp().call("git_commit", {{"repo", s(dir)}, {"message", "user links the export too"}, {"all", true}});
  const QString after = read(dir + "/.gitignore");
  CHECK(!after.contains("later.opad") && after.contains("# linked by user.opad\n!/export.step\n!/part.step\n"));
  setPref("git/initialBranch", "main");
  std::printf("git_init's .gitignore groups, linked files kept tracked by git_commit, exports left out PASS\n");
}

// README.md (setting git/readme): made with the first commit, its picture kept tracked though the .gitignore leaves *.png
// out; two branches that both changed the design and the user's text merge with no conflict on README.md or the picture,
// and the merge's commit carries both drawn again from the merged document.
TEST(readme_kept_through_merges) {
  defaults();
  setPref("git/readme", true);
  setPref("git/initialBranch", "work");
  auto read = [](const QString& path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
  };
  auto write = [](const QString& path, const QString& text) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) throw check::Failure("cannot write " + path.toStdString());
    f.write(text.toUtf8());
  };
  const QString repo = root() + "/readme/Gearbox", doc = repo + "/model.opad", readme = repo + "/README.md";
  QDir().mkpath(repo);
  mcp().call("new", {{"doc", s(doc)}});
  box(doc, 0);
  const json first = mcp().call("git_init", {{"repo", s(repo)}, {"paths", {"model.opad"}}});
  std::set<std::string> files;
  for (const auto& f : first["commit"]["files"]) files.insert(f.get<std::string>());
  if (!(files.count("README.md") && files.count(".opad/previews/model.png") && files.count("model.opad")))
    throw check::Failure("the first commit carries README.md and the picture: " + first.dump());
  QString text = read(readme);
  CHECK(text.startsWith("# Gearbox\n") && text.contains("## model.opad\n") && text.contains("![model.opad](.opad/previews/model.png)"));
  CHECK(read(repo + "/.gitignore").contains("*.png") && read(repo + "/.gitignore").contains("!/.opad/previews/model.png"));
  CHECK(read(repo + "/.gitattributes").contains("/README.md merge=opad") && read(repo + "/.gitattributes").contains("/.opad/previews/** -text -diff merge=opad"));
  const QByteArray picture = gitIn(repo, {"show", "HEAD:.opad/previews/model.png"});
  // The user's own line at the top; nothing about the design changed: README.md alone goes in.
  write(readme, "Intro by hand.\n\n" + text);
  json c = mcp().call("git_commit", {{"repo", s(repo)}, {"message", "Intro"}, {"all", true}});
  CHECK(c["files"].size() == 1 && c["files"][0]["path"] == "README.md");
  // Theirs: another box and a line of the user's at the end. Ours: a third box. Both draw a new picture.
  mcp().call("git_branch_create", {{"repo", s(repo)}, {"name", "theirs"}});
  box(doc, 20);
  write(readme, read(readme) + "\nNotes by hand.\n");
  mcp().call("git_commit", {{"repo", s(repo)}, {"message", "Right box"}, {"all", true}});
  CHECK(gitIn(repo, {"show", "HEAD:.opad/previews/model.png"}) != picture);
  mcp().call("git_switch", {{"repo", s(repo)}, {"branch", "work"}});
  box(doc, 40);
  mcp().call("git_commit", {{"repo", s(repo)}, {"message", "Left box"}, {"all", true}});
  const json m = mcp().call("git_merge", {{"repo", s(repo)}, {"source", "theirs"}});
  if (!(m["state"] == "merged" && m["fast_forward"] == false && m.contains("readme")))
    throw check::Failure("the merge goes through, README.md drawn again: " + m.dump());
  CHECK(ops(doc, "feature") == 3);
  text = read(readme);
  CHECK(text.startsWith("Intro by hand.\n\n# Gearbox\n") && text.contains("\nNotes by hand.\n") && !text.contains("<<<<<<<"));
  if (!text.contains("3 bodies")) throw check::Failure("the merged block counts the merged bodies: " + text.toStdString());
  CHECK(opad::readme::blocks_in(text.toStdString()).size() == 1);
  CHECK(QString::fromUtf8(gitIn(repo, {"log", "-1", "--format=%P"})).trimmed().split(' ').size() == 2);  // in the merge's own commit
  CHECK(mcp().call("git_status", {{"repo", s(repo)}})["clean"] == true);
  setPref("git/initialBranch", "main");
  std::printf("README.md made with the first commit, its picture tracked, merged with the user's text and drawn again in the merge commit PASS\n");
}

int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  QTemporaryDir dir;
  g_root = &dir;
  if (git::findProgram().isEmpty()) {
    std::printf("git not found: skipped\n");
    return 0;
  }
  // git's own settings stay out of it: no global or system config, a fixed identity, and no IDE's askpass (VS Code's
  // terminal hands git its own, which asks for sign-ins in VS Code).
  qputenv("GIT_CONFIG_GLOBAL", QFile::encodeName(dir.filePath("gitconfig")));
  qputenv("GIT_CONFIG_NOSYSTEM", "1");
  for (const QString& k : QProcessEnvironment::systemEnvironment().keys())
    if (k == "GIT_ASKPASS" || k == "SSH_ASKPASS" || k == "SSH_ASKPASS_REQUIRE" || k.startsWith("VSCODE_GIT_")) qunsetenv(k.toLatin1().constData());
  qputenv("GIT_TERMINAL_PROMPT", "0");
  qputenv("GCM_INTERACTIVE", "never");
  for (const char* k : {"GIT_AUTHOR_NAME", "GIT_COMMITTER_NAME"}) qputenv(k, "OPAD Test");
  for (const char* k : {"GIT_AUTHOR_EMAIL", "GIT_COMMITTER_EMAIL"}) qputenv(k, "test@example.com");
  qputenv("OPAD_CACHE_DIR", QFile::encodeName(dir.filePath("cache")));
  Server server;
  g_server = &server;
  return check::run_all(argc, argv);
}
