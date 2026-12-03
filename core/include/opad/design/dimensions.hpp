#pragma once
// Sketch dimensions' document-wide names: d1, d2, d3... one number across every sketch of a document (SkConstraint::num),
// given once and never again (a deleted dimension's number stays taken), so any numeric input can name a dimension:
// a feature's values, a parameter, another sketch's dimensions. A name stands for the dimension's value as its sketch
// solved it; a sketch later in the timeline than the one asking is refused with that reason, as is a deleted one.
//
// Files from before these names (dimensions without a number, their expressions naming the sketch's own dimensions
// d<constraint id>) are numbered when first opened for editing: one step (migrate_dimension_numbers) that keeps a
// dimension's old number where no earlier sketch has it and rewrites the sketch's own expressions; undo takes it back.
// Until then such a sketch still evaluates its own d<id> names (sketch_parameters).
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "../json.hpp"
#include "expr.hpp"
#include "sketch.hpp"

namespace opad {
class Document;
struct Scene;
}  // namespace opad

namespace opad::design {

std::string dimension_name(int num);            // "d12"
int dimension_number(const std::string& name);  // 12 for "d12" (no sign, no leading zero), else 0
// The d<N> a text writes as names (a scan, no parse): expressions, and anything else that may hold one.
void dimension_numbers_in(const std::string& text, std::set<int>& out);

// The highest number the log has ever given a dimension (live, edited away or deleted) or that any expression or
// parameter name uses: a new dimension takes the next one.
int highest_dimension_number(const Document& doc);
// The d<N> an op's data (as given, or as edits leave it) writes in its expressions, and a parameter's name.
void expression_numbers(const std::string& op_type, const json& data, std::set<int>& out);
// Each numbered dimension record of a sketch geometry, with its number.
void each_numbered_dimension(const json& geometry, const std::function<void(int num, const json& record)>& f);
// The sketch each of `nums` was last given to anywhere in the log (an edit, a deleted sketch): who a gone name was.
std::map<int, std::string> dimension_owners(const Document& doc, const std::set<int>& nums);
inline int next_dimension_number(const Document& doc) { return highest_dimension_number(doc) + 1; }

// Gives the sketch's dimensions that have no number, or the number of one listed before them (a copy), the next ones
// from `next` (raised past every number the sketch holds). True when anything changed. The sketch editor numbers what
// it adds as it goes; plan_ops checks what reaches the document (settle_dimension_numbers).
bool number_dimensions(Sketch& sk, int& next);

// Plan time, on the new ops in place: every dimension of a new sketch or a sketch edit gets a number no other dimension of
// the log has, above every name the document's expressions already write, in constraint order (so a new sketch's own
// expressions may name the numbers it takes: next_dimension_number, then on). One without, or with one another sketch's dimension holds, takes the number its constraint had (an older
// build's edit drops them), else the next free one; the op's own expressions follow a number changed that way.
void settle_dimension_numbers(const Document& doc, std::vector<json>& new_ops);

// Files from before document-wide names: whether a live sketch has an unnumbered dimension; the edits that number them
// (none when nothing needs it); and that applied as one committed step. True when it committed one.
bool has_unnumbered_dimensions(const Document& doc);
std::vector<json> number_legacy_dimensions(const Document& doc);
bool migrate_dimension_numbers(Document& doc, const std::string& author = {});

// A dimension's value as a parameter definition (id "dim:<sketch id>"), from its constraint record in a solved geometry.
ParamDef dimension_def(const json& record, const std::string& sketch_id);
// The definition that refuses the name with `why`.
ParamDef refused_dimension_def(int num, const std::string& sketch_id, const std::string& why);
// The document's parameters with every numbered dimension of the scene's sketches as a value; with `before` (a sketch
// id) the dimensions of that sketch and the ones after it in the timeline refuse their names, as a regeneration does.
// A parameter with a dimension's name keeps it.
// `unit`: what a plain number means in a length (empty: the document's unit).
ParamTable scene_parameters(const Scene& scene, const std::string& before = {}, const std::string& unit = {});
// A sketch's dimensions as the log leaves them: constraint id -> name ("d7"), for a command's result.
json sketch_dimension_names(const Document& doc, const std::string& sketch);
// Constraint records (sketch_details) with each numbered dimension's "name".
json named_constraint_records(json records);

// Sketch geometry as text for a fingerprint: geometry.dump() without the dimensions' numbers, so numbering a sketch
// (or renumbering it in a merge) regenerates nothing by itself.
std::string fingerprint_text(const json& geometry);

}  // namespace opad::design
