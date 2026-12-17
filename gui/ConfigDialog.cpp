/*
* Copyright 2026 Forschungszentrum Jülich
*
* Licensed under the Apache License, Version 2.0 (the "License");
* you may not use this file except in compliance with the License.
* You may obtain a copy of the License at
*
*    https://www.apache.org/licenses/LICENSE-2.0
*
* Unless required by applicable law or agreed to in writing, software
* distributed under the License is distributed on an "AS IS" BASIS,
* WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
* See the License for the specific language governing permissions and
* limitations under the License.
*
*/

#include "ConfigDialog.h"
#include "../core/Config.h"
#include "../util/GpuInfo.h"
#include "../util/LaMaInpainting.h"

#include <QTabWidget>
#include <QCheckBox>
#include <QSlider>
#include <QSpinBox>
#include <QDoubleSpinBox>
#include <QLineEdit>
#include <QComboBox>
#include <QPushButton>
#include <QFormLayout>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGroupBox>
#include <QLabel>
#include <QDialogButtonBox>
#include <QTimer>
#include <QFileDialog>
#include <QMessageBox>
#include <QColorDialog>
#include <QColor>
#include <QFileInfo>

// ---------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------

static int s_lastTabIndex = 0;

// SpinBox that jumps from 0 to 20 on the first step up, and back to 0 on step down from 1.
class CursorSizeSpinBox : public QSpinBox
{
    bool m_snapping = false;
    int  m_prev     = 0;
public:
    explicit CursorSizeSpinBox(QWidget* parent = nullptr) : QSpinBox(parent) {
        // Catch any input path (button, keyboard, wheel) that lands in the dead zone 1–19.
        connect(this, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int v) {
            if ( m_snapping ) return;
            if ( v > 0 && v < 20 ) {
                m_snapping = true;
                setValue( m_prev == 0 ? 20 : 0 );
                m_snapping = false;
                return;
            }
            m_prev = v;
        });
    }
    void stepBy(int steps) override {
        if ( value() == 0 && steps > 0 ) { setValue(20); return; }
        if ( value() == 1 && steps < 0 ) { setValue(0);  return; }
        QSpinBox::stepBy(steps);
    }
};

static void styleColorButton(QPushButton* btn, const QString& colorName)
{
    QColor c(colorName);
    if (!c.isValid()) c = Qt::gray;
    btn->setStyleSheet(QString("QPushButton { background-color:%1; border:1px solid #555; }")
                       .arg(c.name()));
    btn->setText(QString());
    btn->setFixedSize(40, 22);
}

// ---------------------------------------------------------------------------
// constructor
// ---------------------------------------------------------------------------

ConfigDialog::ConfigDialog(QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Configuration"));
    setMinimumWidth(800);

    setStyleSheet(
        "QCheckBox::indicator {"
        "  width: 13px; height: 13px;"
        "  border: 2px solid #888888;"
        "  border-radius: 3px;"
        "  background-color: #2a2a2a;"
        "}"
        "QCheckBox::indicator:unchecked:hover {"
        "  border-color: #aaaaaa;"
        "  background-color: #3a3a3a;"
        "}"
        "QCheckBox::indicator:checked {"
        "  border-color: #aaaaaa;"
        "  background-color: #2a2a2a;"
        "  image: url(:/icons/icons/check.svg);"
        "}"
        "QCheckBox::indicator:checked:hover {"
        "  border-color: #cccccc;"
        "}"
        "QCheckBox:disabled {"
        "  color: #555555;"
        "}"
        "QCheckBox::indicator:disabled {"
        "  border-color: #444444;"
        "  background-color: #1e1e1e;"
        "}"
        "QCheckBox::indicator:checked:disabled {"
        "  border-color: #444444;"
        "  background-color: #1e1e1e;"
        "  image: url(:/icons/icons/check_disabled.svg);"
        "}"
        "QLabel:disabled {"
        "  color: #555555;"
        "}"
    );

    QTabWidget* tabs = new QTabWidget(this);
    tabs->addTab(buildMainTab(),        tr("Main"));
    tabs->addTab(buildCageTab(),        tr("Cage"));
    tabs->addTab(buildScaleTab(),       tr("Scale"));
    tabs->addTab(buildLassoTab(),       tr("Lasso"));
    tabs->addTab(buildPolygonTab(),     tr("Polygon"));
    tabs->addTab(buildImageLayerTab(),  tr("ImageLayer"));
    tabs->addTab(buildModelsTab(),      tr("Models"));
    tabs->setCurrentIndex(s_lastTabIndex);
    connect(tabs, &QTabWidget::currentChanged, [](int idx){ s_lastTabIndex = idx; });

    // button row
    QPushButton* loadBtn    = new QPushButton(tr("Load"),    this);
    QPushButton* saveBtn    = new QPushButton(tr("Save As"), this);
    QPushButton* defaultBtn = new QPushButton(tr("Default"), this);
    QPushButton* closeBtn   = new QPushButton(tr("Close"),   this);

    QHBoxLayout* btnRow = new QHBoxLayout;
    btnRow->addWidget(loadBtn);
    btnRow->addWidget(saveBtn);
    btnRow->addWidget(defaultBtn);
    btnRow->addStretch();
    btnRow->addWidget(closeBtn);

    QVBoxLayout* main = new QVBoxLayout(this);
    main->addWidget(tabs);
    main->addLayout(btnRow);

    connect(saveBtn,    &QPushButton::clicked, this, &ConfigDialog::onSave);
    connect(loadBtn,    &QPushButton::clicked, this, &ConfigDialog::onLoad);
    connect(defaultBtn, &QPushButton::clicked, this, &ConfigDialog::onDefault);
    connect(closeBtn,   &QPushButton::clicked, this, &QDialog::accept);

    loadFromStyle();

    m_liveUpdateTimer = new QTimer(this);
    m_liveUpdateTimer->setSingleShot(true);
    m_liveUpdateTimer->setInterval(100);
    connect(m_liveUpdateTimer, &QTimer::timeout, this, [this] {
        applyToStyle();
        emit settingsApplied();
    });
    const auto scheduleUpdate = [this] {
        if (m_liveConfigUpdate->isChecked())
            m_liveUpdateTimer->start();
        else
            m_liveUpdateTimer->stop();
    };
    for (auto* editor : tabs->findChildren<QCheckBox*>())
        connect(editor, &QCheckBox::toggled, this, scheduleUpdate);
    for (auto* editor : tabs->findChildren<QComboBox*>())
        connect(editor, &QComboBox::currentIndexChanged, this, scheduleUpdate);
    for (auto* editor : tabs->findChildren<QSpinBox*>())
        connect(editor, &QSpinBox::valueChanged, this, scheduleUpdate);
    for (auto* editor : tabs->findChildren<QDoubleSpinBox*>())
        connect(editor, &QDoubleSpinBox::valueChanged, this, scheduleUpdate);
    for (auto* editor : tabs->findChildren<QLineEdit*>()) {
        if (!qobject_cast<QAbstractSpinBox*>(editor->parentWidget()))
            connect(editor, &QLineEdit::textChanged, this, scheduleUpdate);
    }
}

// ---------------------------------------------------------------------------
// tab builders
// ---------------------------------------------------------------------------

QWidget* ConfigDialog::buildMainTab()
{
    QWidget* w = new QWidget;
    QFormLayout* f = new QFormLayout(w);
    f->setRowWrapPolicy(QFormLayout::WrapLongRows);

    auto row = [&](const QString& label, QWidget* widget, const QString& tip) {
        auto* lbl = new QLabel(label);
        lbl->setToolTip(tip);
        widget->setToolTip(tip);
        f->addRow(lbl, widget);
    };

    m_enableLogging = new QCheckBox;
    row(tr("Enable logging"), m_enableLogging,
        tr("Enables debug logging output to the console."));

    m_windowSize = new QComboBox;
    m_windowSize->addItems({"default","maximum","fullscreen","mni"});
    row(tr("Window size"), m_windowSize,
        tr("Initial window size at startup: default, maximum, fullscreen, or predefined mni layout."));

    m_binaryMasking = new QCheckBox;
    row(tr("Binary masking"), m_binaryMasking,
        tr("Restricts mask values to 0 or 1 (binary on/off) instead of continuous values."));

    m_compactPolygonLayers = new QCheckBox;
    row(tr("Compact polygon layers"), m_compactPolygonLayers,
        tr("Save eligible polygon layers without embedded image data. Loading rebuilds them from the main image and polygon history."));

    m_saveCageWarpCache = new QCheckBox;
    row(tr("Save Cage Warp cache"), m_saveCageWarpCache,
        tr("Store the calculated warp images for faster project loading. Disable to save disk space and recalculate the warps when opening the project."));

    m_crosshair = new QCheckBox;
    row(tr("Crosshair"), m_crosshair,
        tr("Shows a crosshair overlay at the cursor position in the image view."));

    m_showDocksAtStartup = new QCheckBox;
    row(tr("Show docks at startup"), m_showDocksAtStartup,
        tr("Open the configured dock panels when the application starts."));

    m_showOverviewMap = new QCheckBox;
    row(tr("Show Overview dock"), m_showOverviewMap,
        tr("Include the Overview panel when opening the docks."));

    m_showHistogram = new QCheckBox;
    row(tr("Show Color Correction dock"), m_showHistogram,
        tr("Include the histogram and color correction panel when opening the docks."));

    m_liveConfigUpdate = new QCheckBox;
    row(tr("Apply changes immediately"), m_liveConfigUpdate,
        tr("Preview changes in the editor while this dialog is open."));

    m_cursorSize = new CursorSizeSpinBox; m_cursorSize->setRange(0, 128);
    m_cursorSize->setSpecialValueText(tr("0 (system default)"));
    row(tr("Cursor size"), m_cursorSize,
        tr("Size of the custom cursor in pixels. 0 = use the system default cursor without any override."));

    // color rows
    m_cursorFillColor = new QLineEdit;
    m_cursorFillBtn   = new QPushButton;
    connect(m_cursorFillBtn, &QPushButton::clicked, this, [this]{ pickColor(m_cursorFillColor, m_cursorFillBtn); });
    {
        QHBoxLayout* hl = new QHBoxLayout; hl->setContentsMargins(0,0,0,0); hl->addWidget(m_cursorFillColor); hl->addWidget(m_cursorFillBtn);
        QWidget* cw = new QWidget; cw->setLayout(hl);
        row(tr("Cursor fill color"), cw, tr("Fill color of the brush preview cursor circle."));
    }

    m_cursorBorderColor = new QLineEdit;
    m_cursorBorderBtn   = new QPushButton;
    connect(m_cursorBorderBtn, &QPushButton::clicked, this, [this]{ pickColor(m_cursorBorderColor, m_cursorBorderBtn); });
    {
        QHBoxLayout* hl = new QHBoxLayout; hl->setContentsMargins(0,0,0,0); hl->addWidget(m_cursorBorderColor); hl->addWidget(m_cursorBorderBtn);
        QWidget* cw = new QWidget; cw->setLayout(hl);
        row(tr("Cursor border color"), cw, tr("Border color of the brush preview cursor circle."));
    }

    m_githubBaseUrl = new QLineEdit;
    m_githubBaseUrl->setPlaceholderText("https://raw.githubusercontent.com/...");
    row(tr("GitHub base URL (github://)"), m_githubBaseUrl,
        tr("Base URL used to resolve github:// protocol paths when loading remote resources."));

    // Brightness/contrast sliders disabled — too slow and incorrect with multiple layers.
    // TODO: re-enable once applyDisplayAdjustments() is optimized.
    // auto makeSliderRow = [&](const QString& label, const QString& tip, QSlider*& slider) { ... };
    // makeSliderRow(tr("Brightness"), ..., m_brightnessSlider);
    // makeSliderRow(tr("Contrast"),   ..., m_contrastSlider);

    return w;
}

QWidget* ConfigDialog::buildCageTab()
{
    QWidget* w = new QWidget;
    QFormLayout* f = new QFormLayout(w);
    f->setRowWrapPolicy(QFormLayout::WrapLongRows);

    auto row = [&](const QString& label, QWidget* widget, const QString& tip) {
        auto* lbl = new QLabel(label);
        lbl->setToolTip(tip);
        widget->setToolTip(tip);
        f->addRow(lbl, widget);
    };

    using QuadModel = EditorStyle::QuadModel;
    using QuadInterpolation = EditorStyle::QuadInterpolation;
    m_quadModel = new QComboBox;
    m_quadModel->addItem(tr("Homographic quads"), int(QuadModel::HomographicQuads));
    m_quadModel->addItem(tr("Bilinear quads"), int(QuadModel::BilinearQuads));
    m_quadModel->addItem(tr("Triangles"), int(QuadModel::Triangles));
    row(tr("Quad model (CPU)"), m_quadModel,
        tr("Geometry used for each cell in the CPU cage warp. Homographic quads use a projective interior "
           "with shared linear edges. Triangles meet at the center of each convex cell."));

    m_quadInterpolation = new QComboBox;
    m_quadInterpolation->addItem(tr("Nearest"), int(QuadInterpolation::Nearest));
    m_quadInterpolation->addItem(tr("Linear"), int(QuadInterpolation::Linear));
    m_quadInterpolation->addItem(tr("Bicubic (Mitchell–Netravali)"), int(QuadInterpolation::MitchellNetravali));
    row(tr("Quad interpolation"), m_quadInterpolation,
        tr("Pixel sampling used for CPU and OpenGL cage warps."));

    m_gpu = new QCheckBox;
    row(tr("Use GPU"), m_gpu,
        tr("Enables GPU-accelerated cage warp rendering via OpenGL."));

    m_gpuCatmullRom = new QCheckBox;
    row(tr("GPU Catmull-Rom interpolation"), m_gpuCatmullRom,
        tr("Uses Catmull-Rom spline interpolation on the GPU for smoother warp results."));

    m_liveWarp = new QCheckBox;
    row(tr("Live warp (GPU only)"), m_liveWarp,
        tr("Updates the warp result interactively while dragging control points (requires GPU)."));

    // Store label widgets so we can gray them out together with the checkboxes
    m_gpuCatmullRomLabel = qobject_cast<QLabel*>(f->labelForField(m_gpuCatmullRom));
    m_liveWarpLabel      = qobject_cast<QLabel*>(f->labelForField(m_liveWarp));

    // Disable GPU-dependent options until "Use GPU" is checked
    m_gpuCatmullRom->setEnabled(false);
    m_liveWarp->setEnabled(false);
    if (m_gpuCatmullRomLabel) m_gpuCatmullRomLabel->setEnabled(false);
    if (m_liveWarpLabel)      m_liveWarpLabel->setEnabled(false);

    connect(m_gpu, &QCheckBox::toggled, this, [this](bool checked) {
        m_gpuCatmullRom->setEnabled(checked);
        m_liveWarp->setEnabled(checked);
        if (m_gpuCatmullRomLabel) m_gpuCatmullRomLabel->setEnabled(checked);
        if (m_liveWarpLabel)      m_liveWarpLabel->setEnabled(checked);
    });

    m_noSelfIntersection = new QCheckBox;
    row(tr("No self-intersection"), m_noSelfIntersection,
        tr("Prevents cage control points from crossing each other during warping."));

    m_cpRadius = new QSpinBox; m_cpRadius->setRange(1, 32);
    row(tr("Control point radius"), m_cpRadius,
        tr("Display radius of cage control point handles in pixels."));

    m_hoverCircleRadius = new QSpinBox;
    m_hoverCircleRadius->setRange(0, 128);
    row(tr("Hover circle radius"), m_hoverCircleRadius,
        tr("Radius in pixels of the yellow circle shown when hovering over a cage control point. Set to 0 to hide it."));

    m_hideControlPointWhileDragging = new QCheckBox;
    row(tr("Hide control point while dragging"), m_hideControlPointWhileDragging,
        tr("Hides the grabbed cage control point and its hover circle until the mouse button is released."));

    auto makeColorRow = [&](const QString& label, const QString& tip, QLineEdit*& edit, QPushButton*& btn) {
        edit = new QLineEdit; btn = new QPushButton;
        connect(btn, &QPushButton::clicked, this, [this, edit, btn]{ pickColor(edit, btn); });
        QHBoxLayout* hl = new QHBoxLayout; hl->setContentsMargins(0,0,0,0); hl->addWidget(edit); hl->addWidget(btn);
        QWidget* cw = new QWidget; cw->setLayout(hl);
        row(label, cw, tip);
    };
    makeColorRow(tr("Control point color"), tr("Color used to draw cage control point handles."),
                 m_cpColor, m_cpColorBtn);
    makeColorRow(tr("Grid color"), tr("Color of the cage grid lines."),
                 m_gridColor, m_gridColorBtn);
    makeColorRow(tr("Cage warp color"), tr("Color of the cage warp boundary outline."),
                 m_cageColor, m_cageColorBtn);

    m_cageGridWidth = new QSpinBox; m_cageGridWidth->setRange(0, 20);
    m_cageGridWidth->setSpecialValueText(tr("0 (cosmetic 1px)"));
    row(tr("Grid line width"), m_cageGridWidth,
        tr("Line width of the cage warp grid in pixels. 0 = cosmetic (always 1px on screen)."));

    m_cageGridCols = new QSpinBox; m_cageGridCols->setRange(3, 33); m_cageGridCols->setSingleStep(1);
    row(tr("Grid columns"), m_cageGridCols,
        tr("Number of columns in the cage control grid."));

    m_squareCageQuads = new QCheckBox;
    row(tr("Square quads (auto rows)"), m_squareCageQuads,
        tr("Automatically sets the number of rows so each cage quad is approximately square."));

    if ( !GpuInfo::query().available ) {
        const QString noGpuTip = tr("No OpenGL context available on this system");
        for ( QWidget* gw : { (QWidget*)m_gpu, (QWidget*)m_gpuCatmullRom, (QWidget*)m_liveWarp } ) {
            gw->setEnabled(false);
            gw->setToolTip(noGpuTip);
        }
    }

    return w;
}

QWidget* ConfigDialog::buildScaleTab()
{
    QWidget* w = new QWidget;
    QFormLayout* f = new QFormLayout(w);

    auto row = [&](const QString& label, QWidget* widget, const QString& tip) {
        auto* lbl = new QLabel(label);
        lbl->setToolTip(tip);
        widget->setToolTip(tip);
        f->addRow(lbl, widget);
    };

    m_handleColor    = new QLineEdit;
    m_handleColorBtn = new QPushButton;
    connect(m_handleColorBtn, &QPushButton::clicked, this, [this]{ pickColor(m_handleColor, m_handleColorBtn); });
    {
        QHBoxLayout* hl = new QHBoxLayout; hl->setContentsMargins(0,0,0,0); hl->addWidget(m_handleColor); hl->addWidget(m_handleColorBtn);
        QWidget* cw = new QWidget; cw->setLayout(hl);
        row(tr("Handle color"), cw, tr("Color of the scale and rotate transform handles."));
    }

    m_handleSize = new QSpinBox; m_handleSize->setRange(1, 64);
    row(tr("Handle size"), m_handleSize,
        tr("Size of the scale and rotate transform handles in pixels."));

    return w;
}

QWidget* ConfigDialog::buildLassoTab()
{
    QWidget* w = new QWidget;
    QFormLayout* f = new QFormLayout(w);

    auto row = [&](const QString& label, QWidget* widget, const QString& tip) {
        auto* lbl = new QLabel(label);
        lbl->setToolTip(tip);
        widget->setToolTip(tip);
        f->addRow(lbl, widget);
    };

    m_lassoColor    = new QLineEdit;
    m_lassoColorBtn = new QPushButton;
    connect(m_lassoColorBtn, &QPushButton::clicked, this, [this]{ pickColor(m_lassoColor, m_lassoColorBtn); });
    {
        QHBoxLayout* hl = new QHBoxLayout; hl->setContentsMargins(0,0,0,0); hl->addWidget(m_lassoColor); hl->addWidget(m_lassoColorBtn);
        QWidget* cw = new QWidget; cw->setLayout(hl);
        row(tr("Lasso color"), cw, tr("Color of the freehand lasso selection outline."));
    }

    m_lassoWidth = new QSpinBox; m_lassoWidth->setRange(0, 20);
    row(tr("Lasso width"), m_lassoWidth,
        tr("Line width of the lasso selection outline in pixels."));

    return w;
}

QWidget* ConfigDialog::buildPolygonTab()
{
    QWidget* w = new QWidget;
    QFormLayout* f = new QFormLayout(w);

    auto row = [&](const QString& label, QWidget* widget, const QString& tip) {
        auto* lbl = new QLabel(label);
        lbl->setToolTip(tip);
        widget->setToolTip(tip);
        f->addRow(lbl, widget);
    };

    m_polygonWidth = new QSpinBox; m_polygonWidth->setRange(0, 50);
    row(tr("Polygon width"), m_polygonWidth,
        tr("Line width of the polygon outline in pixels."));

    m_polygonHandleSize = new QSpinBox; m_polygonHandleSize->setRange(1, 64);
    row(tr("Handle size"), m_polygonHandleSize,
        tr("Size of polygon vertex handles in pixels."));

    m_polygonHandleColor    = new QLineEdit;
    m_polygonHandleColorBtn = new QPushButton;
    connect(m_polygonHandleColorBtn, &QPushButton::clicked, this, [this]{ pickColor(m_polygonHandleColor, m_polygonHandleColorBtn); });
    {
        QHBoxLayout* hl = new QHBoxLayout; hl->setContentsMargins(0,0,0,0); hl->addWidget(m_polygonHandleColor); hl->addWidget(m_polygonHandleColorBtn);
        QWidget* cw = new QWidget; cw->setLayout(hl);
        row(tr("Handle color"), cw, tr("Color of the polygon vertex handles."));
    }
    return w;
}

QWidget* ConfigDialog::buildImageLayerTab()
{
    QWidget* w = new QWidget;
    QFormLayout* f = new QFormLayout(w);
    f->setRowWrapPolicy(QFormLayout::WrapLongRows);

    auto row = [&](const QString& label, QWidget* widget, const QString& tip) {
        auto* lbl = new QLabel(label);
        lbl->setToolTip(tip);
        widget->setToolTip(tip);
        f->addRow(lbl, widget);
    };

    m_boundingBoxWidth = new QSpinBox; m_boundingBoxWidth->setRange(0, 20);
    m_boundingBoxWidth->setSpecialValueText(tr("0 (cosmetic 1px)"));
    row(tr("Bounding box line width"), m_boundingBoxWidth,
        tr("Line width of the layer bounding box in pixels. 0 = cosmetic (always 1px on screen)."));

    m_integerMoveOnly = new QCheckBox;
    row(tr("Integer move only"), m_integerMoveOnly,
        tr("Restricts layer movement to whole pixel positions only."));

    m_overlayOpacity = new QDoubleSpinBox;
    m_overlayOpacity->setRange(0.0, 1.0); m_overlayOpacity->setSingleStep(0.05); m_overlayOpacity->setDecimals(2);
    row(tr("Overlay opacity"), m_overlayOpacity,
        tr("Opacity of the semi-transparent red overlay shown when Ctrl+dragging a layer."));

    m_rotationStep = new QDoubleSpinBox;
    m_rotationStep->setRange(0.01, 90.0); m_rotationStep->setSingleStep(0.5); m_rotationStep->setDecimals(2);
    row(tr("Rotation single step"), m_rotationStep,
        tr("Angle increment per step when rotating a layer with the rotation handle, in degrees."));

    m_handleRadius = new QDoubleSpinBox;
    m_handleRadius->setRange(1.0, 50.0); m_handleRadius->setSingleStep(0.5); m_handleRadius->setDecimals(1);
    row(tr("Handle radius"), m_handleRadius,
        tr("Radius of the rotation and scale transform handles in pixels."));

    m_shading = new QComboBox;
    m_shading->addItem(tr("flat"), int(Qt::FastTransformation));
    m_shading->addItem(tr("smooth"), int(Qt::SmoothTransformation));
    row(tr("Shading"), m_shading,
        tr("Display filtering for transformed layers: flat (nearest-neighbour) or smooth (bilinear)."));

    m_interpMode = new QComboBox;
    m_interpMode->addItems({"nearest", "linear", "bicubic"});
    row(tr("Interpolation mode"), m_interpMode,
        tr("Pixel interpolation used when scaling or rotating layers: nearest, linear, or bicubic."));

    return w;
}

QWidget* ConfigDialog::buildModelsTab()
{
    QWidget* w = new QWidget;
    QVBoxLayout* vl = new QVBoxLayout(w);
    vl->setAlignment(Qt::AlignTop);

    QGroupBox* gb = new QGroupBox(tr("LaMa inpainting model"));
    QFormLayout* f = new QFormLayout(gb);
    f->setRowWrapPolicy(QFormLayout::WrapLongRows);

    m_lamaModelPath = new QLineEdit;
    m_lamaModelPath->setPlaceholderText(LaMaInpainting::defaultModelPath());
    m_lamaModelPath->setToolTip(tr("Path to the LaMa ONNX model file (lama.onnx). "
                                   "Leave empty to use the default location shown as placeholder."));

    m_lamaModelBrowse = new QPushButton(tr("Browse…"));
    m_lamaModelBrowse->setToolTip(tr("Select the LaMa ONNX model file"));

    QHBoxLayout* hl = new QHBoxLayout;
    hl->setContentsMargins(0,0,0,0);
    hl->addWidget(m_lamaModelPath);
    hl->addWidget(m_lamaModelBrowse);
    QWidget* pathRow = new QWidget;
    pathRow->setLayout(hl);

    m_lamaModelStatus = new QLabel;

    auto updateStatus = [this]() {
        QString path = m_lamaModelPath->text().trimmed();
        if (path.isEmpty()) path = LaMaInpainting::defaultModelPath();
        const bool exists = QFileInfo::exists(path);
        m_lamaModelStatus->setText(exists
            ? tr("<span style='color:#4caf50;'>&#10003; Model file found</span>")
            : tr("<span style='color:#f44336;'>&#10007; Model file not found</span>"));
    };

    connect(m_lamaModelPath, &QLineEdit::textChanged, this, updateStatus);
    connect(m_lamaModelBrowse, &QPushButton::clicked, this, [this, updateStatus]() {
        const QString start = m_lamaModelPath->text().trimmed().isEmpty()
                              ? LaMaInpainting::defaultModelPath()
                              : m_lamaModelPath->text().trimmed();
        const QString path = QFileDialog::getOpenFileName(
            this, tr("Select LaMa ONNX model"), start,
            tr("ONNX model (*.onnx);;All files (*)"));
        if (!path.isEmpty()) {
            m_lamaModelPath->setText(path);
            updateStatus();
        }
    });

    auto* pathLbl = new QLabel(tr("Model path"));
    pathLbl->setToolTip(m_lamaModelPath->toolTip());
    f->addRow(pathLbl, pathRow);
    f->addRow(tr("Status"), m_lamaModelStatus);

    vl->addWidget(gb);
    updateStatus();
    return w;
}

// ---------------------------------------------------------------------------
// load / apply
// ---------------------------------------------------------------------------

void ConfigDialog::loadFromStyle()
{
    updateTitle();
    const EditorStyle& s = EditorStyle::instance();

    // Main
    m_enableLogging->setChecked(s.isLoggingEnabled());
    {
        int idx = m_windowSize->findText(s.windowSize());
        m_windowSize->setCurrentIndex(idx >= 0 ? idx : 0);
    }
    m_binaryMasking->setChecked(s.binaryMasking());
    m_compactPolygonLayers->setChecked(s.compactPolygonLayers());
    m_saveCageWarpCache->setChecked(s.saveCageWarpCache());
    m_crosshair->setChecked(s.crosshair());
    m_showDocksAtStartup->setChecked(s.showDocksAtStartup());
    m_showOverviewMap->setChecked(s.showOverviewMap());
    m_showHistogram->setChecked(s.showHistogram());
    m_liveConfigUpdate->setChecked(s.liveConfigUpdate());
    m_cursorSize->setValue(s.cursorSize());
    m_cursorFillColor->setText(s.cursorFillColor().name());
    styleColorButton(m_cursorFillBtn, s.cursorFillColor().name());
    m_cursorBorderColor->setText(s.cursorBorderColor().name());
    styleColorButton(m_cursorBorderBtn, s.cursorBorderColor().name());
    m_githubBaseUrl->setText(s.githubBaseUrl());

    // Cage
    m_quadModel->setCurrentIndex(m_quadModel->findData(int(s.quadModel())));
    m_quadInterpolation->setCurrentIndex(m_quadInterpolation->findData(int(s.quadInterpolation())));
    m_gpu->setChecked(s.useGPU());
    m_gpuCatmullRom->setChecked(s.gpuCatmullRom());
    m_liveWarp->setChecked(s.liveWarp());
    {
        const bool gpuOn = m_gpu->isChecked() && m_gpu->isEnabled();
        m_gpuCatmullRom->setEnabled(gpuOn);
        m_liveWarp->setEnabled(gpuOn);
        if (m_gpuCatmullRomLabel) m_gpuCatmullRomLabel->setEnabled(gpuOn);
        if (m_liveWarpLabel)      m_liveWarpLabel->setEnabled(gpuOn);
    }
    m_noSelfIntersection->setChecked(s.noSelfIntersection());
    m_cageGridWidth->setValue(s.cageGridWidth());
    m_cageGridCols->setValue(s.cageGridCols());
    m_squareCageQuads->setChecked(s.squareCageQuads());
    m_cpRadius->setValue(s.controlPointRadius());
    m_hoverCircleRadius->setValue(s.cageHoverCircleRadius());
    m_hideControlPointWhileDragging->setChecked(s.hideCageControlPointWhileDragging());
    m_cpColor->setText(s.controlPointColor().name());
    styleColorButton(m_cpColorBtn,   s.controlPointColor().name());
    m_gridColor->setText(s.cageGridColor().name());
    styleColorButton(m_gridColorBtn, s.cageGridColor().name());
    m_cageColor->setText(s.cageWarpColor().name());
    styleColorButton(m_cageColorBtn, s.cageWarpColor().name());

    // Scale
    m_handleColor->setText(s.getHandleColor().name());
    styleColorButton(m_handleColorBtn, s.getHandleColor().name());
    m_handleSize->setValue(s.getHandleSize());

    // Lasso
    m_lassoColor->setText(s.lassoColor().name());
    styleColorButton(m_lassoColorBtn, s.lassoColor().name());
    m_lassoWidth->setValue(s.lassoWidth());

    // Polygon
    m_polygonWidth->setValue(s.polygonWidth());
    m_polygonHandleSize->setValue(s.polygonHandleSize());
    m_polygonHandleColor->setText(s.polygonHandleColor().name());
    styleColorButton(m_polygonHandleColorBtn, s.polygonHandleColor().name());

    // ImageHeader (sliders disabled — see buildMainTab)
    if ( m_brightnessSlider ) m_brightnessSlider->setValue(s.brightness());
    if ( m_contrastSlider )   m_contrastSlider->setValue(s.contrast());

    // Models
    m_lamaModelPath->setText(s.lamaModelPath());

    // ImageLayer
    m_boundingBoxWidth->setValue(s.layerBoundingBoxWidth());
    m_integerMoveOnly->setChecked(s.allowIntegerMoveOnly());
    m_overlayOpacity->setValue(s.layerOverlayOpacity());
    m_rotationStep->setValue(s.rotationSingleStep());
    m_handleRadius->setValue(s.handleRadius());
    m_shading->setCurrentIndex(m_shading->findData(int(s.transformationMode())));
    {
        QString im;
        switch (s.interpolationMode()) {
            case EditorStyle::InterpolationMode::Nearest: im = "nearest"; break;
            case EditorStyle::InterpolationMode::Bicubic: im = "bicubic"; break;
            default:                                      im = "linear";  break;
        }
        int idx = m_interpMode->findText(im);
        m_interpMode->setCurrentIndex(idx >= 0 ? idx : 1);
    }
}

void ConfigDialog::applyToStyle()
{
    EditorStyle& s = EditorStyle::instance();

    // Main
    s.setLoggingEnabled(m_enableLogging->isChecked());
    s.setWindowSize(m_windowSize->currentText());
    s.setBinaryMasking(m_binaryMasking->isChecked());
    s.setCompactPolygonLayers(m_compactPolygonLayers->isChecked());
    s.setSaveCageWarpCache(m_saveCageWarpCache->isChecked());
    s.setCrosshair(m_crosshair->isChecked());
    s.setShowDocksAtStartup(m_showDocksAtStartup->isChecked());
    s.setShowOverviewMap(m_showOverviewMap->isChecked());
    s.setShowHistogram(m_showHistogram->isChecked());
    s.setLiveConfigUpdate(m_liveConfigUpdate->isChecked());
    s.setCursorSize(m_cursorSize->value());
    { QColor c(m_cursorFillColor->text());   if (c.isValid()) s.setCursorFillColor(c); }
    { QColor c(m_cursorBorderColor->text()); if (c.isValid()) s.setCursorBorderColor(c); }
    if (!m_githubBaseUrl->text().isEmpty()) s.setGithubBaseUrl(m_githubBaseUrl->text());

    // Cage
    s.setQuadModel(static_cast<EditorStyle::QuadModel>(m_quadModel->currentData().toInt()));
    s.setQuadInterpolation(static_cast<EditorStyle::QuadInterpolation>(m_quadInterpolation->currentData().toInt()));
    s.setUseGPU(m_gpu->isChecked());
    s.setGpuCatmullRom(m_gpuCatmullRom->isChecked());
    s.setLiveWarp(m_liveWarp->isChecked());
    s.setNoSelfIntersection(m_noSelfIntersection->isChecked());
    s.setCageGridWidth(m_cageGridWidth->value());
    s.setCageGridCols(m_cageGridCols->value());
    s.setSquareCageQuads(m_squareCageQuads->isChecked());
    s.setControlPointRadius(m_cpRadius->value());
    s.setCageHoverCircleRadius(m_hoverCircleRadius->value());
    s.setHideCageControlPointWhileDragging(m_hideControlPointWhileDragging->isChecked());
    { QColor c(m_cpColor->text());   if (c.isValid()) s.setControlPointColor(c); }
    { QColor c(m_gridColor->text()); if (c.isValid()) s.setCageGridColor(c); }
    { QColor c(m_cageColor->text()); if (c.isValid()) s.setCageWarpColor(c); }

    // Scale
    { QColor c(m_handleColor->text()); if (c.isValid()) s.setHandleColor(c); }
    s.setHandleSize(m_handleSize->value());

    // Lasso
    { QColor c(m_lassoColor->text()); if (c.isValid()) s.setLassoColor(c); }
    s.setLassoWidth(m_lassoWidth->value());

    // Polygon
    s.setPolygonWidth(m_polygonWidth->value());
    s.setPolygonHandleSize(m_polygonHandleSize->value());
    { QColor c(m_polygonHandleColor->text()); if (c.isValid()) s.setPolygonHandleColor(c); }

    // ImageHeader (sliders disabled — see buildMainTab)
    if ( m_brightnessSlider ) s.setBrightness(m_brightnessSlider->value());
    if ( m_contrastSlider )   s.setContrast(m_contrastSlider->value());

    // Models
    s.setLamaModelPath(m_lamaModelPath->text().trimmed());

    // ImageLayer
    s.setLayerBoundingBoxWidth(m_boundingBoxWidth->value());
    s.setAllowIntegerMoveOnly(m_integerMoveOnly->isChecked());
    s.setLayerOverlayOpacity(m_overlayOpacity->value());
    s.setRotationSingleStep(m_rotationStep->value());
    s.setHandleRadius(m_handleRadius->value());
    s.setTransformationMode(static_cast<Qt::TransformationMode>(m_shading->currentData().toInt()));
    {
        const QString im = m_interpMode->currentText();
        if (im == "nearest")      s.setInterpolationMode(EditorStyle::InterpolationMode::Nearest);
        else if (im == "bicubic") s.setInterpolationMode(EditorStyle::InterpolationMode::Bicubic);
        else                      s.setInterpolationMode(EditorStyle::InterpolationMode::Linear);
    }
}

// ---------------------------------------------------------------------------
// slots
// ---------------------------------------------------------------------------

void ConfigDialog::done(int result)
{
    m_liveUpdateTimer->stop();
    applyToStyle();
    emit settingsApplied();
    QDialog::done(result);
}

void ConfigDialog::updateTitle()
{
    const QString path = EditorStyle::instance().activeConfigPath();
    if (path.isEmpty())
        setWindowTitle(tr("Configuration"));
    else
        setWindowTitle(tr("Configuration — %1").arg(QFileInfo(path).fileName()));
}

void ConfigDialog::onSave()
{
    applyToStyle();

    const QString current = EditorStyle::instance().path();
    const QString path = QFileDialog::getSaveFileName(
        this, tr("Save config file"), current, tr("INI files (*.ini);;All files (*)"));
    if (path.isEmpty()) return;
    EditorStyle::instance().setPath(path);
    EditorStyle::instance().save();
    updateTitle();
    QMessageBox::information(this, tr("Config saved"), tr("Configuration saved to:\n%1").arg(path));
}

void ConfigDialog::onDefault()
{
    const bool live = m_liveConfigUpdate->isChecked();
    EditorStyle::instance().resetToDefaults();
    loadFromStyle();
    if (live)
        emit settingsApplied();
}

void ConfigDialog::onLoad()
{
    const QString current = EditorStyle::instance().path();
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Load config file"), current, tr("INI files (*.ini);;All files (*)"));
    if (path.isEmpty()) return;
    const bool live = m_liveConfigUpdate->isChecked();
    EditorStyle::instance().load(path);
    loadFromStyle();
    if (live || m_liveConfigUpdate->isChecked()) {
        m_liveUpdateTimer->stop();
        emit settingsApplied();
    }
}

// ---------------------------------------------------------------------------
// color picker helper
// ---------------------------------------------------------------------------

void ConfigDialog::pickColor(QLineEdit* edit, QPushButton* btn)
{
    QColor initial(edit->text());
    if (!initial.isValid()) initial = Qt::white;
    QColor c = QColorDialog::getColor(initial, this, tr("Choose color"));
    if (c.isValid()) {
        edit->setText(c.name());
        styleColorButton(btn, c.name());
    }
}
