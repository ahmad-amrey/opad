"""Conservative Git merge driver for append-only OPAD documents.

Usage: python tools/opad_merge.py BASE OURS THEIRS
Only OURS is written, and only after a complete successful merge. Conflicts
return nonzero, preserving the user's version for normal Git resolution.
An op of the base that one side no longer has was deleted there for good: the
merge leaves it out, unless the other side changed it (then it is a conflict).
A sketch dimension number (d<N>, document-wide) both sides gave to new dimensions
stays with ours; theirs' dimensions take the next free numbers and an edit after
the merged log rewrites theirs' expressions that name them.
This is the reference for the C++ driver that OPAD ships (core/src/merge.cpp,
`opad-cli merge-driver %O %A %B %P` or `opad --merge-driver %O %A %B %P`);
tests/test_git_merge.py checks that both merge and refuse alike.
"""
import hashlib
import json
from pathlib import Path
import sys
import uuid


def read(path):
    text = Path(path).read_text(encoding="utf-8")
    # Lines end at "\n" only: splitlines() also breaks at U+2028, U+0085 and form feeds, which JSON text may hold.
    lines = [line + "\n" for line in text.split("\n")]
    lines[-1] = lines[-1][:-1]
    if not lines[-1]:
        lines.pop()
    if len(lines) < 4 or lines[0].strip() not in ("#opad 1", "#opad 2") or lines[2].strip() != "#ops":
        raise ValueError("unsupported OPAD header")
    header = json.loads(lines[1])
    decoder = json.JSONDecoder()
    ops, bodies = {}, {}
    index = 3
    while index < len(lines) and lines[index].strip() != "#bodies":
        if not lines[index].strip() or lines[index].startswith("#"):
            # Unknown metadata must never be silently discarded by a merge.
            raise ValueError("unexpected metadata in operation log")
        start = index
        depth, quoted, escaped = 0, False, False
        while index < len(lines):
            for char in lines[index]:
                if escaped:
                    escaped = False
                elif quoted and char == "\\":
                    escaped = True
                elif char == '"':
                    quoted = not quoted
                elif not quoted:
                    depth += (char in "{[") - (char in "}]")
            index += 1
            if depth <= 0:
                break
        raw = "".join(lines[start:index]).rstrip("\n")
        op = decoder.decode(raw)
        if not isinstance(op, dict) or not isinstance(op.get("id"), str):
            raise ValueError("operation requires an ID")
        key = op["id"]
        if key in ops and ops[key][0] != op:
            raise ValueError(f"conflicting operation ID {key}")
        ops.setdefault(key, (op, raw))
    if index >= len(lines):
        raise ValueError("missing body store")
    index += 1
    while index < len(lines):
        if not lines[index].strip():
            index += 1
            continue
        fields = lines[index].rstrip("\n").split(" ", 3)
        if len(fields) != 4 or fields[0] != "#body":
            raise ValueError("invalid body header")
        key, count = fields[1], int(fields[2])
        if count < 1 or count > len(lines) - index - 1:
            raise ValueError("invalid body length")
        json.loads(fields[3])
        raw = "".join(lines[index:index + count + 1])
        geometry = "".join(lines[index + 1:index + count + 1])
        if hashlib.sha256(geometry.encode("utf-8")).hexdigest() != key:
            raise ValueError("body hash mismatch")
        bodies.setdefault(key, raw)
        index += count + 1
    return lines[:3], header, ops, bodies


def effects(op):
    """Conservative conflict keys. Geometry regen conflicts need CAD review."""
    kind, target = op.get("op"), op.get("target")
    if kind == "regen":
        return {(key, "geometry") for key in op.get("results", {})}
    if kind == "param":
        return {("parameter:" + op.get("name", ""), "*")}
    if kind == "edit":
        return {(target, "geometry" if key in ("geometry_delta", "geometry", "result", "inputs", "plane") else key)
                for key in op.get("set", {})}
    if kind == "properties":
        # Part properties are set key by key: two people setting different ones on one part do not collide.
        return {(target, "property:" + key) for key in op.get("set", {})}
    if kind == "delete":
        return {(target, "*")}
    if target:
        return {(target, key) for key in op if key not in ("op", "id", "ts", "by", "target")}
    # Records without a target (sheets, their views and items, notes, sketches) never collide; edits of one do, by field.
    return set()


def effect(op, target, field):
    """What an op makes of one conflict key: two new ops that make it alike (both renamed a part the same, both deleted one
    note, both set a parameter to 3 mm) are no conflict."""
    kind = op.get("op")
    if kind == "delete":
        return [kind, None]
    if kind == "param":
        return [kind, {key: value for key, value in op.items() if key not in ("id", "ts", "by")}]
    if kind == "regen":
        return [kind, (op.get("results") or {}).get(target)]
    if kind == "edit":
        return [kind, {key: value for key, value in (op.get("set") or {}).items()
                       if ("geometry" if key in ("geometry_delta", "geometry", "result", "inputs", "plane") else key) == field}]
    if kind == "properties" and field.startswith("property:"):  # the value it sets for that property
        return [kind, (op.get("set") or {}).get(field[len("property:"):])]
    return [kind, op.get(field)]


def numbers_of(version, target):
    """A parts list's item numbers in a version: its record's, then each edit of them in log order."""
    numbers = version[2][target][0].get("numbers", [])
    for op, _ in version[2].values():
        if op.get("op") == "edit" and op.get("target") == target and "numbers" in op.get("set", {}):
            numbers = op["set"]["numbers"] or []
    return {e["n"]: e for e in numbers if isinstance(e, dict) and isinstance(e.get("n"), int) and e["n"] > 0}


def merge_numbers(base, ours, theirs, target):
    """Item numbers settled on both sides (TODO 11 UI-84): number by number, a side's change wins over the base; a number
    both gave to different new parts stays with ours and theirs' part is left unsettled (the list numbers it after the
    highest, as any new part). Two changes of one number, or one part under two numbers, need review."""
    b, o, t = (numbers_of(v, target) for v in (base, ours, theirs))
    merged, theirs_new = {}, set()
    for n in sorted(b.keys() | o.keys() | t.keys()):
        was, left, right = b.get(n), o.get(n), t.get(n)
        if left == right or right == was:
            value = left
        elif left == was:
            value = right
            if was is None:
                theirs_new.add(n)
        elif was is None:
            value = left
        else:
            raise ValueError(f"item {n} of parts list {target} changed on both sides; manual review required")
        if value is not None:
            merged[n] = value
    for kind in ("identity", "node"):
        seen = {}
        for n in sorted(merged, key=lambda n: (n in theirs_new, n)):
            part = merged[n].get(kind)
            if not part:
                continue
            if part in seen and n in theirs_new:
                del merged[n]
            elif part in seen:
                raise ValueError(f"part {part} numbered {seen[part]} and {n} in parts list {target}; manual review required")
            else:
                seen[part] = n
    return [merged[n] for n in sorted(merged)], t


DIMENSION_TYPES = {"distance", "hdistance", "vdistance", "radius", "diameter", "angle", "arc_length", "offset",
                   "major_radius", "minor_radius"}


def ident_char(c):
    return c.isascii() and (c.isalnum() or c == "_")


def dimension_tokens(text):
    """(start, end, number) of each d<N> written as a name: not inside a longer name or after a dot, no leading zero."""
    out, i, n = [], 0, len(text)
    while i < n:
        if text[i] != "d" or (i > 0 and (ident_char(text[i - 1]) or text[i - 1] == ".")):
            i += 1
            continue
        j = i + 1
        while j < n and "0" <= text[j] <= "9":
            j += 1
        if j == i + 1 or (j < n and ident_char(text[j])) or text[i + 1] == "0" or j - i > 10:
            i = max(j, i + 1)
            continue
        number = int(text[i + 1:j])
        if number <= 2000000000:
            out.append((i, j, number))
        i = j
    return out


def is_hex(c):
    return c in "0123456789abcdefABCDEF"


def looks_like_reference(text):
    """A string holding an id (8 hex, '-', 4 hex, '-'): references are never expressions."""
    for i in range(len(text) - 13):
        if all(is_hex(c) for c in text[i:i + 8]) and text[i + 8] == "-" and all(is_hex(c) for c in text[i + 9:i + 13]) \
                and text[i + 13] == "-":
            return True
    return False


def rename_dimensions(text, renames):
    if not renames or looks_like_reference(text):
        return text
    out, last = [], 0
    for start, end, number in dimension_tokens(text):
        if number in renames:
            out.append(text[last:start] + "d" + str(renames[number]))
            last = end
    return "".join(out) + text[last:]


def rename_strings(value, renames):
    if isinstance(value, str):
        return rename_dimensions(value, renames)
    if isinstance(value, list):
        return [rename_strings(v, renames) for v in value]
    if isinstance(value, dict):
        return {k: rename_strings(v, renames) for k, v in value.items()}
    return value


def named_numbers(value, out):
    """The d<N> every string of an op writes (pictures left out)."""
    if isinstance(value, str):
        if not looks_like_reference(value):
            out.update(number for _, _, number in dimension_tokens(value))
    elif isinstance(value, list):
        for v in value:
            named_numbers(v, out)
    elif isinstance(value, dict):
        for k, v in value.items():
            if k != "images":
                named_numbers(v, out)


def dimension_record(rec):
    return isinstance(rec, dict) and not rec.get("deleted", False) and isinstance(rec.get("type"), str) and rec["type"] in DIMENSION_TYPES


def record_num(rec):
    num = rec.get("num", 0)
    return num if isinstance(num, int) and not isinstance(num, bool) and num > 0 else 0


def record_id(rec):
    rid = rec.get("id", 0)
    return rid if isinstance(rid, int) and not isinstance(rid, bool) else 0


def geometry_lists(geometry):
    if isinstance(geometry, dict):
        for key in ("constraints", "more_constraints"):
            if isinstance(geometry.get(key), list):
                yield geometry[key]


def dimension_records(op):
    """(sketch, record) of each dimension record an op writes."""
    kind = op.get("op")
    geometries = []
    if kind == "sketch":
        geometries.append((op.get("id"), op.get("geometry")))
        if isinstance(op.get("result"), dict):
            geometries.append((op.get("id"), op["result"].get("geometry")))
    elif kind == "edit" and isinstance(op.get("set"), dict):
        geometries += [(op.get("target", ""), op["set"].get(key)) for key in ("geometry", "geometry_delta")]
    elif kind == "regen" and isinstance(op.get("results"), dict):
        geometries += [(target, result.get("geometry")) for target, result in op["results"].items() if isinstance(result, dict)]
    for sketch, geometry in geometries:
        for records in geometry_lists(geometry):
            for rec in records:
                if dimension_record(rec):
                    yield sketch, rec


def set_num(rec, num):
    """rec with "num" where Sketch::to_json writes it (before "value")."""
    if "num" in rec:
        rec["num"] = num
        return rec
    out, placed = {}, False
    for key, value in rec.items():
        if key == "value" and not placed:
            out["num"], placed = num, True
        out[key] = value
    if not placed:
        out["num"] = num
    return out


def sketch_state(version, target):
    """A sketch's constraint records as theirs' log leaves them: {id: record}, the more_constraints list."""
    records, more = {}, []

    def reset(geometry, given=None):
        nonlocal records, more
        listed = geometry.get("constraints") if isinstance(geometry, dict) else None
        records = {record_id(r): r for r in listed if isinstance(r, dict)} if isinstance(listed, list) else {}
        source = geometry if isinstance(geometry, dict) and "more_constraints" in geometry else given
        kept = source.get("more_constraints") if isinstance(source, dict) else None
        more = list(kept) if isinstance(kept, list) else []

    for key, (op, _) in version[2].items():
        kind = op.get("op")
        if key == target and kind == "sketch":
            result = op.get("result")
            if isinstance(result, dict) and isinstance(result.get("geometry"), dict):
                reset(result["geometry"], op.get("geometry"))
            else:
                reset(op.get("geometry"))
        elif kind == "edit" and op.get("target") == target and isinstance(op.get("set"), dict):
            if "geometry" in op["set"]:
                reset(op["set"]["geometry"])
            delta = op["set"].get("geometry_delta")
            if isinstance(delta, dict):
                for rec in delta["constraints"] if isinstance(delta.get("constraints"), list) else []:
                    if isinstance(rec, dict):
                        if rec.get("deleted", False):
                            records.pop(record_id(rec), None)
                        else:
                            records[record_id(rec)] = rec
                if isinstance(delta.get("more_constraints"), list):
                    more = list(delta["more_constraints"])
        elif kind == "regen" and isinstance(op.get("results"), dict):
            result = op["results"].get(target)
            if isinstance(result, dict) and isinstance(result.get("geometry"), dict):
                reset(result["geometry"], {"more_constraints": more})
    return records, more


def latest_fields(version, target, keys):
    """A feature's or parameter's fields as theirs' log leaves them (an edit's null removes one)."""
    fields = {}
    for key, (op, _) in version[2].items():
        if key == target:
            fields = {k: op[k] for k in keys if k in op}
        elif op.get("op") == "edit" and op.get("target") == target and isinstance(op.get("set"), dict):
            for k in keys:
                if k in op["set"]:
                    if op["set"][k] is None:
                        fields.pop(k, None)
                    else:
                        fields[k] = op["set"][k]
    return fields


def renumber_dimensions(base, ours, theirs, left, right):
    """Dimension numbers both sides gave to new dimensions: theirs' take the next free numbers. The edits that renumber
    theirs' sketches and rewrite theirs' expressions naming them, after the merged log."""
    def new_numbers(new, other):
        numbers = {}
        for key, (op, _) in new.items():
            if key in other:
                continue  # new on both sides alike
            for sketch, rec in dimension_records(op):
                if record_num(rec):
                    numbers.setdefault(record_num(rec), set()).add((sketch, record_id(rec)))
        return numbers
    mine, yours = new_numbers(left, right), new_numbers(right, left)
    collided = sorted(n for n in yours if n in mine and yours[n] != mine[n])
    if not collided:
        return []
    top = 0
    named = set()
    for version in (base, ours, theirs):
        for op, _ in version[2].values():
            for _, rec in dimension_records(op):
                top = max(top, record_num(rec))
            named_numbers(op, named)
    top = max([top, *named])
    renames, owners = {}, {}
    for n in collided:
        top += 1
        renames[n] = top
        for owner in yours[n] - mine[n]:
            owners[owner] = top
    theirs_new = [key for key in right if key not in left]
    targets = []
    for key in theirs_new:
        op = right[key][0]
        target = key if op.get("op") in ("sketch", "feature", "param") else op.get("target") if op.get("op") == "edit" else None
        if target and target not in targets and target in theirs[2]:
            targets.append(target)
    digest_ids = sorted(theirs_new)
    ts = max((str(right[key][0].get("ts", "")) for key in theirs_new), default="")
    out = []
    for target in targets:
        kind = theirs[2][target][0].get("op")
        change = {}
        if kind == "sketch":
            records, more = sketch_state(theirs, target)

            def renumbered(rec):
                rec = dict(rec)
                if dimension_record(rec) and (target, record_id(rec)) in owners:
                    rec = set_num(rec, owners[(target, record_id(rec))])
                if isinstance(rec.get("expr"), str):
                    rec["expr"] = rename_dimensions(rec["expr"], renames)
                return rec
            changed = [new for new, old in ((renumbered(records[i]), records[i]) for i in sorted(records)) if new != old]
            delta = {}
            if changed:
                delta["constraints"] = changed
            now = [renumbered(rec) if isinstance(rec, dict) else rec for rec in more]
            if now != more:
                delta["more_constraints"] = now
            if delta:
                change["geometry_delta"] = delta
        elif kind == "feature":
            for key, value in latest_fields(theirs, target, ("inputs", "suppress_if")).items():
                if rename_strings(value, renames) != value:
                    change[key] = rename_strings(value, renames)
        elif kind == "param":
            value = latest_fields(theirs, target, ("expr",)).get("expr")
            if isinstance(value, str) and rename_dimensions(value, renames) != value:
                change["expr"] = rename_dimensions(value, renames)
        if not change:
            continue
        digest = hashlib.sha256("|".join(["dimensions", target] + digest_ids).encode("utf-8")).hexdigest()
        op = {"op": "edit", "id": str(uuid.UUID(hex=digest[:32], version=4)), "ts": ts, "by": "merge", "target": target, "set": change}
        out.append((op["id"], (op, json.dumps(op, ensure_ascii=False, separators=(",", ":")))))
    return out


def merge(base_path, ours_path, theirs_path):
    base, ours, theirs = [read(path) for path in (base_path, ours_path, theirs_path)]
    if base[1] != ours[1] or base[1] != theirs[1]:
        raise ValueError("document header changed; manual review required")
    removed = set()  # base ops a side deleted for good (no tombstone): gone from the merge
    for version in (ours, theirs):
        for key, value in base[2].items():
            if key not in version[2]:
                removed.add(key)
            elif value[0] != version[2][key][0]:
                raise ValueError("history was rewritten; manual review required")
        if not base[3].keys() <= version[3].keys():
            raise ValueError("body store was pruned; manual review required")
        # Preserving operation order is essential for regeneration and tombstones.
        if [key for key in version[2] if key in base[2]] != [key for key in base[2] if key in version[2]]:
            raise ValueError("operation history was reordered")
    left = {key: value for key, value in ours[2].items() if key not in base[2]}
    right = {key: value for key, value in theirs[2].items() if key not in base[2]}
    for key in left.keys() & right.keys():
        if left[key][0] != right[key][0]:
            raise ValueError(f"conflicting operation ID {key}")
    # What one side deleted, the other changed (an edit, a delete record, a regeneration of it): for review.
    for side, new in ((ours, right), (theirs, left)):
        for key, value in new.items():
            if key in side[2]:
                continue  # new on both sides
            for target in sorted({target for target, _ in effects(value[0])}):
                if target in base[2] and target not in side[2]:
                    raise ValueError(f"operation {target} was deleted on one side and changed on the other; manual review required")
    left_effects = [(target, field, value[0]) for key, value in left.items() if key not in right for target, field in effects(value[0])]
    right_effects = [(target, field, value[0]) for key, value in right.items() if key not in left for target, field in effects(value[0])]
    # Parts lists whose item numbers were settled on both sides merge number by number (merge_numbers).
    both = {(target, field) for target, field, _ in left_effects} & {(target, field) for target, field, _ in right_effects}
    settled = {target for target, field in both
               if field == "numbers" and target in base[2] and base[2][target][0].get("op") == "sheet_item"
               and base[2][target][0].get("kind") == "parts_list"}
    for target, field, op in left_effects:
        for other, other_field, other_op in right_effects:
            if target == other and (field == other_field or "*" in (field, other_field)) and not (
                    field == other_field and effect(op, target, field) == effect(other_op, other, other_field)) and not (
                    field == other_field == "numbers" and target in settled):
                raise ValueError(f"concurrent changes to {target}/{field}; manual review required")
    synthesized = []
    for target in sorted(settled):
        numbers, theirs_now = merge_numbers(base, ours, theirs, target)
        if numbers == [theirs_now[n] for n in sorted(theirs_now)]:
            continue  # theirs' edit comes last in the merged log and says it all
        edits = [op for op, _ in list(left.values()) + list(right.values())
                 if op.get("op") == "edit" and op.get("target") == target and "numbers" in op.get("set", {})]
        digest = hashlib.sha256("|".join([target] + sorted(op["id"] for op in edits)).encode("utf-8")).hexdigest()
        op = {"op": "edit", "id": str(uuid.UUID(hex=digest[:32], version=4)), "ts": max(str(op.get("ts", "")) for op in edits),
              "by": "merge", "target": target, "set": {"numbers": numbers}}
        synthesized.append((op["id"], (op, json.dumps(op, ensure_ascii=False, separators=(",", ":")))))
    ops = {key: value for key, value in ours[2].items() if key not in removed}
    for key, value in theirs[2].items():
        if key in removed:
            continue
        if key in ops and ops[key][0] != value[0]:
            raise ValueError(f"conflicting operation ID {key}")
        ops.setdefault(key, value)
    if [key for key in ops if key in theirs[2]] != [key for key in theirs[2] if key not in removed]:
        raise ValueError("branch operation order conflicts; manual review required")
    synthesized += renumber_dimensions(base, ours, theirs, left, right)
    for key, value in synthesized:
        ops.setdefault(key, value)
    bodies = dict(ours[3])
    for key, value in theirs[3].items():
        bodies.setdefault(key, value)
    version = max(int(item[0][0].split()[1]) for item in (base, ours, theirs))
    header_lines = [f"#opad {version}\n", *ours[0][1:]]
    return "".join(header_lines) + "".join(raw + "\n" for _, raw in ops.values()) + "#bodies\n" + "".join(bodies.values())


def main():
    try:
        if len(sys.argv) != 4:
            raise ValueError(__doc__)
        result = merge(*sys.argv[1:])
        Path(sys.argv[2]).write_text(result, encoding="utf-8", newline="\n")
        return 0
    except (ValueError, KeyError, TypeError, OSError) as error:
        print(f"OPAD merge conflict: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
