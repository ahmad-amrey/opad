#pragma once
// File size (command file.size, app/DocSizeArea.cpp): what makes the open .opad big, entry by entry, and Clean up as one
// undoable step (opad/doc_size.hpp: analysed and planned on a worker, AppDocument::commitBodyCleanup). The Commit dialog
// warns about files near or over GitHub's 100 MB (addCommitCheck) and offers this panel.
#include <QString>
#include <QStringList>
#include <functional>

#include "Git.hpp"

class AppDocument;
class JobRunner;
class QBoxLayout;
class QListWidget;
class QPushButton;
class QWidget;

namespace docsizeui {

// Adds the size warning to the Commit dialog `dialog` at `at` in `layout`: for the ticked files of `files` (paths relative
// to `top`; the document's is measured as its save would write it when it has unsaved changes) at or over 50 MB, measured
// on a worker, again when the ticks change. Over 100 MB `run` reads "Commit anyway". Its Reduce file size button closes
// the dialog and calls `reduce`.
void addCommitCheck(QWidget* dialog, QBoxLayout* layout, int at, QListWidget* files, QPushButton* run, AppDocument* doc, const QString& documentPath,
                    const git::Context& c, const QString& top, JobRunner* jobs, std::function<void()> reduce);

}  // namespace docsizeui
