"""gui_benches case of File size (app/DocSizeArea.cpp): a document holding a point-cloud import (about 12 MB of points) and a
cylinder whose diameter parameter changed once (its first result superseded). The bench removes the cloud's import step
for good as the timeline's Delete does, checks that File size lists the cloud first as unused, cleans up as one undo step,
undoes and redoes it, saves, and compares the file on disk with what the panel said."""
import random


def cloud_xyz(path, points=300000):
    rng = random.Random(7)
    with open(path, "w", encoding="ascii", newline="\n") as out:
        for _ in range(points):
            out.write("%.4f %.4f %.4f\n" % (rng.uniform(0, 80), rng.uniform(0, 60), rng.uniform(0, 20)))


def scan_removed(root, document):
    path = root / "docsize.opad"
    if path.exists():
        path.unlink()  # the bench saves into it: made anew each run
    cloud = root / "docsize-cloud.xyz"
    if not cloud.exists():
        cloud_xyz(cloud)
    return document("docsize", ("import", "--file", str(cloud)),
                    ("param", "--name", "dia", "--expr", "20 mm"),
                    ("feature", "--kind", "cylinder", "--inputs", '{"diameter":"dia","height":"10 mm"}'),
                    ("param", "--name", "dia", "--expr", "24 mm"))


CASES = [
    ("docsize", scan_removed, {"OPAD_BENCH_DOCSIZE": "{prefix}"}),
]
