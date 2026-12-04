#include "SketchPanel.hpp"
#include "SketchEditor.hpp"
#include "HelpClip.hpp"
#include "KeyText.hpp"
#include "I18n.hpp"
#include "Preferences.hpp"
#include "Units.hpp"
#include "SearchCombo.hpp"
#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QSpinBox>
#include <QPushButton>
#include <QScrollArea>
#include <QTimer>
#include <QSettings>
#include <QSignalBlocker>
#include <QTabWidget>
#include <QTabBar>
#include <QToolButton>
#include <QFontComboBox>
#include <QFileDialog>
#include <QApplication>
#include <QAbstractItemView>
#include <QKeyEvent>
#include <QListWidget>

QList<SketchPanel::Tool> SketchPanel::tools() {
  return {
    {QObject::tr("Create"),"line",QObject::tr("Line")}, {QObject::tr("Create"),"rect",QObject::tr("Rectangle")},
    {QObject::tr("Create"),"crect",QObject::tr("Centre rectangle")}, {QObject::tr("Create"),"circle",QObject::tr("Circle")},
    {QObject::tr("Create"),"circle3",QObject::tr("3-point circle")}, {QObject::tr("Create"),"arc3",QObject::tr("3-point arc")},
    {QObject::tr("Create"),"arcc",QObject::tr("Centre arc")}, {QObject::tr("Create"),"ellipse",QObject::tr("Ellipse")},
    {QObject::tr("Create"),"slot",QObject::tr("Slot")}, {QObject::tr("Create"),"polygon",QObject::tr("Polygon")},
    {QObject::tr("Create"),"spline",QObject::tr("Spline")}, {QObject::tr("Create"),"point",QObject::tr("Point")},
    {QObject::tr("Create"),"rect3",QObject::tr("3-point rectangle")}, {QObject::tr("Create"),"circle2",QObject::tr("2-point circle")},
    {QObject::tr("Create"),"tangent_circle",QObject::tr("Tangent circle")}, {QObject::tr("Create"),"tangent_arc",QObject::tr("Tangent arc")},
    {QObject::tr("Create"),"cslot",QObject::tr("Centre slot")}, {QObject::tr("Create"),"arcslot",QObject::tr("Arc slot")},
    {QObject::tr("Create"),"polygon_outer",QObject::tr("Circumscribed polygon")}, {QObject::tr("Create"),"control_spline",QObject::tr("Control-point spline")},
    {QObject::tr("Create"),"conic",QObject::tr("Conic")}, {QObject::tr("Create"),"text",QObject::tr("Text outlines")},
    {QObject::tr("Modify"),"select",QObject::tr("Select")}, {QObject::tr("Modify"),"trim",QObject::tr("Trim")},
    {QObject::tr("Modify"),"fillet",QObject::tr("Sketch fillet")}, {QObject::tr("Modify"),"mirror",QObject::tr("Mirror")},
    {QObject::tr("Modify"),"offset",QObject::tr("Offset")},
    {QObject::tr("Modify"),"move",QObject::tr("Move")}, {QObject::tr("Modify"),"rotate",QObject::tr("Rotate")}, {QObject::tr("Modify"),"align",QObject::tr("Align")},
    {QObject::tr("Modify"),"scale",QObject::tr("Scale")}, {QObject::tr("Modify"),"copy",QObject::tr("Copy with offset")},
    {QObject::tr("Modify"),"rect_pattern",QObject::tr("Rectangular pattern")}, {QObject::tr("Modify"),"polar_pattern",QObject::tr("Polar pattern")},
    {QObject::tr("Modify"),"split",QObject::tr("Split curve")}, {QObject::tr("Modify"),"extend",QObject::tr("Extend curve")},
    {QObject::tr("Modify"),"break",QObject::tr("Break at intersections")}, {QObject::tr("Modify"),"chamfer",QObject::tr("Chamfer")},
    {QObject::tr("Modify"),"union",QObject::tr("Region union")}, {QObject::tr("Modify"),"subtract",QObject::tr("Region subtract")},
    {QObject::tr("Modify"),"intersect",QObject::tr("Region intersection")}, {QObject::tr("Modify"),"heal",QObject::tr("Heal endpoints")},
    {QObject::tr("Modify"),"explode",QObject::tr("Explode pattern")},
    {QObject::tr("Inspect"),"measure",QObject::tr("Measure")},
    {QObject::tr("Constrain"),"dimension",QObject::tr("Dimension")},
    {QObject::tr("Constrain"),"c:horizontal",QObject::tr("Horizontal")}, {QObject::tr("Constrain"),"c:vertical",QObject::tr("Vertical")},
    {QObject::tr("Constrain"),"c:coincident",QObject::tr("Coincident")}, {QObject::tr("Constrain"),"c:collinear",QObject::tr("Collinear")},
    {QObject::tr("Constrain"),"c:parallel",QObject::tr("Parallel")}, {QObject::tr("Constrain"),"c:perpendicular",QObject::tr("Perpendicular")},
    {QObject::tr("Constrain"),"c:tangent",QObject::tr("Tangent")}, {QObject::tr("Constrain"),"c:equal",QObject::tr("Equal")},
    {QObject::tr("Constrain"),"c:smooth",QObject::tr("Smooth spline join (G2)")},
    {QObject::tr("Constrain"),"c:curvature",QObject::tr("Equal endpoint curvature")},
    {QObject::tr("Constrain"),"c:concentric",QObject::tr("Concentric")}, {QObject::tr("Constrain"),"c:midpoint",QObject::tr("Midpoint")},
    {QObject::tr("Constrain"),"c:symmetric",QObject::tr("Symmetric")}, {QObject::tr("Constrain"),"c:fix",QObject::tr("Fix")}, {QObject::tr("Constrain"),"c:rigid",QObject::tr("Rigid")},
    {QObject::tr("Reference"),"project",QObject::tr("Project")},
    {QObject::tr("Reference"),"intersect_body",QObject::tr("Body-plane intersection")},
    {QObject::tr("Reference"),"silhouette",QObject::tr("Silhouette")},
    {QObject::tr("Reference"),"include3d",QObject::tr("Include reference curves")},
    {QObject::tr("Reference"),"break_link",QObject::tr("Break projection link")},
    {QObject::tr("Images and files"),"image_insert",QObject::tr("Insert image")},
    {QObject::tr("Images and files"),"image_edit",QObject::tr("Transform image")},
    {QObject::tr("Images and files"),"image_calibrate",QObject::tr("Calibrate image")},
    {QObject::tr("Images and files"),"image_trace",QObject::tr("Trace image")},
    {QObject::tr("Images and files"),"image_remove",QObject::tr("Remove image")},
    {QObject::tr("Images and files"),"simplify",QObject::tr("Simplify curves")},
    {QObject::tr("Images and files"),"vector_import",QObject::tr("Import SVG / DXF")},
    {QObject::tr("Images and files"),"vector_export",QObject::tr("Export SVG / DXF")}
  };
}

SketchPanel::SketchPanel(SketchEditor* editor, QWidget* parent) : QWidget(parent), m_editor(editor) {
  auto* layout=new QVBoxLayout(this); layout->setContentsMargins(8,8,8,8); layout->setSpacing(6);
  m_state=new QLabel(this); m_state->setWordWrap(true); layout->addWidget(m_state);
  // Its pages, switched here (TODO 11 wave 3, P6: the tab bar was hidden, so Select, Constraints and Snaps opened only
  // through their own commands): a compact segmented row, the section panel's look.
  auto* switcher=new QWidget(this);switcher->setObjectName("segmented");
  auto* switches=new QHBoxLayout(switcher);switches->setContentsMargins(1,1,1,1);switches->setSpacing(0);
  layout->addWidget(switcher);
  auto* tabs=new QTabWidget(this);m_pages=tabs;tabs->tabBar()->hide();layout->addWidget(tabs,1);
  auto page=[&](const QString& title) {
    auto* scroll=new QScrollArea(tabs); scroll->setWidgetResizable(true); scroll->setFrameShape(QFrame::NoFrame);
    auto* body=new QWidget(scroll); scroll->setWidget(body); tabs->addTab(scroll,title);
    auto* box=new QVBoxLayout(body); box->setContentsMargins(4,8,4,4); return box;
  };
  auto* tool=page(tr("Tool"));
  m_group=new QComboBox(this); m_tools=new QComboBox(this);
  for(const auto& t:tools()) if(m_group->findText(t.group)<0) m_group->addItem(t.group);
  m_group->hide();m_tools->hide();
  m_guide=new ToolGuide(this);tool->addWidget(m_guide);connect(m_guide,&ToolGuide::resized,this,&SketchPanel::contentChanged);
  m_steps=new ToolStepsPanel(this);m_steps->setSummary({},{},{});tool->addWidget(m_steps);
  m_fields=new QFormLayout; tool->addLayout(m_fields);
  // The chain tools' Apply is Done (Enter): it ends the chain and keeps the tool.
  auto* apply=new QPushButton(tr("Apply"),this); apply->setObjectName("primary"); apply->setProperty("sketchApply",true); layout->addWidget(apply);m_apply=apply;
  connect(tabs,&QTabWidget::currentChanged,apply,[apply](int index){apply->setVisible(index==0);});
  // A tool normally used once closes after its Apply (sketchkeys::afterApply); Shift held with the click keeps it.
  apply->installEventFilter(this);
  connect(apply,&QPushButton::clicked,this,[this]{m_editor->applyTool(std::exchange(m_applyShift,false));keysToView();});
  m_keepHint=new QLabel(this);m_keepHint->setObjectName("secondary");m_keepHint->setProperty("sketchKeepHint",true);m_keepHint->setWordWrap(true);
  layout->addWidget(m_keepHint);
  connect(tabs,&QTabWidget::currentChanged,this,[this]{refresh();});
  m_precise=new QWidget(this);auto* precise=new QFormLayout(m_precise);tool->addWidget(m_precise);
  m_coordinates=new QComboBox(this); m_coordinates->addItems({tr("Absolute coordinates"),tr("Relative coordinates"),tr("Polar: length and angle")});
  m_u=new QLineEdit("0",this); m_v=new QLineEdit("0",this); m_u->setObjectName("sketchPreciseU");
  precise->addRow(tr("Input"),m_coordinates); precise->addRow(tr("X / length"),m_u); precise->addRow(tr("Y / angle"),m_v);
  auto* place=new QPushButton(tr("Place point"),this); precise->addRow(place);
  auto submit=[this] { m_editor->placePrecise(m_u->text(),m_v->text(),m_coordinates->currentIndex()); };
  connect(place,&QPushButton::clicked,this,submit); connect(m_v,&QLineEdit::returnPressed,this,submit);
  tool->addStretch();
  auto* selection=page(tr("Select"));
  auto* filter=new QComboBox(this);filter->setAccessibleName(tr("Filter"));  // what a pick or a window may select (no form label: named for screen readers)
  for(const auto& [id,title]:QList<QPair<QString,QString>>{{"all",tr("All geometry")},{"point",tr("Points")},{"line",tr("Lines")},{"arc",tr("Arcs and circles")},{"spline",tr("Splines")},{"construction",tr("Construction")},{"constraint",tr("Constraints")},{"dimension",tr("Dimensions")}}) filter->addItem(title,id);
  selection->addWidget(filter);
  connect(filter,&QComboBox::currentIndexChanged,this,[this,filter]{m_editor->m_selectionFilter=filter->currentData().toString();});
  auto button=[&](QVBoxLayout* box,const QString& title,auto fn) {auto* b=new QPushButton(title,this);box->addWidget(b);connect(b,&QPushButton::clicked,this,fn);};
  button(selection,tr("Select connected chain"),[this]{m_editor->selectConnected();});
  button(selection,tr("Select all of type"),[this]{m_editor->selectType();});
  button(selection,tr("Construction"),[this]{m_editor->toggleConstruction();});
  button(selection,tr("Find open ends"),[this]{m_editor->findOpenVertices();});
  button(selection,tr("Spline node weights"),[this]{m_editor->editSplineNode();});
  button(selection,tr("Delete curve node"),[this]{m_editor->deleteNode();});
  button(selection,tr("Delete"),[this]{m_editor->deleteSelection();});
  selection->addStretch();
  auto* constraints=page(tr("Constraints"));
  // Their badges in the view (UI-24): off, only those in conflict or selected show.
  m_showConstraints=new QCheckBox(tr("Show constraints"),this);m_showConstraints->setObjectName("sketch-showConstraints");constraints->addWidget(m_showConstraints);
  m_showConstraints->setToolTip(tr("Constraint badges and coincidence dots in the view; off, only those in conflict or selected show"));
  connect(m_showConstraints,&QCheckBox::toggled,this,[this](bool on){m_editor->setShowConstraints(on);});
  auto* constraintFilter=new QLineEdit(this);constraintFilter->setPlaceholderText(tr("Filter constraints"));constraints->addWidget(constraintFilter);
  m_constraints=new QTreeWidget(this);m_constraints->setRootIsDecorated(false);m_constraints->setColumnCount(3);
  m_constraints->setHeaderLabels({tr("ID"),tr("Type"),tr("Value")}); m_constraints->setColumnWidth(0,45);m_constraints->setColumnWidth(1,105);
  constraints->addWidget(m_constraints,1);
  connect(constraintFilter,&QLineEdit::textChanged,this,[this](const QString& text){m_editor->m_constraintFilter=text;m_editor->rebuild();for(int i=0;i<m_constraints->topLevelItemCount();++i) {auto* r=m_constraints->topLevelItem(i);r->setHidden(!r->text(1).contains(text,Qt::CaseInsensitive));}});
  connect(m_constraints,&QTreeWidget::itemSelectionChanged,this,[this] {
    if(m_refreshing || !m_constraints->currentItem()) return;
    m_editor->invalidatePreview();m_editor->m_sel={m_constraints->currentItem()->data(0,Qt::UserRole).toInt()};m_editor->rebuild();
  });
  button(constraints,tr("Driving / reference"),[this]{m_editor->toggleReference();});
  button(constraints,tr("Edit dimension"),[this]{if(m_editor->m_sel.size()==1) m_editor->editDimension(m_editor->m_sel.front(),false);});
  button(constraints,tr("Delete"),[this]{m_editor->deleteSelection();});
  auto* settings=page(tr("Snaps"));
  auto* section=new QCheckBox(tr("Section at sketch plane"),this);settings->addWidget(section);
  connect(section,&QCheckBox::toggled,this,[this](bool on){auto normal=m_editor->m_frame.normal();for(auto& v:normal)v=-v;if(on)m_editor->m_viewport->setSection(true,m_editor->m_frame.origin,normal,false);else m_editor->m_viewport->restoreSection(m_editor->m_sectionBefore);});
  for(const auto& [key,title]:QList<QPair<QString,QString>>{{"endpoint",tr("Endpoints")},{"midpoint",tr("Midpoints")},{"center",tr("Centres")},{"quadrant",tr("Quadrants")},{"intersection",tr("Intersections")},{"apparent",tr("Apparent intersections")},{"perpendicular",tr("Perpendicular")},{"tangent",tr("Tangent")},{"nearest",tr("Nearest on curve")},{"grid",tr("Grid snapping")},{"angle",tr("Angle increments")},{"inference",tr("Automatic constraints")}}) {
    auto* check=new QCheckBox(title,this);check->setObjectName("snap-"+key);settings->addWidget(check);
    if(key=="grid") {  // the same switch as F9 (view.gridSnap), not a second one that also had to be on
      Viewport* view=m_editor->m_viewport;check->setChecked(view->gridSnap());
      connect(check,&QCheckBox::toggled,view,&Viewport::setGridSnap);
      connect(view,&Viewport::gridSnapChanged,check,[check](bool on){QSignalBlocker block(check);check->setChecked(on);});
      continue;
    }
    preferences::bind(check,"sketch/snap/"+key,true);  // one more face of the setting: Preferences and Polar (angle) follow, the editor reads it again
  }
  // A size or an angle typed while drawing holds what it made (UI-17).
  auto* keep=new QCheckBox(tr("Typed values become dimensions"),this);keep->setObjectName("input-addDimensions");settings->addWidget(keep);
  keep->setToolTip(tr("A length, size or angle typed while drawing stays as a driving dimension (an axis angle as horizontal or vertical)"));
  keep->setChecked(QSettings().value("sketch/input/addDimensions",true).toBool());
  connect(keep,&QCheckBox::toggled,this,[](bool on){QSettings().setValue("sketch/input/addDimensions",on);});
  auto* advanced=new QFormLayout;settings->addLayout(advanced);
  auto* angle=new QDoubleSpinBox(this);angle->setObjectName("sketch-angleStep");angle->setRange(1,90);advanced->addRow(tr("Angle step"),angle);
  preferences::bind(angle,"sketch/angleStep",15.0);
  auto* tolerance=new QLineEdit(QSettings().value("sketch/tolerance","1e-8").toString(),this);advanced->addRow(tr("Solver tolerance"),tolerance);
  connect(tolerance,&QLineEdit::editingFinished,this,[tolerance]{bool ok=false;double v=tolerance->text().toDouble(&ok);if(ok && v>=1e-12 && v<=1e-2) {QSettings().setValue("sketch/tolerance",v);preferences::changed("sketch/tolerance");}else tolerance->setText(QSettings().value("sketch/tolerance","1e-8").toString());});
  auto* iterations=new QSpinBox(this);iterations->setRange(1,1000);advanced->addRow(tr("Solver iterations"),iterations);
  preferences::bind(iterations,"sketch/iterations",100);settings->addStretch();
  for(int i=0;i<tabs->count();++i) {
    auto* b=new QToolButton(switcher);b->setObjectName("segmentPrimary");b->setText(tabs->tabText(i));b->setCheckable(true);b->setChecked(i==0);
    b->setAutoRaise(true);b->setFixedHeight(24);b->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);b->setFocusPolicy(Qt::NoFocus);
    b->setProperty("sketchPage",i);switches->addWidget(b,1);
    connect(b,&QToolButton::clicked,this,[this,i]{showPage(i);});
  }
  connect(tabs,&QTabWidget::currentChanged,switcher,[switcher](int index){for(auto* b:switcher->findChildren<QToolButton*>())b->setChecked(b->property("sketchPage").toInt()==index);});
  m_status=new QLabel(this);m_status->setWordWrap(true);layout->addWidget(m_status);
  auto* footer=new QHBoxLayout;layout->addLayout(footer);
  // Finish sketch lives in the ribbon, next to Cancel sketch. The footer is Backspace and Esc as buttons (UI-20): Undo
  // point takes the last point of the step in progress back and never leaves the tool, Close tool is Esc until the tool
  // is closed (a chain keeps its segments, a shape not made yet is dropped). They hand the keyboard back to the view.
  m_undoPoint=new QPushButton(this);m_undoPoint->setObjectName("sketchUndoPoint");
  m_closeTool=new QPushButton(tr("Close tool   Esc"),this);m_closeTool->setObjectName("sketchCloseTool");
  m_undoPoint->setToolTip(tr("Takes the last point or pick back; the tool stays (Backspace)"));
  m_closeTool->setToolTip(tr("Leaves the tool. Esc ends the current chain or step first, a second Esc leaves the tool"));
  for(auto* b:{m_undoPoint,m_closeTool})b->setFocusPolicy(Qt::NoFocus);
  footer->addWidget(m_undoPoint);footer->addStretch();footer->addWidget(m_closeTool);
  connect(m_undoPoint,&QPushButton::clicked,this,[this]{m_editor->undoPoint();keysToView();});
  connect(m_closeTool,&QPushButton::clicked,this,[this]{m_editor->closeTool();keysToView();});
  connect(editor,&SketchEditor::status,m_status,&QLabel::setText);
  connect(editor,&SketchEditor::changed,this,&SketchPanel::refresh);
  // A tool shows its own page; when it ends, the page the user had opened comes back (the constraint list stays).
  connect(editor,&SketchEditor::toolChanged,this,[this]{m_pages->setCurrentIndex(m_editor->tool()=="select"?m_userPage:0);refresh();});
  connect(editor,&SketchEditor::workflowChanged,this,&SketchPanel::refresh);
  connect(units::notifier(),&units::Notifier::changed,this,[this]{m_editor->m_panelFieldsDirty=true;refresh();});  // values and defaults in the shown unit
  connect(m_group,&QComboBox::currentIndexChanged,this,&SketchPanel::chooseGroup);
  connect(m_tools,&QComboBox::currentIndexChanged,this,&SketchPanel::chooseTool);
  chooseGroup();
}

void SketchPanel::chooseGroup() {
  QSignalBlocker block(m_tools);m_tools->clear();
  for(const auto& t:tools()) if(t.group==m_group->currentText()) m_tools->addItem(t.label,t.id);
  if(!m_refreshing)chooseTool();
}
void SketchPanel::chooseTool() {if(!m_refreshing && m_tools->currentIndex()>=0)m_editor->setTool(m_tools->currentData().toString());}
QList<ToolStep> SketchPanel::steps() const {return m_editor->toolSteps();}
void SketchPanel::buildFields() {
  while(m_fields->rowCount()) m_fields->removeRow(0);
  auto field=[&](const QString& key,const QString& label,const QString& value) {
    auto* edit=new QLineEdit(m_editor->option(key,value),this);edit->setObjectName("sketchOption-"+key);m_fields->addRow(label,edit);
    // The offset's distance typed here holds its sides, as typed by the arrow (holdOffsetSides: before the new value goes in).
    connect(edit,&QLineEdit::textChanged,this,[this,key](const QString& text){if(key=="distance")m_editor->holdOffsetSides();m_editor->m_options[key]=text;m_editor->scheduleToolPreview();});
    // Enter in a value field applies, as Enter in the view does, when the tool has what it applies to (the guides of the
    // node weights and Transform image type here and press Enter); a QLineEdit lets Return go nowhere. From the event loop:
    // applying rebuilds these fields.
    connect(edit,&QLineEdit::returnPressed,this,[editor=m_editor]{QTimer::singleShot(0,editor,[editor]{if(editor->active() && editor->appliesOnEnter())editor->done();});});
  };
  if(m_shown=="polygon" || m_shown=="polygon_outer")field("sides",tr("Number of sides:"),"6");
  if(m_shown=="fillet" || m_shown=="tangent_circle")field("radius",tr("Radius"),"2 mm");
  if(m_shown=="arcslot")field("width",tr("Slot width"),"2 mm");
  if(m_shown=="conic")field("rho",tr("Conic rho (0 to 1)"),"0.5");
  if(m_shown=="control_spline")field("degree",tr("Spline degree"),"3");
  if(m_shown=="text") {
    field("text",tr("Text"),"OPAD");field("height",tr("Text height"),"10 mm");
    auto* style=new QComboBox(this);style->addItem(tr("Outline font"),"outline");style->addItem(tr("Single-stroke font"),"stroke");style->addItem(tr("Built-in block letters"),"block");style->setCurrentIndex(style->findData(m_editor->option("textStyle","outline")));m_fields->addRow(tr("Style"),style);
    auto* font=new QFontComboBox(this);font->setCurrentFont(QFont(m_editor->option("font","Arial")));m_fields->addRow(tr("Font"),font);
    // The built-in letters have no font to choose: the list is off for them (it looked like it applied).
    font->setEnabled(style->currentData().toString()=="outline");
    connect(style,&QComboBox::currentIndexChanged,this,[this,style,font]{m_editor->m_options["textStyle"]=style->currentData().toString();font->setEnabled(style->currentData().toString()=="outline");});
    connect(font,&QFontComboBox::currentFontChanged,this,[this](const QFont& f){m_editor->m_options["font"]=f.family();});
  }
  auto choice=[&](const QString& key,const QString& label,const QList<QPair<QString,QString>>& choices) {
    auto* combo=new QComboBox(this);for(const auto& [id,text]:choices)combo->addItem(text,id);
    combo->setCurrentIndex(std::max(0,combo->findData(m_editor->option(key,choices.front().first))));m_fields->addRow(label,combo);
    connect(combo,&QComboBox::currentIndexChanged,this,[this,key,combo]{m_editor->m_options[key]=combo->currentData().toString();m_editor->scheduleToolPreview();if(key=="projectionPick")m_editor->referenceHover();});
  };
  if(m_shown=="project"||m_shown=="intersect_body"||m_shown=="silhouette"||m_shown=="include3d") {
    // Intersect with plane and Silhouette take whole bodies (referenceHover): no filter to choose there.
    if(m_shown=="project"||m_shown=="include3d")choice("projectionPick",tr("Pick filter"),{{"edge",tr("Edges")},{"face",tr("Faces")},{"vertex",tr("Vertices")},{"body",tr("Bodies")}});
    // Sources accumulate (TODO 11 wave 3, P4): clicks in the view and this list add them, a picked one again drops it; the
    // list below shows them, Enter or Apply adds them all.
    auto* sources=new QComboBox(this);sources->setObjectName("sketchSourceAdd");sources->addItem(tr("Pick in the view, or add one here"),QString());
    auto add=[&](const QString& label,const opad::json& source){sources->addItem(label,QString::fromStdString(source.dump()));};
    for(const auto& id:m_editor->m_doc->scene.all_bodies())add(m_editor->m_doc->nodeName(id),{{"body",id},{"kind","body"}});
    for(const auto& sk:m_editor->m_doc->scene.sketches)if(sk.id!=m_editor->m_id)add(QString::fromStdString(sk.name),{{"sketch",sk.id}});
    for(const auto& feature:m_editor->m_doc->scene.features)if(feature.result.contains("axis"))add(QString::fromStdString(feature.name),{{"feature",feature.id}});
    for(const auto* axis:{"x","y","z"})add(tr("Origin axis %1").arg(axis),{{"base",axis}});
    m_fields->addRow(tr("Add source"),sources);
    search_combo::enable(sources);  // bodies, sketches, axes: typed to find one
    connect(sources,&QComboBox::activated,this,[this,sources](int index){
      const QString source=sources->itemData(index).toString();
      {QSignalBlocker block(sources);sources->setCurrentIndex(0);}
      if(!source.isEmpty())QTimer::singleShot(0,m_editor,[editor=m_editor,source]{editor->toggleSource(source);});  // it rebuilds this panel
    });
    auto* list=new QListWidget(this);list->setObjectName("sketchSources");list->setSelectionMode(QAbstractItemView::NoSelection);list->setFocusPolicy(Qt::NoFocus);
    connect(list,&QListWidget::itemDoubleClicked,this,[this](QListWidgetItem* row){const QString source=row->data(Qt::UserRole).toString();if(!source.isEmpty())QTimer::singleShot(0,m_editor,[editor=m_editor,source]{editor->toggleSource(source);});});
    m_fields->addRow(tr("Sources"),list);  // filled by refresh(), as the picks change
    choice("projectionLinked",tr("Link behavior"),{{"1",tr("Associative link")},{"0",tr("Editable copy")}});
  }
  auto fileField=[&](const QString& key,bool image,bool save) {
    auto* row=new QWidget(this);auto* box=new QHBoxLayout(row);box->setContentsMargins(0,0,0,0);auto* path=new QLineEdit(m_editor->option(key),row);path->setReadOnly(true);auto* browse=new QPushButton(tr("Browse"),row);box->addWidget(path,1);box->addWidget(browse);m_fields->addRow(tr("File"),row);
    connect(browse,&QPushButton::clicked,this,[this,key,image,save,path]{const auto filter=image?tr("Images (*.png *.jpg *.jpeg *.bmp)"):tr("SVG (*.svg);;DXF (*.dxf)");const auto file=save?QFileDialog::getSaveFileName(this,tr("Export sketch"),path->text(),filter):QFileDialog::getOpenFileName(this,tr("Choose source file"),path->text(),filter);if(!file.isEmpty()){path->setText(file);m_editor->m_options[key]=file;m_editor->invalidatePreview();}});
  };
  if(m_shown=="image_insert"){fileField("imageFile",true,false);field("imageWidth",tr("Image width"),"100 mm");}
  if(m_shown.startsWith("image_")&&m_shown!="image_insert") {
    auto* images=new QComboBox(this);for(const auto& image:m_editor->m_sk.images)images->addItem(tr("Image %1").arg(image.at("id").get<int>()),QString::number(image.at("id").get<int>()));
    if(m_shown=="image_trace")for(const auto& [canvas,name]:m_editor->planeCanvases())images->addItem(tr("Canvas %1").arg(name),QString::fromStdString("canvas:"+canvas));  // image canvases on this plane
    const QString current=m_editor->option("imageId",m_editor->m_sk.images.empty()?"0":QString::number(m_editor->m_sk.images.back().at("id").get<int>()));
    int at=images->findData(current);if(at<0&&m_shown=="image_trace"&&images->count()>0){at=0;m_editor->m_options["imageId"]=images->itemData(0).toString();}
    images->setCurrentIndex(at);m_fields->addRow(tr("Backdrop"),images);const int id=current.toInt();
    search_combo::enable(images);
    connect(images,&QComboBox::currentIndexChanged,this,[this,images]{m_editor->m_options["imageId"]=images->currentData().toString();m_editor->invalidatePreview();m_editor->m_panelFieldsDirty=true;refresh();});
    if(m_shown=="image_edit") {
      for(const auto& image:m_editor->m_sk.images)if(image.at("id").get<int>()==id) {
        m_editor->m_options["imageX"]=units::editable(units::Kind::Length,image.at("position")[0].get<double>());m_editor->m_options["imageY"]=units::editable(units::Kind::Length,image.at("position")[1].get<double>());
        m_editor->m_options["imageWidth"]=units::editable(units::Kind::Length,image.at("width").get<double>());m_editor->m_options["imageAngle"]=units::editable(units::Kind::Angle,image.value("angle",0.0)*180/M_PI);m_editor->m_options["imageOpacity"]=QString::number(image.value("opacity",.5));
      }
      field("imageX",tr("X position"),"0 mm");field("imageY",tr("Y position"),"0 mm");field("imageWidth",tr("Image width"),"100 mm");field("imageAngle",tr("Rotation"),"0 deg");field("imageOpacity",tr("Opacity (0 to 1)"),"0.5");
    }
  }
  if(m_shown=="image_calibrate")field("knownDistance",tr("Known distance"),"10 mm");
  if(m_shown=="image_trace") {
    field("threshold",tr("Threshold (0 to 255)"),"128");field("smoothing",tr("Smoothing (0 to 10 pixels)"),"1");field("noise",tr("Minimum area in pixels"),"8");field("traceTolerance",tr("Trace tolerance in pixels"),"0.75");field("cornerAngle",tr("Preserve corners above (degrees)"),"60");choice("invert",tr("Foreground"),{{"0",tr("Dark")},{"1",tr("Light")}});
  }
  if(m_shown=="vector_import"||m_shown=="vector_export")fileField("vectorFile",false,m_shown=="vector_export");
  if(m_shown=="vector_import"||m_shown=="simplify")field("curveTolerance",tr("Curve tolerance"),"0.01 mm");
  if(QStringList{"image_trace","project","intersect_body","silhouette","include3d","offset","move","rotate","align","scale","copy","mirror","rect_pattern","polar_pattern","union","subtract","intersect","heal","chamfer","simplify"}.contains(m_shown)) {
    auto* preview=new QPushButton(tr("Preview"),this);m_fields->addRow(preview);connect(preview,&QPushButton::clicked,m_editor,&SketchEditor::previewTool);
  }
  if(m_shown=="offset") {
    field("distance",tr("Distance"),"5 mm");choice("corners",tr("Corners"),{{"round",tr("Round")},{"sharp",tr("Sharp")}});
    // Rigid offset (the default): the copy keeps its distance to the chain and moves with it; double-click its label to
    // change the distance.
    choice("relation",tr("Relationship"),{{"rigid",tr("Rigid offset")},{"none",tr("None (plain copy)")}});
  }
  if(QStringList{"offset","move","copy","rotate","align","scale","mirror","rect_pattern","polar_pattern","c:rigid"}.contains(m_shown)) {
    // The tool's own (offset: on): ticking it for one tool left the others as they were.
    auto* chain=new QCheckBox(tr("Select connected chain on click"),this);chain->setObjectName("sketchOption-chain");chain->setChecked(m_editor->chainOnClick());m_fields->addRow(chain);
    connect(chain,&QCheckBox::toggled,this,[this](bool on){m_editor->m_options["chain:"+m_shown]=on?"1":"0";});
  }
  if(QStringList{"select","offset","move","rotate","align","scale","copy","rect_pattern","polar_pattern","break","explode","mirror","break_link"}.contains(m_shown)) {
    // The window a drag on nothing draws (every tool that takes it): a box or a freehand lasso; rightwards on screen selects
    // what lies wholly inside, leftwards what it touches. One choice for all of them, remembered.
    auto* shape=new QComboBox(this);shape->setObjectName("sketchOption-selectShape");
    shape->addItem(tr("Box"),"box");shape->addItem(tr("Lasso"),"lasso");
    shape->setCurrentIndex(std::max(0,shape->findData(m_editor->selectShape())));m_fields->addRow(tr("Selection window"),shape);
    shape->setToolTip(tr("Drag on empty space: rightwards selects what lies wholly inside, leftwards what it touches."));
    connect(shape,&QComboBox::currentIndexChanged,this,[this,shape]{
      const QString id=shape->currentData().toString();
      m_editor->m_options["selectShape"]=id;QSettings().setValue("sketch/selectShape",id);
    });
  }
  if(m_shown=="move"||m_shown=="copy") {
    auto* mode=new QComboBox(this);mode->setObjectName("sketchOption-moveMode");mode->addItem(tr("X and Y offsets"),"xy");mode->addItem(tr("Distance and angle"),"polar");
    mode->setCurrentIndex(std::max(0,mode->findData(m_editor->option("moveMode","xy"))));m_fields->addRow(tr("Offset by"),mode);
    connect(mode,&QComboBox::currentIndexChanged,this,[this,mode]{QTimer::singleShot(0,this,[this,polar=mode->currentData().toString()=="polar"]{m_editor->setAngled(polar);});});
    if(m_editor->option("moveMode","xy")=="polar"){field("moveDistance",tr("Distance"),"10 mm");field("moveAngle",tr("Angle"),"0 deg");}
    else {field("dx",tr("X offset"),"10 mm");field("dy",tr("Y offset"),"0 mm");}
    if(m_shown=="copy")field("copies",tr("Copies"),"1");
  }
  if(m_shown=="rect_pattern") {field("dx",tr("X offset"),"10 mm");field("dy",tr("Y offset"),"10 mm");}  // as the pattern takes them (applyModify)
  if(m_shown=="rotate"||m_shown=="scale"||m_shown=="polar_pattern") {field("cx",tr("Centre X"),"0 mm");field("cy",tr("Centre Y"),"0 mm");}
  if(m_shown=="rotate"||m_shown=="polar_pattern")field("angle",tr("Angle"),m_shown=="rotate"?"45 deg":"360 deg");
  if(m_shown=="scale")field("scale",tr("Scale factor"),"2");
  if(m_shown=="rect_pattern"||m_shown=="polar_pattern")field("count",tr("Count"),"3");
  if(m_shown=="rect_pattern")field("rows",tr("Rows"),"1");
  if(m_shown=="chamfer") {
    auto* mode=new QComboBox(this);mode->setObjectName("sketchOption-chamferMode");mode->addItem(tr("Two distances"),"distance");mode->addItem(tr("Distance and angle"),"angle");
    mode->setCurrentIndex(std::max(0,mode->findData(m_editor->option("chamferMode","distance"))));m_fields->addRow(tr("Chamfer by"),mode);
    connect(mode,&QComboBox::currentIndexChanged,this,[this,mode]{QTimer::singleShot(0,this,[this,angled=mode->currentData().toString()=="angle"]{m_editor->setAngled(angled);});});
    field("first",tr("First distance"),"2 mm");
    if(m_editor->option("chamferMode","distance")=="angle")field("chamferAngle",tr("Angle to the first line"),"45 deg");else field("second",tr("Second distance"),"2 mm");
  }
  if(m_shown=="heal")field("healTolerance",tr("Gap tolerance"),"0.05 mm");
  if(m_shown=="align") {
    // Vertical or horizontal: the line picked is enough; along another line: that line is picked next (alignClick).
    choice("alignTo",tr("Align the line"),{{"vertical",tr("Vertical")},{"horizontal",tr("Horizontal")},{"parallel",tr("Parallel to a line")},{"collinear",tr("Onto a line")}});
    auto* hold=new QCheckBox(tr("Keep it aligned (adds a constraint)"),this);hold->setObjectName("sketchOption-alignHold");hold->setChecked(m_editor->option("alignHold","0")=="1");m_fields->addRow(hold);
    connect(hold,&QCheckBox::toggled,this,[this](bool on){m_editor->m_options["alignHold"]=on?"1":"0";});
  }
  if(m_shown=="mirror") {
    choice("mirrorAxis",tr("Mirror axis"),{{"picked",tr("Picked line")},{"x",tr("X axis")},{"y",tr("Y axis")}});
    auto* pick=new QPushButton(tr("Pick mirror line"),this);m_fields->addRow(pick);
    connect(pick,&QPushButton::clicked,this,[this]{m_editor->m_options["mirrorStage"]="axis";m_editor->m_options["mirrorAxis"]="picked";m_editor->toolPrompt();});
    // What the mirror makes: a copy held symmetric (the default), a plain copy, or the curves themselves flipped; remembered.
    const QString result=m_editor->mirrorResult()==opad::design::MirrorResult::Copy?"copy":m_editor->mirrorResult()==opad::design::MirrorResult::Flip?"flip":"symmetric";
    auto* outcome=new QComboBox(this);outcome->setObjectName("sketchOption-mirrorResult");
    outcome->addItem(tr("Copy, kept symmetric"),"symmetric");outcome->addItem(tr("Plain copy"),"copy");outcome->addItem(tr("Flip the original"),"flip");
    outcome->setCurrentIndex(std::max(0,outcome->findData(result)));m_fields->addRow(tr("Result"),outcome);
    connect(outcome,&QComboBox::currentIndexChanged,this,[this,outcome]{
      const QString id=outcome->currentData().toString();
      m_editor->m_options["mirrorResult"]=id;QSettings().setValue("sketch/mirrorResult",id);m_editor->scheduleToolPreview();
    });
  }
  if(m_shown=="node") {
    field("weight",tr("Node weight"),"1");field("incoming",tr("Incoming handle weight"),"1");field("outgoing",tr("Outgoing handle weight"),"1");
  }
  if(m_shown=="dimension") {
    if(!m_editor->m_dimEditing)choice("dimensionType",tr("Dimension type"),{{"auto",tr("Automatic")},{"distance",tr("Aligned distance")},{"hdistance",tr("Horizontal distance")},{"vdistance",tr("Vertical distance")},{"angle",tr("Angle")},{"radius",tr("Radius")},{"diameter",tr("Diameter")},{"arc_length",tr("Arc length")},{"major_radius",tr("Major radius")},{"minor_radius",tr("Minor radius")}});
    else field("expression",tr("Expression"),m_editor->m_dimEdit?m_editor->m_dimEdit->text():"10 mm");
    auto* reference=new QCheckBox(tr("Reference dimension"),this);m_fields->addRow(reference);
    reference->setChecked(m_editor->option("reference","0")=="1");
    if(auto* c=m_editor->m_sk.constraint(m_editor->m_dimEditing))reference->setChecked(c->reference);
    connect(reference,&QCheckBox::toggled,this,[this](bool on){m_editor->m_options["reference"]=on?"1":"0";});
  }
}
void SketchPanel::refresh() {
  if(!m_editor->active())return;
  m_refreshing=true;
  const QString tool=m_editor->tool();
  m_precise->setVisible(QStringList{"line","rect","crect","circle","circle2","circle3","arc3","arcc","polygon","polygon_outer","slot","cslot","arcslot","ellipse","spline","control_spline","point","text","conic","rect3"}.contains(tool));
  bool listed=false;
  for(const auto& t:tools())if(t.id==tool) {
    {QSignalBlocker block(m_group);m_group->setCurrentText(t.group);}chooseGroup();
    QSignalBlocker block(m_tools);m_tools->setCurrentIndex(m_tools->findData(tool));listed=true;break;
  }
  if(!listed){QSignalBlocker block(m_tools);m_tools->setCurrentIndex(-1);}  // paste, copy with base point: not the last tool's name
  if(m_shown!=tool)m_guide->setCommand("sketch."+QString(tool).replace(':','.'));
  if(m_shown!=tool || m_editor->m_panelFieldsDirty) {m_shown=tool;m_editor->m_panelFieldsDirty=false;buildFields();}
  if(auto* list=findChild<QListWidget*>("sketchSources")) {  // a reference tool's sources, one row each
    QStringList shown;for(int i=0;i<list->count();++i)if(const QString s=list->item(i)->data(Qt::UserRole).toString();!s.isEmpty())shown<<s;
    if(shown!=m_editor->m_sources || !list->count()) {
      list->clear();
      for(const auto& source:m_editor->m_sources){auto* row=new QListWidgetItem(m_editor->sourceLabel(source),list);row->setData(Qt::UserRole,source);row->setToolTip(tr("Double-click to drop it"));}
      if(m_editor->m_sources.isEmpty())list->addItem(tr("No source picked yet"));
      list->setFixedHeight(list->sizeHintForRow(0)*std::clamp(int(m_editor->m_sources.size()),1,4)+2*list->frameWidth()+2);
    }
  }
  for(auto* edit:findChildren<QLineEdit*>())if(edit->objectName().startsWith("sketchOption-") && !edit->hasFocus()) {
    const auto key=edit->objectName().mid(13);if(m_editor->m_options.contains(key)){QSignalBlocker block(edit);edit->setText(m_editor->option(key));}
  }
  {
    using namespace sketchkeys;
    const State keys=m_editor->keyState();const Back back=backspace(keys);const bool chain=chainTool(keys.tool);
    m_apply->setText(chain?tr("Done   Enter"):tr("Apply"));m_apply->setEnabled(!chain || enter(keys)!=Enter::None);
    const bool closes=closesAfterApply(keys.tool);
    m_keepHint->setVisible(closes && m_pages->currentIndex()==0);
    if(closes)m_keepHint->setText(tr("The tool closes after Apply. %1 or %2+click on Apply keeps it open for another use (with nothing to apply, %1 repeats the last command).").arg(keys::fixedText("shiftEnter"),keys::fixedText("shift")));
    m_apply->setToolTip(closes?tr("Applies and closes the tool; with %1 held it stays open").arg(keys::fixedText("shift")):QString());
    m_undoPoint->setText(back==Back::UndoPick?tr("Undo pick   ⌫"):tr("Undo point   ⌫"));
    m_undoPoint->setEnabled(back==Back::UndoPoint || back==Back::UndoPick);
    m_undoPoint->setVisible(tool!="select");m_closeTool->setVisible(tool!="select");
  }
  const QList<ToolStep> now=steps();
  m_steps->setSteps(now,{});
  m_guide->setWaiting(int(std::find_if(now.begin(),now.end(),[](const ToolStep& s){return s.picked.isEmpty();})-now.begin()),int(now.size()));
  fitSteps();
  {QSignalBlocker block(m_showConstraints);m_showConstraints->setChecked(m_editor->showConstraints());}
  m_state->setText((m_editor->visible()?QString():tr("This sketch is hidden. Show it in the browser to see your edits.")+"\n")+(m_editor->modified()?tr("Modified sketch"):tr("Sketch"))+(m_editor->dof()==0?tr(" · fully defined"):tr(" · %1 degrees of freedom").arg(m_editor->dof())));
  const int selected=m_constraints->currentItem()?m_constraints->currentItem()->data(0,Qt::UserRole).toInt():0;
  m_constraints->clear();
  for(const auto& c:m_editor->m_sk.constraints) {
    auto* row=new QTreeWidgetItem(m_constraints);row->setData(0,Qt::UserRole,c.id);
    row->setText(0,c.is_dimension()?SketchEditor::dimensionName(c):QString::number(c.id));
    {  // The type's id is data; untranslated it is shown as a word ("point_on_curve" -> "Point on curve")
      const QString id=QString::fromLatin1(opad::design::SkConstraint::type_name(c.type));QString type=i18n::t(id);
      if(type==id){type.replace('_',' ');if(!type.isEmpty())type[0]=type[0].toUpper();}
      row->setText(1,type);
    }
    if(c.is_dimension())row->setText(2,m_editor->dimensionText(c));
    row->setHidden(!row->text(1).contains(m_editor->m_constraintFilter,Qt::CaseInsensitive));
    if(m_editor->m_conflicts.count(c.id)){  // the colour and a mark and words (UI-124)
      row->setText(1,"! "+row->text(1));row->setForeground(1,theme::current().error);
      row->setToolTip(1,tr("In conflict with the others: the last change was refused"));
    }
    if(c.id==selected)m_constraints->setCurrentItem(row);
  }
  m_refreshing=false;
  // Rebuilt fields after an edit: the panel was fitted to the old ones and cut the new off. A turn later: Qt shows new
  // children of a visible widget by a queued call, and until then the layout counts them as hidden.
  QTimer::singleShot(0,this,[this]{emit contentChanged();});
}
void SketchPanel::showPage(int page){m_userPage=page;m_pages->setCurrentIndex(page);refresh();}
QString SketchPanel::pageTitle(int page) const {return m_pages->tabText(page);}
bool SketchPanel::eventFilter(QObject* o,QEvent* e) {
  // Which modifiers the click on Apply had (its clicked() signal does not say): a mouse release, or Space let go on it.
  if(o==m_apply && (e->type()==QEvent::MouseButtonRelease || e->type()==QEvent::KeyRelease))
    m_applyShift=static_cast<QInputEvent*>(e)->modifiers().testFlag(Qt::ShiftModifier);
  return QWidget::eventFilter(o,e);
}
// The steps' own scroll area as tall as its rows at the width they get, so none hides under the fields (UI-25).
void SketchPanel::fitSteps() {
  const int width=m_steps->isVisible()?m_steps->width():this->width()-28;
  m_steps->setFixedHeight(m_steps->stepsHeight(std::max(160,width))+2);
}
void SketchPanel::resizeEvent(QResizeEvent* e){QWidget::resizeEvent(e);if(m_editor->active())fitSteps();}
void SketchPanel::keysToView() {
  QWidget* view=m_editor->m_viewport;
  if(!view->isVisible())return;
  view->activateWindow();view->setFocus(Qt::OtherFocusReason);
}
void SketchPanel::keyPressEvent(QKeyEvent* e) {
  // Backspace and Enter that no field took (a button or a check box had the keyboard): the sketch's keys, as in the
  // view. A text field keeps them (Backspace edits it, Enter there places the typed point).
  QWidget* focus=QApplication::focusWidget();
  const bool typing=qobject_cast<QLineEdit*>(focus) || qobject_cast<QAbstractSpinBox*>(focus) || qobject_cast<QComboBox*>(focus) || qobject_cast<QAbstractItemView*>(focus);
  const int key=e->key();
  if(!typing && (key==Qt::Key_Backspace || key==Qt::Key_Return || key==Qt::Key_Enter) && m_editor->sketchKey(e))return e->accept();
  QWidget::keyPressEvent(e);
}
QSize SketchPanel::toolSizeHint(int width) const {
  if(m_pages->currentIndex()!=0)return {width,440};
  // The panel as laid out at this width, with the scrolled tool page at its full height. A fixed allowance for the
  // rest cut off a tool's last fields (Project's Preview) once its prompt wrapped to two lines.
  const int w=std::max(120,width>0?width:340);
  QLayout* box=layout();
  const int outer=box->hasHeightForWidth()?box->heightForWidth(w):box->sizeHint().height();
  const auto* page=qobject_cast<QScrollArea*>(m_pages->widget(0));
  const QWidget* body=page?page->widget():nullptr;
  const int inner=!body?0:body->hasHeightForWidth()?body->heightForWidth(w-8):body->sizeHint().height();
  return {width,std::clamp(outer-m_pages->sizeHint().height()+inner+8,300,640)};
}
