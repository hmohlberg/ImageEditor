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

#include "MainWindow.h"
#include "ImageView.h"
#include "ConfigDialog.h"
#include "MessageConsole.h"
#include "../util/CursorUtil.h"
#include "OverviewWidget.h"
#include "HistogramWidget.h"
#include "AboutDialog.h"
#include "LayerEditorView.h"
#ifdef HASTIFF
#include "BigTiffViewer.h"
#include "../core/BigTiffIO.h"
#endif
#ifdef HASHDF5
#include "Hdf5Viewer.h"
#endif

#include "../core/ImageLoader.h"
#include "../core/ImageProcessor.h"
#include "../core/PolygonLayerData.h"
#include "../core/Updater.h"

#include "../layer/LayerItem.h"
#include "../layer/Layer.h"
#include "../layer/CageControlPointItem.h"
#include "../layer/CageOverlayItem.h"
#include "../layer/EditablePolygonItem.h"
#include "../undo/AbstractCommand.h"
#include "../undo/PaintStrokeCommand.h"
#include "../undo/LayerMaskEditCommand.h"
#include "../undo/TransformLayerCommand.h"
#include "../undo/PerspectiveWarpCommand.h"
#include "../undo/DeleteUndoEntryCommand.h"
#include "../undo/LassoCutCommand.h"
#include "../undo/EditablePolygonCommand.h"
#include "../undo/MirrorLayerCommand.h"
#include "../undo/MoveLayerCommand.h"
#include "../undo/CageWarpCommand.h"
#include "../undo/DuplicateLayerCommand.h"
#include "../undo/SetPivotCommand.h"

#include "../util/MaskUtils.h"
#include "../util/ItemDelegate.h"
#include "../util/QWidgetUtils.h"
#include "../util/LaMaInpainting.h"

#ifdef HASITK
 #include "itkMultiThreaderBase.h"
#endif 

#include <algorithm>

// Give each transparent pixel adjacent to an opaque pixel the same RGB (alpha=0)
// so SmoothTransformation bilinear interpolation doesn't introduce white fringing.
// This is re-applied after PNG load because Qt's premultiplied-alpha round-trip
// zeros out the RGB components of transparent pixels.
static void alphaBleedImage( QImage& img )
{
    static const int dx[] = { 1, -1,  0, 0 };
    static const int dy[] = { 0,  0,  1,-1 };
    const int W = img.width(), H = img.height();
    QImage out = img;
    for ( int y = 0; y < H; ++y ) {
        const QRgb* src = reinterpret_cast<const QRgb*>(img.constScanLine(y));
        QRgb*       dst = reinterpret_cast<QRgb*>(out.scanLine(y));
        for ( int x = 0; x < W; ++x ) {
            if ( qAlpha(src[x]) ) continue;
            for ( int d = 0; d < 4; ++d ) {
                int nx = x + dx[d], ny = y + dy[d];
                if ( nx < 0 || ny < 0 || nx >= W || ny >= H ) continue;
                const QRgb* nr = reinterpret_cast<const QRgb*>(img.constScanLine(ny));
                if ( qAlpha(nr[nx]) ) {
                    dst[x] = nr[nx] & 0x00FFFFFFu;
                    break;
                }
            }
        }
    }
    img = out;
}

#include <QCloseEvent>
#include <QMessageBox>
#include <QWidgetAction>
#include <QRegularExpression>
#include <QStyledItemDelegate>
#include <QStandardItemModel>
#include <QSvgRenderer>
#include <QJsonDocument>
#include <QApplication>
#include <QDesktopServices>
#include <QJsonArray>
#include <QMenuBar>
#include <QToolBar>
#include <QStatusBar>
#include <QStyle>
#include <QAction>
#include <QCheckBox>
#include <QHBoxLayout>
#include <QFileDialog>
#include <QSaveFile>
#include <QSet>
#include <QLabel>
#include <QPixmap>
#include <QPainter>
#include <QComboBox>
#include <QSpinBox>
#include <QAbstractSpinBox>
#include <QAbstractItemView>
#include <QKeyEvent>
#include <QSlider>
#include <QPushButton>
#include <QDockWidget>
#include <QColorDialog>
#include <QInputDialog>
#include <QDateTime>
#include <QLineEdit>
#include <QBuffer>
#include <QTimer>
#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QEventLoop>
#include <QSslConfiguration>
#include <QProgressDialog>
#include <QSplitter>
#include <QVBoxLayout>
#include <QFormLayout>
#include <QDialog>
#include <QDialogButtonBox>
#include <QTextEdit>
#include <QTabWidget>
#include <QTreeWidget>
#include <QTableWidget>
#include <QToolButton>
#include <QHeaderView>
#include <QUrlQuery>

#include <iostream>

/* ============================================================
 * Constructor
 * ============================================================ */
MainWindow::MainWindow( const QJsonObject& options, QWidget* parent ) : QMainWindow(parent)
{
  qCDebug(logEditor) << "MainWindow::MainWindow(): Processing...";
  { 
    // connect
    IMainSystem::setInstance(this);
    
    // setup paths
    m_saveJsonPath = options.value("saveJSONPath").toString("");
    QString imagePath = options.value("imagePath").toString("");
    QString historyPath = options.value("historyPath").toString("");
    QString outputPath = options.value("outputPath").toString("");
    QString classPath = options.value("classPath").toString("");
    for ( const auto& v : options.value("fileList").toArray() ) {
        const QJsonObject o = v.toObject();
        m_fileList << FileListEntry{ o.value("title").toString(),
                                     o.value("imagePath").toString(),
                                     o.value("projectPath").toString(),
                                     o.value("comment").toString() };
    }
    bool useVulkan = options.value("vulkan").toBool();
    
    Config::gpuCageWarpProcessing = options.value("gpu").toBool();
    Config::skipValidation = options.value("skipValidation").toBool();
    Config::force = options.value("force").toBool();
    Config::verbose = options.value("verbose").toBool();
    
    // setup Gimp style
    // QCoreApplication::setAttribute(Qt::AA_UseStyleSheetPropagationInWidgetStyles);
    QApplication::setStyle("Fusion");
    qApp->setStyleSheet(R"(
      QMainWindow { background-color: #2a2a2a; }
      QWidget { color: #e0e0e0; background-color: #2a2a2a; }
      QWidget:disabled { color: #606060; }
      QToolBar { background-color: #303030; border-bottom: 1px solid #1e1e1e; spacing: 4px; }
      QToolBar::separator { background-color: #a0a0a0; width: 1px; height: 4px; }
      QToolButton { background-color: #3a3a3a; border: 1px solid #1e1e1e; padding: 4px; }
      QToolButton:hover { background-color: #505050; }
      QToolButton:checked { background-color: #6a6a6a; border: 1px solid #909090; font-weight: bold; }
      QToolButton:checked:hover { background-color: #7a7a7a; }
      QToolButton:disabled { background-color: #2a2a2a; color: #959595; border: 1px solid #222222; }
      QStatusBar { background-color: #303030; border-top: 1px solid #1e1e1e; }
      QStatusBar QLabel { color: #e0e0e0; }
      QSlider::groove:horizontal { height: 4px; background: #1e1e1e; }
      QSlider::handle:horizontal { width: 10px; background: #707070; margin: -4px 0; }
      QComboBox { background-color: #3a3a3a; border: 1px solid #1e1e1e; padding: 3px; }
      QComboBox QAbstractItemView { background-color: #2a2a2a; color: #e0e0e0; border: 
               1px solid #1e1e1e; outline: 0; selection-background-color: #505050; selection-color: #ffffff; }
      QComboBox QAbstractItemView::item { padding: 3px 6px; }
      QListWidget::indicator { width: 12px; height: 12px; border: 1px solid #c0c0c0; border-radius: 3px; background: #222222; }
      QListWidget::indicator:unchecked:hover { border-color: #00cc00; }
      QListWidget::indicator:checked:hover { border-color: #cccc00; background-color: #220000; }
      QListWidget::indicator:checked { image: url(":/icons/icons/check.svg"); }
    )");
    if ( imagePath == "" ) {
      setWindowTitle("ImageEditor - "+historyPath);
    } else {
      setWindowTitle("ImageEditor - "+imagePath);
    }
    
    // >>>
    m_imageView = new ImageView(this);
    m_imageView->setStyleSheet("QGraphicsView { border: none; }");
    QGraphicsScene *scene = m_imageView->getScene();
    scene->setBackgroundBrush(QWidgetUtils::createCheckerBrush());
    m_imageView->setScene(scene);

    m_layerEditorView = new LayerEditorView(this);
    connect(m_layerEditorView, &LayerEditorView::quitRequested,
            this, [this]{
                m_centralStack->setCurrentIndex(0);
                m_layerEditorBaseline = QImage();
                m_editingLayer = nullptr;
            });
    connect(m_layerEditorView, &LayerEditorView::updateRequested,
            this, &MainWindow::onLayerUpdateRequested);
    connect(m_layerEditorView, &LayerEditorView::scaleChanged, this, [this](double scale) {
        if (m_statusScaleLabel)
            m_statusScaleLabel->setText(QString("Scale: %1×").arg(scale, 0, 'f', 2));
    });
    connect(m_layerEditorView, &LayerEditorView::pickerSampled,
            this, [this](int x, int y, const QColor& c, const QString& text) {
                if (m_statusPosLabel)
                    m_statusPosLabel->setText(QString("|  Pos: %1, %2").arg(x).arg(y));
                if (m_statusColorSwatch) {
                    QPixmap pix(24, 24);
                    pix.fill(c);
                    m_statusColorSwatch->setPixmap(pix);
                    m_statusColorSwatch->setToolTip(text);
                }
                if (m_statusColorText)
                    m_statusColorText->setText(QString("|  Color: %1").arg(text));
            });

#ifdef HASTIFF
    m_bigTiffViewer = new BigTiffViewer(this);
    connect(m_bigTiffViewer, &BigTiffViewer::closeRequested, this, [this]{
        m_bigTiffViewer->closeTiff();
        setEditorToolbarsEnabled(true);
        m_centralStack->setCurrentIndex(0);
        if ( m_overviewWidget ) m_overviewWidget->clear();
    });
#endif

    m_centralStack = new QStackedWidget(this);
    m_centralStack->addWidget(m_imageView);       // index 0 — normal view
    m_centralStack->addWidget(m_layerEditorView); // index 1 — layer editor
#ifdef HASTIFF
    m_centralStack->addWidget(m_bigTiffViewer);   // index 2 — BigTIFF viewer
#endif
#ifdef HASHDF5
    m_hdf5Viewer = new Hdf5Viewer(this);
    connect(m_hdf5Viewer, &Hdf5Viewer::closeRequested, this, [this]{
        m_hdf5Viewer->closeFile();
        setEditorToolbarsEnabled(true);
        m_centralStack->setCurrentIndex(0);
        if ( m_overviewWidget ) m_overviewWidget->clear();
    });
    connect(m_hdf5Viewer, &Hdf5Viewer::viewportChanged, this, [this](const QRectF& vis, const QRectF& full) {
        if ( m_overviewWidget && m_overviewDock && m_overviewDock->isVisible() )
            m_overviewWidget->setVisibleRect(vis, full);
    });
    m_centralStack->addWidget(m_hdf5Viewer);      // index 3 — HDF5 viewer
#endif
    setCentralWidget(m_centralStack);

    // >>>
    createActions();
    createStatusbar(options.value("debug").toBool() || EditorStyle::instance().isLoggingEnabled(),
                    options.value("verbose").toBool());
    createToolbars();
    createDockWidgets();
    const bool showDocksRequested = options.value("showDocks").toBool();
    if ( showDocksRequested || EditorStyle::instance().showDocksAtStartup() ) {
        if ( showDocksRequested || EditorStyle::instance().showOverviewMap() ) m_overviewDock->show();
        if ( EditorStyle::instance().showHistogram() && m_histogramDock ) m_histogramDock->show();
        m_layerDock->show();
        m_historyDock->show();
    }

    // >>>
    // Defer image/project loading and the optional project-assignment dialog until
    // after the main window is shown, so the user sees a proper window first.
    QTimer::singleShot(0, this, [this, imagePath, historyPath, classPath, options]() mutable {

    auto loadAnyImage = [this](const QString& path) -> bool {
        const QString ext = QFileInfo(path).suffix().toLower();
#ifdef HASTIFF
        if ((path.startsWith("http://") || path.startsWith("https://"))
            && QUrlQuery(QUrl(path)).hasQueryItem("resolution")) {
            QTimer::singleShot(0, this, [this, path]{ openBigTiff(path); });
            return false;
        }
        if (ext == "tif" || ext == "tiff") {
            QTimer::singleShot(0, this, [this, path]{ openBigTiff(path); });
            return false;
        }
#endif
#ifdef HASHDF5
        if (ext == "h5" || ext == "hdf5" || ext == "hdf") {
            QTimer::singleShot(0, this, [this, path]{ openHdf5(path); });
            return false;
        }
#endif
        return loadImage(path);
    };

    // When --project was given on the CLI together with a filelist, ask which
    // filelist entry the project belongs to (it is not always the first one).
    int selectedFileListIdx = 0;
    if ( options.value("projectFromCLI").toBool() && !historyPath.isEmpty()
         && m_fileList.size() > 1 ) {
        QDialog dlg(this);
        dlg.setWindowTitle(tr("Assign Project to Image"));
        dlg.setMinimumWidth(600);
        auto* vlay = new QVBoxLayout(&dlg);
        auto* lbl = new QLabel(
            tr("The project file will be loaded for the selected image:"), &dlg);
        lbl->setWordWrap(true);
        vlay->addWidget(lbl);
        auto* lw = new QListWidget(&dlg);
        for ( const auto& e : m_fileList ) {
            const QString title = e.title.isEmpty() ? e.imagePath : e.title;
            const QString text  = (!e.imagePath.isEmpty() && title != e.imagePath)
                                  ? title + "  —  " + e.imagePath
                                  : title;
            lw->addItem(text);
        }
        lw->setCurrentRow(0);
        connect(lw, &QListWidget::itemDoubleClicked, &dlg, &QDialog::accept);
        auto* bbox2 = new QDialogButtonBox(
            QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
        connect(bbox2, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
        connect(bbox2, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        vlay->addWidget(lw);
        vlay->addWidget(bbox2);
        if ( dlg.exec() == QDialog::Accepted ) {
            const int idx = lw->currentRow();
            if ( idx > 0 && idx < m_fileList.size() ) {
                selectedFileListIdx = idx;
                imagePath = m_fileList[idx].imagePath;
                // HTTP/HTTPS URL: download to temp file so loadAnyImage can open it.
                // BigTIFF tile URLs (with "resolution=" param) pass through as-is.
                const bool isUrl = imagePath.startsWith("http://")
                                   || imagePath.startsWith("https://");
                const bool isBigTiffUrl = isUrl
                    && QUrlQuery(QUrl(imagePath)).hasQueryItem("resolution");
                if ( isUrl && !isBigTiffUrl ) {
                    QNetworkAccessManager nam;
                    QNetworkRequest req{ QUrl(imagePath) };
                    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                                     QNetworkRequest::NoLessSafeRedirectPolicy);
                    req.setSslConfiguration(QSslConfiguration::defaultConfiguration());
                    QNetworkReply* reply = nam.get(req);
                    connect(reply, &QNetworkReply::sslErrors,
                            reply, [reply](const QList<QSslError>&){ reply->ignoreSslErrors(); });
                    QProgressDialog prog(tr("Downloading image…"), tr("Cancel"), 0, 0, this);
                    prog.setWindowModality(Qt::WindowModal);
                    prog.setMinimumDuration(400);
                    prog.setMinimumWidth(420);
                    connect(reply, &QNetworkReply::downloadProgress, &prog,
                        [&prog](qint64 got, qint64 total) {
                            prog.setMaximum(total > 0 ? static_cast<int>(total) : 0);
                            prog.setValue(static_cast<int>(got));
                        });
                    connect(&prog, &QProgressDialog::canceled, reply, &QNetworkReply::abort);
                    QEventLoop loop;
                    connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
                    loop.exec();
                    if ( reply->error() == QNetworkReply::NoError ) {
                        const QByteArray data = reply->readAll();
                        // derive extension from Content-Type header, then URL, then default
                        const QString ct = reply->header(
                            QNetworkRequest::ContentTypeHeader).toString().toLower();
                        QString useExt = "png";
                        if      ( ct.contains("jpeg") || ct.contains("jpg") ) useExt = "jpg";
                        else if ( ct.contains("tiff") )                        useExt = "tiff";
                        else if ( ct.contains("bmp")  )                        useExt = "bmp";
                        else {
                            const QString urlExt =
                                QFileInfo(QUrl(imagePath).path()).suffix().toLower();
                            static const QStringList knownExts = {
                                "png","jpg","jpeg","bmp","tif","tiff",
                                "h5","hdf5","hdf","mnc","mnc2"};
                            if ( knownExts.contains(urlExt) ) useExt = urlExt;
                        }
                        const QString tmpPath =
                            QDir::tempPath() + "/imageeditor_url_download." + useExt;
                        QFile f(tmpPath);
                        if ( f.open(QIODevice::WriteOnly) ) {
                            f.write(data);
                            f.close();
                            imagePath = tmpPath;
                        }
                    } else {
                        // download failed — keep the URL and let loadAnyImage try
                        // (e.g. tile server that doesn't serve raw images directly)
                        showMessage(
                            tr("Download failed (%1) — opening as tile URL")
                                .arg(reply->errorString()), 0);
                    }
                    reply->deleteLater();
                }
            }
        }
    }

    bool hasMainImage = false;
    if ( !imagePath.isEmpty() && historyPath.isEmpty() ) {
     hasMainImage = loadAnyImage(imagePath);
    } else if ( imagePath.isEmpty() && !historyPath.isEmpty() ) {
     hasMainImage = loadProject(historyPath, false);
    } else if ( !imagePath.isEmpty() && !historyPath.isEmpty() ) {
     hasMainImage = loadAnyImage(imagePath);
     // When the user explicitly picked which filelist entry owns the project,
     // the temp-file name will never match the project's stored filename.
     // Skip the mismatch dialog to avoid confusing the user.
     const bool savedSkipVal = Config::skipValidation;
     if ( selectedFileListIdx > 0 ) Config::skipValidation = true;
     loadProject(historyPath, true);
     Config::skipValidation = savedSkipVal;
    }
    // override title when the loaded file was a downloaded URL/filelist entry
    {
     const QString dispName = selectedFileListIdx > 0
         ? m_fileList[selectedFileListIdx].title
         : options.value("imageDisplayName").toString("");
     const QString origPath = selectedFileListIdx > 0
         ? m_fileList[selectedFileListIdx].imagePath
         : options.value("imageOriginalPath").toString("");
     if ( !dispName.isEmpty() ) {
       // m_currentDisplayName tracks the original URL/path for filelist highlighting
       m_currentDisplayName = origPath.isEmpty() ? dispName : origPath;
       const QString wTitle = dispName == m_currentDisplayName || m_currentDisplayName.isEmpty()
           ? "ImageEditor - " + dispName
           : "ImageEditor - " + dispName + " : " + m_currentDisplayName;
       setWindowTitle(wTitle);
     }
     // For --file URL: origPath holds the original URL; override whatever loadImage() stored.
     // For local files: origPath is empty, fall back to what loadImage() or imagePath gives us.
     if ( !origPath.isEmpty() )
       m_currentDisplayName = origPath;
     else if ( m_currentDisplayName.isEmpty() && !imagePath.isEmpty() )
       m_currentDisplayName = imagePath;
     // ensure the current image appears in the filelist tab (only when it has a meaningful title,
     // i.e. was loaded via --list; skip for --file where dispName is empty)
     if ( !m_currentDisplayName.isEmpty() && !dispName.isEmpty() ) {
       const bool inList = std::any_of(m_fileList.begin(), m_fileList.end(),
           [&](const FileListEntry& e){ return e.imagePath == m_currentDisplayName; });
       if ( !inList )
         m_fileList.prepend(FileListEntry{ dispName, m_currentDisplayName, {} });
     }
    }
    if ( !classPath.isEmpty() ) {
     m_imageView->loadMaskImage(classPath);
    }
    fitToWindow();

    }); // end QTimer::singleShot — deferred startup load

    // >>>
    if ( EditorStyle::instance().windowSize() == "maximum" ) {
       this->showMaximized();
    } else if ( EditorStyle::instance().windowSize() == "fullscreen" ) {
       this->showFullScreen();
    } else if ( EditorStyle::instance().windowSize() == "mni" ) {
       // by CLAUDE - select best screen for highest resolution,
       //             full screen mode. fitToWindow doesn't seem
       //             to work with showFullScreen(), so set screen
       //             size and position explicitly.
       int bestScreen = 0;
       for( int i = 0; i < QGuiApplication::screens().size(); i++ ) {
        if( QGuiApplication::screens().at(i) >
           QGuiApplication::screens().at(bestScreen) ) {
         bestScreen = i;
        }
       }
       QScreen *screen = QGuiApplication::screens().at(bestScreen);
       QSize totalSize = screen->size();
       QRect ScreenGeometry = QGuiApplication::screens().at(bestScreen)->geometry();
       move(ScreenGeometry.topLeft());
       resize(totalSize.width(), totalSize.height());
    } else {
       this->setMinimumSize(800, 600);
       QSettings settings("FZJuelich", "ImageEditor");
       if ( settings.contains("geometry") )
           restoreGeometry(settings.value("geometry").toByteArray());
    }
    show();
    fitToWindow();

    // Check for new releases on GitHub on startup (silent — no dialog when up to date)
    triggerUpdateCheck(true);
  }
}

MainWindow::~MainWindow() {
  qCDebug(logEditor) << "MainWindow::~MainWindow(): begin " << this
             << "instance =" << IMainSystem::instance() << "this as IMainSystem* =" << static_cast<IMainSystem*>(this);
  {
    #ifdef HASITK
     std::cout << "MainWindow::~MainWindow(): Delete all..." << std::endl;
     itk::MultiThreaderBase::SetGlobalDefaultNumberOfThreads(1);
     // delete ui;
    #endif
    if ( IMainSystem::instance() == static_cast<IMainSystem*>(this) ) {
      IMainSystem::setInstance(nullptr); //  this has also result in a crash even on my mac
    }
  }
}

// --- ---
QString MainWindow::mainOperationModeName( int mode )
{
  switch ( mode ) {
   case None:          return "None";
   case Paint:         return "Paint";
   case Mask:          return "Mask";
   case FreeSelection: return "FreeSelection";
   case Polygon:       return "Polygon";
   case ImageLayer:    return "ImageLayer";
   case CreateLasso:   return "CreateLasso";
   case CreatePolygon: return "CreatePolygon";
  }
  return "Unknown";
}

// ---------------------- Catch events ----------------------
bool MainWindow::eventFilter( QObject *obj, QEvent *event )
{
  // Route Tab key directly to ImageView for layer cycling, unless the focused
  // widget is a text-editing control that legitimately needs the Tab key.
  if ( event->type() == QEvent::KeyPress ) {
    auto* ke = static_cast<QKeyEvent*>(event);
    if ( ke->key() == Qt::Key_Tab && m_imageView ) {
      QWidget* fw = QApplication::focusWidget();
      const bool editingWidget =
          qobject_cast<QLineEdit*>(fw) != nullptr
       || qobject_cast<QAbstractSpinBox*>(fw) != nullptr
       || (qobject_cast<QComboBox*>(fw) && qobject_cast<QComboBox*>(fw)->isEditable())
       || qobject_cast<QAbstractItemView*>(fw) != nullptr;
      if ( !editingWidget ) {
        m_imageView->selectNextLayer();
        return true;
      }
    }
  }
  if ( obj == m_polygonToolbar && event->type() == QEvent::Show ) {
    if ( m_imageView != nullptr ) {
      int polygon_index = m_imageView->getNextFreePolygonIndex();
      if ( polygon_index > 0 ) {
        ensurePolygonComboBoxCoversIndex(polygon_index);
        activePolygon(QString("Polygon %1").arg(polygon_index));
      }
    }
  }
  return QMainWindow::eventFilter(obj, event);
}

bool MainWindow::checkUnsavedData( bool isCloseProgram  )
{
  qCDebug(logEditor) << "MainWindow::checkUnsavedData(): closeProgram =" << isCloseProgram;
  {
    if ( m_imageView->undoStack()->isClean() )
      return true;
    QString msg = isCloseProgram ? "quit the program" : "continue";
    QMessageBox msgBox(this);
    msgBox.setIcon(QMessageBox::Warning);
    msgBox.setWindowTitle("ImageEditor");
    msgBox.setText(tr("There are unsaved changes.\nDo you really want to %1?").arg(msg));
    msgBox.setStandardButtons(QMessageBox::Cancel | QMessageBox::No | QMessageBox::Yes);
    msgBox.setDefaultButton(QMessageBox::Yes);
    return (msgBox.exec() == QMessageBox::Yes);
  }
}

void MainWindow::closeEvent( QCloseEvent *event )
{
    if ( checkUnsavedData() ) {
      QSettings settings("FZJuelich", "ImageEditor");
      settings.setValue("geometry", saveGeometry());
      event->accept();
      return;
    }
    event->ignore();
}

/**
bool MainWindow::focusNextPrevChild( bool next ) 
{
    if ( this->focusWidget() == m_layerList ) {
        return false; 
    }
    return QMainWindow::focusNextPrevChild(next);
}
*/

// ---------------------- Load and Save ----------------------
// -> m_imageView->getScene()->addItem(m_layerItem);
bool MainWindow::loadImage( const QString& filePath, bool askForNewLoad )
{
  qCDebug(logEditor) << "MainWindow::loadImage(): filePath =" << filePath << ", askForNewLoad =" << askForNewLoad;
  {
    ImageLoader loader;
    if ( !loader.load(filePath) ) {
      if ( askForNewLoad ) {
        QString updatedPath;
        if ( QWidgetUtils::handleMissingImage(filePath,updatedPath) == true ) {
          if ( loader.load(updatedPath) ) {
            QFileInfo fileInfo(updatedPath);
            m_mainImageName = fileInfo.fileName();
          } else {
            showMessage(QString("Still invalid main image path '%1'. Loading aborted").arg(updatedPath),1);
            return false;
          }
        } else {
          showMessage(QString("Invalid main image path '%1'. Loading aborted").arg(filePath),1);
          return false;
        }
      } else {
        showMessage(QString("Could not load main image %1").arg(filePath),1);
        return false;
      }
    } else {
      QFileInfo fileInfo(filePath);
      m_mainImageName = fileInfo.fileName();
    }
    m_currentDisplayName = filePath;
    setWindowTitle("ImageEditor - " + filePath);
    Config::isWhiteBackgroundImage = loader.hasWhiteBackground();
    auto* scene = m_imageView->getScene();
    scene->clear();
    // main image = regular layer
    m_layerItem = new LayerItem("MainImage",loader.getPixmap());
    m_layerItem->setFileInfo(filePath);
    m_layerItem->setType(LayerItem::MainImage);
    m_layerItem->setParent(this);
    m_layerItem->setZValue(1);
    scene->addItem(m_layerItem);
    // set scene size
    scene->setSceneRect(m_layerItem->boundingRect());
    // center
    m_imageView->centerOn(m_layerItem);
    // update overview and histogram with the newly loaded image
    if ( m_overviewWidget )
        m_overviewWidget->setImage(m_layerItem->image());
    if ( m_histogramWidget )
        m_histogramWidget->setImage(m_layerItem->image());
    // create main image layer
    rebuildLayerList();
    // ready
    return true;
  }
}

void MainWindow::openImage()
{
  qCDebug(logEditor) << "MainWindow::openImage(): Processing...";
  {
    const bool isMaskImage = sender() == m_openMaskImageAction;
    if ( !isMaskImage ) {
      if ( !checkUnsavedData(false) ) return;
    }

    // helper: parse a .list file
    // - lines starting with # or empty → skip
    auto parseLocalFileList = [](const QString& path) -> QList<FileListEntry> {
        QList<FileListEntry> entries;
        QFile f(path);
        if ( !f.open(QIODevice::ReadOnly | QIODevice::Text) ) return entries;
        const QStringList lines = QString::fromUtf8(f.readAll()).split('\n');
        QString searchPath;
        int autoIndex = 1;
        for ( const auto& line : lines ) {
            const QString t = line.trimmed();
            if ( t.isEmpty() || t.startsWith('#') ) continue;
            if ( t.contains(';') ) {
                const QStringList parts = t.split(';');
                const QString title = parts[0].trimmed();
                const QString img   = parts.size() > 1 ? parts[1].trimmed() : QString();
                const QString cmt   = parts.size() > 2 ? parts[2].trimmed() : QString();
                if ( title.compare("path", Qt::CaseInsensitive) == 0 ) { searchPath = img; continue; }
                if ( img.isEmpty() ) continue;
                auto resolve = [&](const QString& p) -> QString {
                    if ( p.startsWith("http://") || p.startsWith("https://") || p.startsWith("github://") ) return p;
                    return QFileInfo(p).isAbsolute() ? p : ( searchPath.isEmpty() ? p : searchPath + "/" + p );
                };
                const QString entryTitle = title.isEmpty() ? QString("Image %1").arg(autoIndex++) : title;
                entries.append({ entryTitle, resolve(img), {}, cmt });
            } else {
                // old format (no semicolon) — auto-title "Image N"
                if ( t.startsWith("http://") || t.startsWith("https://") ) {
                    entries.append({ QString("Image %1").arg(autoIndex++), t, {} }); continue;
                }
                QFileInfo fi(t);
                if ( fi.isAbsolute() ) {
                    if ( fi.isDir() ) { searchPath = t; continue; }
                    entries.append({ QString("Image %1").arg(autoIndex++), t, {} });
                } else {
                    const QString resolved = searchPath.isEmpty() ? t : searchPath + "/" + t;
                    entries.append({ QString("Image %1").arg(autoIndex++), resolved, {} });
                }
            }
        }
        return entries;
    };

    // --- dialog with three tabs: local disk / web / filelist ---
    QDialog dlg(this);
    dlg.setWindowTitle(isMaskImage ? tr("Open mask image") : tr("Open image"));
    dlg.setMinimumSize(900, 480);

    const QString fileFilter = isMaskImage
        ? tr("Images (*.png *.jpg *.bmp *.tif *.tiff);;All Files (*)")
        : tr("Images (*.png *.jpg *.bmp *.tif *.tiff *.h5 *.hdf5);;File Lists (*.list);;TIFF Images (*.tif *.tiff);;HDF5 Files (*.h5 *.hdf5);;All Files (*)");

    auto* tabs = new QTabWidget(&dlg);

    // Tab 0: embedded file browser (no separate popup)
    auto* localTab = new QWidget;
    auto* localLay = new QVBoxLayout(localTab);
    localLay->setContentsMargins(0, 0, 0, 0);
    auto* fd = new QFileDialog(localTab);
    fd->setWindowFlags(Qt::Widget);
    fd->setOption(QFileDialog::DontUseNativeDialog, true);
    fd->setFileMode(QFileDialog::ExistingFile);
    fd->setNameFilter(fileFilter);
    for ( auto* bb : fd->findChildren<QDialogButtonBox*>() ) bb->hide();
    localLay->addWidget(fd);
    tabs->addTab(localTab, tr("Open from local disk"));

    // Tab 1: web URL
    auto* webTab = new QWidget;
    auto* webLay = new QVBoxLayout(webTab);
    webLay->setContentsMargins(16, 20, 16, 8);
    auto* urlEdit = new QLineEdit(webTab);
    urlEdit->setPlaceholderText(tr("https://example.com/image.png"));
    webLay->addWidget(new QLabel(tr("URL:"), webTab));
    webLay->addWidget(urlEdit);
    webLay->addStretch();
    tabs->addTab(webTab, tr("Open from web"));

    // Tab 2: filelist
    auto* listTab    = new QWidget;
    auto* listLay    = new QVBoxLayout(listTab);
    listLay->setContentsMargins(8, 8, 8, 4);
    auto wrapComment = [](const QString& text, int lineWidth) -> QString {
        if ( text.isEmpty() ) return text;
        const QStringList words = text.split(' ');
        QString result, line;
        for ( const QString& word : words ) {
            if ( !line.isEmpty() && line.length() + 1 + word.length() > lineWidth ) {
                if ( !result.isEmpty() ) result += '\n';
                result += line;
                line = word;
            } else {
                if ( !line.isEmpty() ) line += ' ';
                line += word;
            }
        }
        if ( !line.isEmpty() ) {
            if ( !result.isEmpty() ) result += '\n';
            result += line;
        }
        return result;
    };
    auto populateListWidget = [&](QTreeWidget* lw, const QList<FileListEntry>& entries) {
        lw->clear();
        for ( const auto& entry : entries ) {
            // second column: basename for local files, full URL otherwise
            const bool isUrl = entry.imagePath.startsWith("http://")
                            || entry.imagePath.startsWith("https://");
            const QString col2 = isUrl ? entry.imagePath
                                       : QFileInfo(entry.imagePath).fileName();
            // third column: truncated comment
            constexpr int kMaxCommentDisplay = 50;
            const QString col3 = entry.comment.length() > kMaxCommentDisplay
                ? entry.comment.left(kMaxCommentDisplay - 1) + QChar(0x2026)  // …
                : entry.comment;
            auto* item = new QTreeWidgetItem(lw, QStringList{ entry.title, col2, col3 });
            item->setData(0, Qt::UserRole,     entry.imagePath);
            item->setData(0, Qt::UserRole + 1, entry.projectPath);
            item->setData(0, Qt::UserRole + 2, entry.comment);
            item->setToolTip(0, entry.imagePath
                + (entry.projectPath.isEmpty() ? QString() : "\n" + entry.projectPath));
            item->setToolTip(1, entry.imagePath);
            if ( !entry.comment.isEmpty() )
                item->setToolTip(2, wrapComment(entry.comment, 60));
            if ( entry.imagePath == m_currentDisplayName ) {
                QFont f = item->font(0); f.setBold(true);
                item->setFont(0, f); item->setFont(1, f); item->setFont(2, f);
                item->setForeground(0, QColor("#5aabff"));
                item->setForeground(1, QColor("#5aabff"));
                item->setForeground(2, QColor("#5aabff"));
            }
        }
        lw->resizeColumnToContents(0);
        lw->resizeColumnToContents(1);
    };
    auto* listWidget = new QTreeWidget(listTab);
    listWidget->setColumnCount(3);
    listWidget->setHeaderLabels({ tr("Title"), tr("File / URL"), tr("Comment") });
    listWidget->setRootIsDecorated(false);
    listWidget->setSelectionBehavior(QAbstractItemView::SelectRows);
    listWidget->header()->setStretchLastSection(true);
    populateListWidget(listWidget, m_fileList);
    auto* browseListBtn = new QPushButton(tr("Browse list file…"), listTab);
    listLay->addWidget(listWidget, 1);
    listLay->addWidget(browseListBtn);
    tabs->addTab(listTab, tr("Open from filelist"));

    auto* bbox = new QDialogButtonBox(QDialogButtonBox::Open | QDialogButtonBox::Cancel, &dlg);
    auto* vlay = new QVBoxLayout(&dlg);
    vlay->addWidget(tabs);
    vlay->addWidget(bbox);

    // Tab 0: double-click in embedded browser → accept immediately
    connect(fd, &QFileDialog::fileSelected, &dlg, &QDialog::accept);
    // Tab 2: browse for a .list file and populate the list widget
    connect(browseListBtn, &QPushButton::clicked, [&]() {
        const QString f = QFileDialog::getOpenFileName(this, tr("Open file list"), QString(),
            tr("File lists (*.list);;All Files (*)"));
        if ( f.isEmpty() ) return;
        const QList<FileListEntry> entries = parseLocalFileList(f);
        m_fileList = entries;
        populateListWidget(listWidget, m_fileList);
    });
    // Tab 2: double-click on entry → accept immediately
    connect(listWidget, &QTreeWidget::itemDoubleClicked, &dlg, [&](QTreeWidgetItem*){ dlg.accept(); });

    connect(bbox, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(bbox, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

    tabs->setCurrentIndex(m_lastOpenTabIndex);
    if ( dlg.exec() != QDialog::Accepted ) {
        m_lastOpenTabIndex = tabs->currentIndex();
        return;
    }
    m_lastOpenTabIndex = tabs->currentIndex();

    QString fileName;
    QString displayTitle;  // shown in window title + filelist highlight
    QString projPath;      // optional associated project (tab 2)
    const int activeTab = tabs->currentIndex();
    if ( activeTab == 0 ) {
      const QStringList sel = fd->selectedFiles();
      fileName = sel.isEmpty() ? QString() : sel.first();
      // if a .list file was selected, parse and use first entry
      if ( QFileInfo(fileName).suffix().toLower() == "list" ) {
          const QList<FileListEntry> entries = parseLocalFileList(fileName);
          if ( entries.isEmpty() ) { showMessage(tr("File list is empty."), 1); return; }
          m_fileList = entries;
          populateListWidget(listWidget, m_fileList);
          fileName  = entries.first().imagePath;
          projPath  = entries.first().projectPath;
      }
      displayTitle = fileName;
    } else if ( activeTab == 1 ) {
      fileName     = urlEdit->text().trimmed();
      displayTitle = fileName;
    } else {
      // Tab 2: filelist — use double-clicked or currently selected item
      auto* item = listWidget->currentItem();
      if ( !item ) return;
      fileName     = item->data(0, Qt::UserRole).toString();
      displayTitle = item->text(0);
      projPath     = item->data(0, Qt::UserRole + 1).toString();
      // sync m_fileList from widget
      m_fileList.clear();
      for ( int i = 0; i < listWidget->topLevelItemCount(); ++i ) {
          auto* wi = listWidget->topLevelItem(i);
          m_fileList << FileListEntry{ wi->text(0),
                                       wi->data(0, Qt::UserRole).toString(),
                                       wi->data(0, Qt::UserRole + 1).toString(),
                                       wi->data(0, Qt::UserRole + 2).toString() };
      }
    }
    if ( fileName.isEmpty() ) return;

    // expand github:// shorthand
    if ( fileName.startsWith("github://") )
      fileName = EditorStyle::instance().githubBaseUrl() + "/" + fileName.mid(9);
    if ( displayTitle.startsWith("github://") )
      displayTitle = EditorStyle::instance().githubBaseUrl() + "/" + displayTitle.mid(9);

    QString displayName  = displayTitle;
    QString originalPath = fileName;   // before download — used for m_fileList dedup

    // URL has "resolution=" query param → web-based BigTIFF tile service, no download
#ifdef HASTIFF
    const bool isWebBigTiff = (originalPath.startsWith("http://") || originalPath.startsWith("https://"))
                              && QUrlQuery(QUrl(originalPath)).hasQueryItem("resolution");
#else
    const bool isWebBigTiff = false;
#endif

    // --- download helper (used for URL → file and URL → .list → first entry) ---
    auto downloadUrl = [&](const QString& url) -> QString {
      QNetworkAccessManager nam;
      QUrl qurl(url);
      QNetworkRequest req(qurl);
      req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                       QNetworkRequest::NoLessSafeRedirectPolicy);
      req.setSslConfiguration(QSslConfiguration::defaultConfiguration());
      QNetworkReply* reply = nam.get(req);
      connect(reply, &QNetworkReply::sslErrors,
              reply, [reply](const QList<QSslError>&) { reply->ignoreSslErrors(); });
      QProgressDialog prog(tr("Downloading…"), tr("Cancel"), 0, 0, this);
      prog.setWindowModality(Qt::WindowModal);
      prog.setMinimumDuration(400);
      prog.setMinimumWidth(420);
      connect(reply, &QNetworkReply::downloadProgress, &prog,
          [&prog](qint64 got, qint64 total) {
              prog.setMaximum(total > 0 ? static_cast<int>(total) : 0);
              prog.setValue(static_cast<int>(got));
          });
      connect(&prog, &QProgressDialog::canceled, reply, &QNetworkReply::abort);
      QEventLoop loop;
      connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
      loop.exec();
      if ( reply->error() != QNetworkReply::NoError ) {
        QMessageBox::critical(this, tr("Download failed"), reply->errorString());
        reply->deleteLater();
        return QString();
      }
      const QByteArray data = reply->readAll();
      reply->deleteLater();
      const QString urlExt = QFileInfo(QUrl(url).path()).suffix().toLower();
      static const QStringList knownExts = {
          "png","jpg","jpeg","bmp","tif","tiff","h5","hdf5","hdf","mnc","mnc2","list","json"};
      const QString useExt  = knownExts.contains(urlExt) ? urlExt : "png";
      const QString tmpPath = QDir::tempPath() + "/imageeditor_url_download." + useExt;
      QFile f(tmpPath);
      if ( !f.open(QIODevice::WriteOnly) ) {
        QMessageBox::critical(this, tr("Error"), tr("Could not write temporary file."));
        return QString();
      }
      f.write(data);
      f.close();
      return tmpPath;
    };

    // --- URL download ---
    if ( !isWebBigTiff && (fileName.startsWith("http://") || fileName.startsWith("https://")) ) {
      fileName = downloadUrl(fileName);
      if ( fileName.isEmpty() ) return;
    }

    // --- if download result (or local selection) is a .list file, parse it ---
    if ( QFileInfo(fileName).suffix().toLower() == "list" ) {
      const QList<FileListEntry> entries = parseLocalFileList(fileName);
      if ( entries.isEmpty() ) { showMessage(tr("File list is empty."), 1); return; }
      m_fileList = entries;
      populateListWidget(listWidget, m_fileList);
      fileName = entries.first().imagePath;
      projPath = entries.first().projectPath;
      // update dedup key to first entry so the .list URL/path is not added to m_fileList
      originalPath = fileName;
      displayName  = entries.first().title.isEmpty() ? fileName : entries.first().title;
      if ( fileName.startsWith("http://") || fileName.startsWith("https://") ) {
        fileName = downloadUrl(fileName);
        if ( fileName.isEmpty() ) return;
      }
    }

    // build window title: "ImageEditor - <displayName> : <full path/URL>" when they differ
    auto makeWinTitle = [&]() -> QString {
        if ( displayName == originalPath || originalPath.isEmpty() )
            return "ImageEditor - " + originalPath;
        return "ImageEditor - " + displayName + " : " + originalPath;
    };

    // helper: prepend to m_fileList only if originalPath not already present
    auto ensureInList = [&]() {
        const bool inList = std::any_of(m_fileList.begin(), m_fileList.end(),
            [&](const FileListEntry& e){ return e.imagePath == originalPath; });
        if ( !inList )
            m_fileList.prepend(FileListEntry{ displayName == originalPath ? tr("Image") : displayName,
                                              originalPath, projPath });
    };

    // helper: load associated project after image is loaded
    auto loadAssociatedProject = [&]() {
        if ( projPath.isEmpty() ) return;
        QString p = projPath;
        if ( p.startsWith("github://") )
            p = EditorStyle::instance().githubBaseUrl() + "/" + p.mid(9);
        if ( p.startsWith("http://") || p.startsWith("https://") ) {
            p = downloadUrl(p);
            if ( p.isEmpty() ) return;
        }
        loadHistory(p);
    };

    // Clear history and layers only now — after all dialog/download/parse failures
    // have been ruled out. Clearing earlier would lose history on a cancelled dialog.
    if ( !isMaskImage ) {
      m_imageView->undoStack()->clear();
      m_imageView->clearLayers();
      rebuildLayerList();
    }

    if ( isMaskImage ) {
      m_imageView->loadMaskImage(fileName);
    } else {
      const QString ext = QFileInfo(fileName).suffix().toLower();
      if (false) { }
#ifdef HASTIFF
      else if ( isWebBigTiff ) {
        openBigTiff(fileName);   // fileName is still the URL (no download was done)
        m_currentDisplayName = originalPath;
        setWindowTitle(makeWinTitle());
        ensureInList();
        loadAssociatedProject();
      } else if ( ext == "tif" || ext == "tiff" ) {
        openBigTiff(fileName);
        m_currentDisplayName = originalPath;
        setWindowTitle(makeWinTitle());
        ensureInList();
        loadAssociatedProject();
      }
#endif
#ifdef HASHDF5
      else if ( ext == "h5" || ext == "hdf5" || ext == "hdf" ) {
        openHdf5(fileName);
        m_currentDisplayName = originalPath;
        setWindowTitle(makeWinTitle());
        ensureInList();
        loadAssociatedProject();
      }
#endif
      else {
        if ( loadImage(fileName) ) {
          m_currentDisplayName = originalPath;
          setWindowTitle(makeWinTitle());
          ensureInList();
          loadAssociatedProject();
          QTimer::singleShot(0, this, &MainWindow::fitToWindow);
        }
      }
    }
  }
}

void MainWindow::updateImageDependentActions()
{
    const bool hasImage = (m_layerItem != nullptr);
    const std::initializer_list<QAction*> imageActions = {
        m_saveAsAction,           m_saveHistoryAction,       m_sortHistoryAction,
        m_createMaskImageAction,  m_openMaskImageAction,     m_saveMaskImageAction,
        m_paintMaskImageAction,   m_eraseMaskImageAction,
        m_paintControlAction,     m_lassoControlAction,      m_maskControlAction,
        m_inpaintingControlAction,m_layerControlAction,      m_polygonControlAction,
        m_cutAction,              m_pipetteAction,           m_rubberAction,
        m_lassoAction,            m_polygonAction,           m_crosshairAction,
        m_inpaintPaintAction,     m_inpaintEraseAction,
    };
    for ( QAction* action : imageActions )
        if ( action ) action->setEnabled(hasImage);
    // If the polygon button is in "Update" mode, keep it disabled until actual
    // changes exist — don't let the blanket setEnabled(true) above override it.
    if ( m_polygonAction
         && m_polygonAction->text() == tr("Update layer from polygon")
         && hasImage )
        m_polygonAction->setEnabled(false);
    // Disable the entire paint toolbar so Color, Size and Hardness widgets
    // (which are not QActions and cannot be reached individually) are grayed out.
    if ( m_editToolbar ) m_editToolbar->setEnabled(hasImage);
}

void MainWindow::setEditorToolbarsEnabled( bool enabled )
{
    const std::initializer_list<QToolBar*> bars = {
        m_controlToolbar,
        m_editToolbar,
        m_lassoToolbar,
        m_layerToolbar,
        m_maskToolbar,
        m_polygonToolbar,
        m_canvasWarpLayerToolbar,
        m_rotateLayerToolbar,
        m_scaleLayerToolbar,
        m_mirrorLayerToolbar,
        m_perspectiveLayerToolbar,
        m_translateLayerToolbar,
    };
    for ( QToolBar* bar : bars )
        if ( bar ) bar->setEnabled(enabled);
}

#ifdef HASTIFF
void MainWindow::openBigTiff(const QString& filePath)
{
    if (!m_bigTiffViewer->open(filePath)) {
        showMessage(tr("Could not open TIFF file: %1").arg(filePath), 1);
        return;
    }
    setEditorToolbarsEnabled(false);
    m_centralStack->setCurrentIndex(2);

    if ( m_overviewWidget || m_histogramWidget ) {
        // Use the coarsest pyramid level (scaleFactor 64) as thumbnail; fast to read.
        const QImage thumb = bigTiffReadLevel(filePath, 64);
        if ( !thumb.isNull() ) {
            if ( m_overviewWidget )  m_overviewWidget->setImage(thumb);
            if ( m_histogramWidget ) m_histogramWidget->setImage(thumb);
        } else {
            if ( m_overviewWidget ) m_overviewWidget->clear();
        }
    }

    // Resize window to match image aspect ratio, up to 80% of available screen
    const QSize imgSize = m_bigTiffViewer->imageSize();
    if (imgSize.isValid()) {
        QScreen* screen = QGuiApplication::primaryScreen();
        const QSize available = screen->availableSize() * 0.8;
        const QSize winContent = imgSize.scaled(available, Qt::KeepAspectRatio);
        // account for toolbars and docks that are already laid out
        const int extraH = height() - m_centralStack->height();
        const int extraW = width()  - m_centralStack->width();
        resize(winContent.width() + extraW, winContent.height() + extraH);
    }
}
#endif

#ifdef HASHDF5
void MainWindow::openHdf5(const QString& filePath)
{
    if (!m_hdf5Viewer->open(filePath)) {
        showMessage(tr("Could not open HDF5 file: %1").arg(filePath), 1);
        return;
    }
    setEditorToolbarsEnabled(false);
    m_centralStack->setCurrentIndex(3);

    const QSize imgSize = m_hdf5Viewer->imageSize();
    if (imgSize.isValid()) {
        QScreen* screen = QGuiApplication::primaryScreen();
        const QSize available = screen->availableSize() * 0.8;
        const QSize winContent = imgSize.scaled(available, Qt::KeepAspectRatio);
        const int extraH = height() - m_centralStack->height();
        const int extraW = width()  - m_centralStack->width();
        resize(winContent.width() + extraW, winContent.height() + extraH);
    }

    if ( m_overviewWidget ) {
        m_overviewWidget->clear();
        // fitAll() is queued via singleShot(0) in open(); grab the view after
        // fitAll runs AND one more paint cycle completes (viewportChanged fires
        // synchronously from fitAll → emitViewport, then singleShot(0) defers
        // past the pending repaint event so grab() captures real content).
        auto* conn = new QMetaObject::Connection;
        *conn = connect(m_hdf5Viewer, &Hdf5Viewer::viewportChanged, this,
            [this, conn](const QRectF&, const QRectF&) {
                disconnect(*conn);
                delete conn;
                QTimer::singleShot(0, this, [this] {
                    if ((!m_overviewWidget && !m_histogramWidget) || !m_hdf5Viewer->isOpen()) return;
                    const QImage thumb = m_hdf5Viewer->thumbnail();
                    if (!thumb.isNull()) {
                        if ( m_overviewWidget )  m_overviewWidget->setImage(thumb);
                        if ( m_histogramWidget ) m_histogramWidget->setImage(thumb);
                    }
                });
            });
    }
}
#endif

// Debounced overview thumbnail refresh after any LUT / B&C change.
// Works for all three viewers (ImageView, BigTIFF, HDF5).
void MainWindow::scheduleOverviewRefresh()
{
    if (!m_overviewWidget && !m_histogramWidget) return;
    auto* t = findChild<QTimer*>("ovRefresh");
    if (!t) {
        t = new QTimer(this);
        t->setObjectName("ovRefresh");
        t->setSingleShot(true);
        connect(t, &QTimer::timeout, this, [this] {
            if (!m_overviewWidget && !m_histogramWidget) return;
            QImage thumb;
            const int idx = m_centralStack->currentIndex();
#ifdef HASTIFF
            if (idx == 2 && m_bigTiffViewer->isOpen())
                thumb = m_bigTiffViewer->thumbnail();
#endif
#ifdef HASHDF5
            if (idx == 3 && m_hdf5Viewer->isOpen())
                thumb = m_hdf5Viewer->thumbnail();
#endif
            if (idx == 0) {
                QGraphicsScene* sc = m_imageView->getScene();
                if (sc && !sc->sceneRect().isEmpty()) {
                    const QRectF sr = sc->sceneRect();
                    const qreal s   = qMin(512.0 / sr.width(), 512.0 / sr.height());
                    const QSize  sz(qMax(1, qRound(sr.width() * s)),
                                    qMax(1, qRound(sr.height() * s)));
                    thumb = QImage(sz, QImage::Format_RGB32);
                    thumb.fill(Qt::black);
                    QPainter p(&thumb);
                    sc->render(&p, QRectF(QPointF(0, 0), sz), sr);
                }
            }
            if (!thumb.isNull()) {
                if (m_overviewWidget)  m_overviewWidget->setImage(thumb);
                if (m_histogramWidget) m_histogramWidget->setImage(thumb);
            }
        });
    }
    t->start(120);
}

void MainWindow::saveAsImage()
{
  qCDebug(logEditor) << "MainWindow::saveAsImage(): Processing...";
  {
    bool isMaskImage = sender() == m_saveMaskImageAction ? true : false;
    QString title = isMaskImage ? QString("Save Mask Image As...") : QString("Save Image As...");
    QString fileName = QFileDialog::getSaveFileName(this,title, QString(),
                        tr("PNG Image Files (*.png);;All Files (*)"),
                        nullptr, QFileDialog::DontUseNativeDialog);
    if ( fileName.isEmpty() )
        return;
    // save first main image layer
    if ( isMaskImage ) {
     m_imageView->saveMaskImage(fileName);
    } else {
     if ( !m_imageView->getScene()->items().isEmpty() ) {
       if ( m_layerItem != nullptr ) {
         QImage mainImage = m_layerItem->image();
         // get layers != 0 
         for ( auto* item : m_imageView->getScene()->items(Qt::AscendingOrder) ) {
          auto* layer = dynamic_cast<LayerItem*>(item);
          if ( layer && layer->id() != 0 && !layer->isDeleted() ) {
            QImage overlayImage = layer->image();
            if ( !overlayImage.isNull() ) {
             int x = layer->pos().x();
             int y = layer->pos().y();
             qCDebug(logEditor) << " + layer=" << layer->name() << ", id=" << layer->id( )<< ", pos=" << layer->pos();
             QPainter painter(&mainImage);
              painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
              painter.drawImage(x,y,overlayImage);
             painter.end();
            }
          }
         }
         if ( mainImage.save(fileName) ) {
           qCDebug(logEditor) << " + saved image as '" << fileName << "'.";
         }
       } else {
         qCDebug(logEditor) << "Warning: No main image available."; 
       }
     } else {
      qCDebug(logEditor) << "Warning: No layers in scene."; 
     }
    }
  }
}

// --------------------------- History ---------------------------

bool MainWindow::saveHistory()
{
    // Use a non-native QFileDialog so we can embed metadata fields directly into
    // its layout — resulting in a single window with no secondary popups.
    QFileDialog dlg(this, tr("Save history as…"));
    dlg.setAcceptMode(QFileDialog::AcceptSave);
    dlg.setNameFilter(tr("JSON Files (*.json);;All Files (*)"));
    dlg.setDefaultSuffix("json");
    dlg.setOption(QFileDialog::DontUseNativeDialog, true);
    dlg.setOption(QFileDialog::DontConfirmOverwrite, true);
    // Make window title and accept button say the same thing
    dlg.setLabelText(QFileDialog::Accept, tr("Save history as…"));
    
    // Default directory and file name:
    //  1. a file name given via --save-json
    //  2. an existing project file is reused as is
    //  3. otherwise the name of the loaded image is taken, with its suffix
    //     replaced by ".json" (e.g. "section_042.png" -> "section_042.json")
    QString defaultDir;
    QString defaultName;
    if ( !m_saveJsonPath.isEmpty() ) {
        const QFileInfo sfi(m_saveJsonPath);
        defaultName = sfi.fileName();
        if ( sfi.suffix().isEmpty() ) defaultName += ".json";
        if ( sfi.absoluteDir().exists() )
            defaultDir = sfi.absolutePath();
    } else if ( !m_projectFileName.isEmpty() ) {
        const QFileInfo pfi(m_projectFileName);
        defaultDir  = pfi.absolutePath();
        defaultName = pfi.fileName();
    } else {
        // m_currentDisplayName holds the original path/URL (not the temp download)
        QString imgPath = m_currentDisplayName;
        if ( imgPath.isEmpty() && m_layerItem )
            imgPath = m_layerItem->filename();
        if ( !imgPath.isEmpty() ) {
            const bool isUrl = imgPath.contains("://");
            const QFileInfo ifi(isUrl ? QUrl(imgPath).path() : imgPath);
            if ( !ifi.completeBaseName().isEmpty() )
                defaultName = ifi.completeBaseName() + ".json";
            if ( !isUrl && ifi.absoluteDir().exists() )
                defaultDir = ifi.absolutePath();
        }
    }
    if ( !defaultDir.isEmpty() )
        dlg.setDirectory(defaultDir);
    if ( !defaultName.isEmpty() )
        dlg.selectFile(defaultName);
    // if ( !m_projectFileName.isEmpty() )
    //    dlg.setDirectory(QFileInfo(m_projectFileName).absoluteDir());

    auto* fnEdit = dlg.findChild<QLineEdit*>("fileNameEdit");
    if ( fnEdit && !m_projectFileName.isEmpty() )
        fnEdit->setText(QFileInfo(m_projectFileName).fileName());
    else if ( !m_projectFileName.isEmpty() )
        dlg.selectFile(QFileInfo(m_projectFileName).fileName());

    // --- Extra panel: Name, Comment, inline overwrite warning ---
    auto* extra = new QWidget(&dlg);
    auto* form  = new QFormLayout(extra);
    form->setContentsMargins(4, 6, 4, 2);
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    form->setVerticalSpacing(6);

    auto* nameEdit = new QLineEdit(extra);
    nameEdit->setPlaceholderText(tr("Your name"));
    form->addRow(tr("Name:"), nameEdit);

    auto* commentEdit = new QTextEdit(extra);
    commentEdit->setAcceptRichText(false);
    commentEdit->setFixedHeight(commentEdit->fontMetrics().lineSpacing() * 3 + 12);
    commentEdit->setPlaceholderText(tr("Comment explaining your changes"));
    form->addRow(tr("Comment:"), commentEdit);

    // Inline overwrite warning — always in the layout (no height shift), text color toggled
    auto* warnLabel = new QLabel(extra);
    warnLabel->setText(tr("⚠  File already exists and will be replaced."));
    warnLabel->setStyleSheet("color: transparent; font-style: italic;");  // invisible but sized
    form->addRow(QString(), warnLabel);

    // Append the extra panel into the file dialog's own layout
    auto* dlgLayout = dlg.layout();
    if ( auto* grid = qobject_cast<QGridLayout*>(dlgLayout) )
        grid->addWidget(extra, grid->rowCount(), 0, 1, grid->columnCount());
    else if ( auto* vbox = qobject_cast<QVBoxLayout*>(dlgLayout) )
        vbox->insertWidget(vbox->count() - 1, extra);
    else
        dlgLayout->addWidget(extra);

    // Keep the overwrite warning in sync with the filename field
    auto updateWarn = [&]() {
        bool show = false;
        if ( fnEdit ) {
            QString typed = fnEdit->text().trimmed();
            if ( !typed.isEmpty() ) {
                if ( QFileInfo(typed).suffix().isEmpty() ) typed += ".json";
                show = !Config::force && QFile::exists(dlg.directory().absoluteFilePath(typed));
            }
        }
        warnLabel->setStyleSheet(show ? "color: #e0a020; font-style: italic;"
                                      : "color: transparent; font-style: italic;");
    };
    if ( fnEdit ) connect(fnEdit, &QLineEdit::textChanged, &dlg, updateWarn);
    connect(&dlg, &QFileDialog::directoryEntered, &dlg, [&](const QString&){ updateWarn(); });

    if ( dlg.exec() != QDialog::Accepted ) return false;

    // Resolve the final file path (prefer what the user typed over the list selection)
    QString fileName;
    if ( fnEdit ) {
        QString typed = fnEdit->text().trimmed();
        if ( !typed.isEmpty() ) {
            if ( QFileInfo(typed).suffix().isEmpty() ) typed += ".json";
            fileName = dlg.directory().absoluteFilePath(typed);
        }
    }
    if ( fileName.isEmpty() ) fileName = dlg.selectedFiles().value(0);
    if ( fileName.isEmpty() ) return false;

    return saveProject(fileName, nameEdit->text().trimmed(), commentEdit->toPlainText().trimmed());
}

bool MainWindow::saveProject( const QString& filePath, const QString& name, const QString& comment )
{
    // Append this save as a new history entry
    QJsonObject entry;
    entry["savedAt"]  = QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss");
    entry["version"]  = QCoreApplication::applicationVersion();
    if ( !name.isEmpty() )    entry["name"]    = name;
    if ( !comment.isEmpty() ) entry["comment"] = comment;
    QJsonArray saveHistory = m_saveHistory;
    saveHistory.append(entry);

    QUndoStack* undoStack = m_imageView->undoStack();
    const bool compact = EditorStyle::instance().compactPolygonLayers() && m_layerItem;
    struct PolygonRecord {
        int undoIndex;
        const EditablePolygonCommand* command;
    };
    QHash<int, PolygonRecord> polygons;
    QHash<int, const LassoCutCommand*> polygonCuts;
    QJsonArray undoArray;
    for (int i = 0; i < undoStack->count(); ++i) {
        const auto* cmd = dynamic_cast<const AbstractCommand*>(undoStack->command(i));
        if (!cmd) continue;
        const QJsonObject json = cmd->toJson();
        if (compact && i < undoStack->index() && !cmd->isSilent()) {
            if (const auto* polygon = dynamic_cast<const EditablePolygonCommand*>(cmd)) {
                if (polygon->childLayerId() > 0 && json["layerId"].toInt(-1) == 0)
                    polygons.insert(polygon->childLayerId(), {int(undoArray.size()), polygon});
            } else if (const auto* cut = dynamic_cast<const LassoCutCommand*>(cmd)) {
                if (json["originalLayerId"].toInt(-1) == 0 && polygons.contains(cut->layerId()))
                    polygonCuts.insert(cut->layerId(), cut);
            }
        }
        undoArray.append(json);
    }

    QImage pristineSource;
    if (!polygonCuts.isEmpty()) {
        ImageLoader loader;
        if (loader.load(m_layerItem->filename(), true))
            pristineSource = loader.getImage();
    }

    QJsonArray layerArray;
    QSet<int> savedLayerIds;
    QSet<int> skippedLayerIds;
    QList<QJsonObject> duplicates;
    const auto warnSkippedLayer = [&](const QJsonObject& layer, const QString& reason) {
        const int id = layer["id"].toInt();
        const QString message = tr("Skipped layer \"%1\" (ID %2) because %3.")
            .arg(layer["name"].toString(), QString::number(id), reason);
        qWarning().noquote() << message;
        skippedLayerIds.insert(id);
    };
    
    // --- Main Layer ---
    if ( m_layerItem != nullptr ) {
     QJsonObject mainObj;
     mainObj["id"] = "0";
     mainObj["name"] = m_layerItem->name();
     QFileInfo fileInfo(m_layerItem->filename());
     mainObj["filename"] = fileInfo.fileName();
     mainObj["pathname"] = fileInfo.absolutePath();
     mainObj["md5checksum"] = m_layerItem->checksum();
     mainObj["filetime"] = fileInfo.lastModified().toString("yyyy-MM-dd HH:mm:ss");
     if ( m_saveImageDataInProjectFile ) {
      QByteArray ba;
      QBuffer buffer(&ba);
      if (!buffer.open(QIODevice::WriteOnly) || !m_layerItem->originalImage().save(&buffer, "PNG") || ba.isEmpty()) {
        showMessage(tr("Could not encode the main image as PNG."), 1);
        return false;
      }
      mainObj["data"] = QString::fromUtf8(ba.toBase64());
     }
     layerArray.append(mainObj);
     savedLayerIds.insert(0);
    }
    
    // --- Layers ---
    const auto& layers = m_imageView->layers();
    for ( int i = layers.size()-1; i >= 0; --i ) {
        Layer* layer = layers[i];
        if ( !layer || !layer->m_item || layer->m_deleted ) continue;
        layer->printself();
        QJsonObject layerObj;
        layerObj["id"] = layer->id();
        layerObj["name"] = layer->name();
        // Image -> Base64
        if ( layer->id() != 0 ) {
         if ( layer->m_srcLayerId >= 0 ) {
           layerObj["srcLayerId"] = layer->m_srcLayerId;
           layerObj["opacity"] = layer->opacity();
           layerObj["creator"] = layer->creator();
           duplicates.append(layerObj);
           continue;
         }
         const auto* cut = polygonCuts.value(layer->id());
         if (cut && cut->layer() == layer->m_item && !pristineSource.isNull() &&
             layer->creator() != "Inpainting") {
            const auto record = polygons.value(layer->id());
            QJsonObject polygonJson = undoArray[record.undoIndex].toObject();
            const QPolygonF original = PolygonLayerData::pointsFromJson(polygonJson["points"].toArray());
            const auto* model = record.command->model();
            const QPolygonF edited = model ? model->polygon() : original;
            const QImage& backup = cut->backup();
            const QImage expected = backup.hasAlphaChannel() ? backup : layer->m_image;
            const bool compareMask = !backup.hasAlphaChannel() && layer->m_binaryMask;
            const QImage comparable = expected.convertToFormat(
                compareMask ? QImage::Format_Grayscale8 : QImage::Format_ARGB32_Premultiplied);
            // Check the actual cut: overlaps, feathering or mask labels may affect its pixels.
            const auto matchesCut = [&](const QPolygonF& points) {
                const QImage candidate = PolygonLayerData::extract(pristineSource, points, cut->rect());
                return PolygonLayerData::samePixels(
                    compareMask ? PolygonLayerData::binaryMask(candidate) : candidate, comparable);
            };
            QPolygonF points = original;
            if (!matchesCut(points)) {
                points = edited != original && matchesCut(edited) ? edited : QPolygonF();
            }
            if (!points.isEmpty()) {
                if (points != original) {
                    polygonJson["layerPoints"] = PolygonLayerData::pointsToJson(points);
                    undoArray[record.undoIndex] = polygonJson;
                }
                layerObj["rebuildFromPolygon"] = true;
                layerObj["binaryMask"] = EditorStyle::instance().binaryMasking();
                layerObj["opacity"] = layer->opacity();
                layerObj["creator"] = layer->creator();
                layerArray.append(layerObj);
                savedLayerIds.insert(layer->id());
                continue;
            }
         }
         QImage image = layer->m_image;
         if (image.isNull()) {
             warnSkippedLayer(layerObj, tr("it has no image data"));
             continue;
         }
         const bool inpainting = layer->creator() == "Inpainting";
         const bool binaryMasking = !inpainting && !layer->m_bounds.isNull() &&
                                    EditorStyle::instance().binaryMasking();
         if (binaryMasking && !layer->m_binaryMask) {
             image = image.convertToFormat(QImage::Format_Alpha8).convertToFormat(QImage::Format_Indexed8);
             if (!image.isNull()) {
                 QList<QRgb> palette(256, qRgb(255, 255, 255));
                 palette[0] = qRgb(0, 0, 0);
                 image.setColorTable(palette);
                 for (int y = 0; y < image.height(); ++y) {
                     uchar* pixels = image.scanLine(y);
                     for (int x = 0; x < image.width(); ++x)
                         pixels[x] = pixels[x] > 0 ? 255 : 0;
                 }
             }
         }

         QByteArray png;
         QBuffer buffer(&png);
         if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG") || png.isEmpty()) {
             warnSkippedLayer(layerObj, tr("its image could not be encoded as PNG"));
             continue;
         }
         layerObj["data"] = QString::fromLatin1(png.toBase64());
         if (!inpainting)
             layerObj["binaryMask"] = binaryMasking;
         if (inpainting || binaryMasking) {
             layerObj["x"] = layer->m_bounds.x();
             layerObj["y"] = layer->m_bounds.y();
         }
         if (inpainting) {
             layerObj["width"] = layer->m_bounds.width();
             layerObj["height"] = layer->m_bounds.height();
             if (!layer->m_modelName.isEmpty())
                 layerObj["model"] = layer->m_modelName;
         }
        }
        layerObj["opacity"] = layer->opacity();
        layerObj["creator"] = layer->creator();
        layerArray.append(layerObj);
        savedLayerIds.insert(layer->id());
    }
    pristineSource = QImage();

    // Write copies after their sources so the loader can resolve chains of copies.
    while (!duplicates.isEmpty()) {
        QList<QJsonObject> unresolved;
        for (const QJsonObject& layer : duplicates) {
            const int sourceId = layer["srcLayerId"].toInt();
            if (savedLayerIds.contains(sourceId)) {
                layerArray.append(layer);
                savedLayerIds.insert(layer["id"].toInt());
            } else {
                unresolved.append(layer);
            }
        }
        if (unresolved.size() == duplicates.size()) {
            for (const QJsonObject& layer : unresolved)
                warnSkippedLayer(layer, tr("its source layer (ID %1) could not be saved").arg(layer["srcLayerId"].toInt()));
            break;
        }
        duplicates = std::move(unresolved);
    }

    if (!skippedLayerIds.isEmpty()) {
        QJsonArray validHistory;
        for (const QJsonValue& value : undoArray) {
            QJsonObject command = value.toObject();
            if (skippedLayerIds.contains(command["layerId"].toInt(-1)) ||
                skippedLayerIds.contains(command["originalLayerId"].toInt(-1)) ||
                skippedLayerIds.contains(command["newLayerId"].toInt(-1)) ||
                skippedLayerIds.contains(command["srcLayerId"].toInt(-1)) ||
                skippedLayerIds.contains(command["cutLayerId"].toInt(-1)))
                continue;
            if (skippedLayerIds.contains(command["childLayerId"].toInt(-1)))
                command["childLayerId"] = -1;
            validHistory.append(command);
        }
        undoArray = validHistory;
    }

    // --- Write JSON to file with controlled key order (saveHistory first) ---
    QSaveFile f(filePath);
    if (!f.open(QIODevice::WriteOnly)) return false;
    // Indent all lines after the first by 2 extra spaces so the value aligns inside the outer {}
    auto reindent = [](const QByteArray& src) -> QByteArray {
        QByteArray s = src;
        while (s.endsWith('\n') || s.endsWith('\r')) s.chop(1);
        QByteArray out;
        bool first = true;
        for (const QByteArray& line : s.split('\n')) {
            if (first) { out += line; first = false; }
            else        { out += "\n  " + line; }
        }
        return out;
    };
    QByteArray json;
    json += "{\n";
    json += "  \"saveHistory\": " + reindent(QJsonDocument(saveHistory).toJson(QJsonDocument::Indented)) + ",\n";
    json += "  \"layers\": "      + reindent(QJsonDocument(layerArray).toJson(QJsonDocument::Indented))    + ",\n";
    json += "  \"undoStack\": "   + reindent(QJsonDocument(undoArray).toJson(QJsonDocument::Indented))     + "\n";
    json += "}\n";
    if (f.write(json) != json.size() || !f.commit())
        return false;
    m_saveHistory = saveHistory;
    
    // --- Set clean flag in undo stack ---
    m_imageView->undoStack()->setClean();
    
    // --- Misc ---
    m_projectFileName = filePath;
    if (skippedLayerIds.isEmpty())
        showMessage(tr("Saved project history file '%1'").arg(filePath));
    else
        showMessage(tr("Project saved with warnings. See Messages for details."));
    
    return true;
}

bool MainWindow::loadProject( const QString& filePath, bool skipMainImage )
{
  qCDebug(logEditor) << "MainWindow::loadProject(): filename=" << filePath << ", skipMainImage =" << skipMainImage;
  {
    QFile f(filePath);
    if ( !f.open(QIODevice::ReadOnly) ) return false;
    m_projectFileName = filePath;
    QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    f.close();
    if ( !doc.isObject() ) return false;
    QJsonObject root = doc.object();

    // Carry over save history from the loaded file so re-saves accumulate it
    m_saveHistory = root["saveHistory"].toArray();

    // --- Loading and verify main image ---
    QJsonArray layerArray = root["layers"].toArray();
    if ( !skipMainImage ) {
      bool foundMainImage = false;
      for ( const QJsonValue& v : layerArray ) {
        QJsonObject layerObj = v.toObject();
        QString name = layerObj["name"].toString();
        int id = layerObj["id"].toInt();
        if ( id == 0 ) {
          QString filename = layerObj["filename"].toString();
          QString pathname = layerObj["pathname"].toString();
          QString fullfilename = pathname+"/"+filename;
          if ( !loadImage(fullfilename,true) ) {
           showMessage(QString("Cannot find '%1'").arg(fullfilename),1);
           return false;
          }
          foundMainImage = true;
        }
      }
      if ( foundMainImage == false ) {
        showMessage(QString("The main image is missing from the project file. Use the --file option to specify it."),1);
        return false;
      }
    }
    
    // --- Check whether the main input image and the main project image are identical ---
    if ( !skipMainImage ) {
      for ( const QJsonValue& v : layerArray ) {
         QJsonObject layerObj = v.toObject();
         QString name = layerObj["name"].toString();
         int id = layerObj["id"].toInt();
         if ( id == 0 && !Config::skipValidation ) {
            QString filename = layerObj["filename"].toString();
            if ( filename != m_mainImageName ) {
              if ( QWidgetUtils::showImageMismatchError(m_mainImageName,filename) ) {
               QUndoStack* undoStack = m_imageView->undoStack();
               if ( undoStack != nullptr ) undoStack->clear();
               m_imageView->clearLayers();
               return loadProject(filePath,false);
              } else {
               showMessage(QString("Abort loading '%1'").arg(filePath),1);
               // return false;
              }
            }
         }
      }
    }
    
    // --- Clear current scene ---
    QUndoStack* undoStack = m_imageView->undoStack();

    if ( skipMainImage && undoStack != nullptr && undoStack->index() > 0 ) {
        // Block signals so the indexChanged lambda (which does complex UI operations
        // like setOnlyCageVisible, updateLayerList) does not fire during the undo loop.
        // The actual undo() method of each command still runs — that restores base-image
        // pixels, removes overlay LayerItems from the scene, etc.
        undoStack->blockSignals(true);
        undoStack->setIndex(0);
        undoStack->blockSignals(false);

        // Any LayerItem removed from the scene by undo() (but not yet deleted) must be
        // deleted explicitly — scene->clear() below only touches items still in the scene.
        for ( Layer* layer : m_imageView->layers() ) {
            if ( layer->m_item && !layer->m_item->scene() ) {
                delete layer->m_item;
                layer->m_item = nullptr;
            }
        }
    }

    if ( undoStack != nullptr ) undoStack->clear();

    // Mirror what loadImage() does: detach m_layerItem, clear the scene (which deletes
    // all overlay LayerItems still in it), then re-attach m_layerItem.
    if ( skipMainImage ) {
        // Clear selection pointers BEFORE scene->clear() so they don't become dangling.
        // m_selectedLayer and m_selectedLayers in ImageView would otherwise point to
        // freed LayerItems and crash in the indexChanged lambda during subsequent push()es.
        m_imageView->setSelectedLayer(0, static_cast<LayerItem*>(nullptr));
        auto* scene = m_imageView->getScene();
        scene->removeItem(m_layerItem);
        scene->clear();
        scene->addItem(m_layerItem);
        m_imageView->clearLayers();
    }

    QHash<int, PolygonLayerData::Cut> polygonCuts;
    int invalidPolygonLayer = -1;
    PolygonLayerData::rebuild(root, m_layerItem ? m_layerItem->originalImage() : QImage(),
                              polygonCuts, invalidPolygonLayer, /*bestEffort=*/true);
    bool hasLayerWarnings = false;
    const auto warnSkippedLayer = [&](const QJsonObject& layer, const QString& reason) {
        const QString message = tr("Skipped layer \"%1\" (ID %2) because %3.")
            .arg(layer["name"].toString(), QString::number(layer["id"].toInt(-1)), reason);
        qWarning().noquote() << message;
        hasLayerWarnings = true;
    };

    // --- Parsing layers (does not contain layer positions) ---
    // Pass 1: load embedded or reconstructed layer images.
    int nCreatedLayers = 0;
    for ( const QJsonValue& v : layerArray ) {
      QJsonObject layerObj = v.toObject();
      int id = layerObj["id"].toInt();
      if ( id != 0 ) {
        QString name = layerObj["name"].toString();
        const auto polygonCut = polygonCuts.constFind(id);
        if (layerObj.contains("data") || polygonCut != polygonCuts.cend()) {
         QRect rect;
         LayerItem* newLayer = nullptr;
         QImage mask;
         const QString creator = layerObj.value("creator").toString();
         bool isBinaryMask = false;
         if (polygonCut != polygonCuts.cend()) {
           rect = polygonCut->bounds;
           mask = polygonCut->image;
           newLayer = new LayerItem(name, mask);
         } else {
           const QString encodedImage = layerObj["data"].toString();
           if (encodedImage.isEmpty()) {
             warnSkippedLayer(layerObj, tr("its embedded image data is empty"));
             continue;
           }
           const QByteArray ba = QByteArray::fromBase64(encodedImage.toUtf8());
           if (!mask.loadFromData(ba, "PNG")) {
             warnSkippedLayer(layerObj, tr("its embedded image could not be decoded as PNG"));
             continue;
           }
           isBinaryMask = layerObj.value("binaryMask").toBool(false);
           int x = layerObj.value("x").toInt(-1);
           int y = layerObj.value("y").toInt(-1);
           // fix by Claude to ensure that m_bounds is always defined correctly
           if ( !(  x > 0 && y > 0 ) ) {
             QJsonArray undoArray = root["undoStack"].toArray();
             for ( const QJsonValue& v : undoArray ) {
               QJsonObject cmdObj = v.toObject();
               QString type = cmdObj["type"].toString();
               if ( type == "LassoCut" || type == "LassoCutCommand" ) {
                 if( id == cmdObj["newLayerId"].toInt(-1) ) {
                   QJsonObject r = cmdObj["rect"].toObject();
                   x = r["x"].toInt();
                   y = r["y"].toInt();
                 }
               }
             }
           }
           rect = QRect(x,y,mask.width(), mask.height());
           // binary masking (skip for inpainting layers — they carry real pixel data)
           if ( creator == "Inpainting" ) {
              if ( mask.format() != QImage::Format_ARGB32 )
                  mask = mask.convertToFormat(QImage::Format_ARGB32);
              alphaBleedImage(mask);
              newLayer = new LayerItem(name, mask);
              isBinaryMask = false;
           } else if ( isBinaryMask && m_layerItem ) {
             if (mask.depth() != 8) {
               mask.convertTo(QImage::Format_Grayscale8);
               if (mask.isNull()) {
                 warnSkippedLayer(layerObj, tr("its binary mask could not be converted"));
                 continue;
               }
             }
             QImage mainImage = m_layerItem->image();
             QImage subImage = mainImage.copy(x, y, mask.width(), mask.height());
             subImage = subImage.convertToFormat(QImage::Format_ARGB32);
             int backgroundPixelColor = Config::isWhiteBackgroundImage ? 255 : 0;
             for ( int y = 0; y < subImage.height(); ++y ) {
              QRgb *rowData = reinterpret_cast<QRgb*>(subImage.scanLine(y));
              const uchar *maskData = mask.constScanLine(y);
              for ( int x = 0; x < subImage.width(); ++x ) {
               // if ( maskData[x] != 255 ) {
               //  rowData[x] = qRgba(qRed(rowData[x]), qGreen(rowData[x]), qBlue(rowData[x]), 0);
               // }
               if (maskData[x] != 255 || (qRed(rowData[x]) == backgroundPixelColor && qGreen(rowData[x]) == backgroundPixelColor && qBlue(rowData[x]) == backgroundPixelColor)) {
                 rowData[x] = qRgba(qRed(rowData[x]), qGreen(rowData[x]), qBlue(rowData[x]), 0);
               }
              }
             }
             newLayer = new LayerItem("SubImage",subImage);
           } else if ( EditorStyle::instance().binaryMasking() && x >= 0 && y >= 0 && m_layerItem ) {
              if ( mask.format() != QImage::Format_ARGB32 && mask.format() != QImage::Format_ARGB32_Premultiplied ) {
                mask = mask.convertToFormat(QImage::Format_ARGB32);
              }
              QImage mainImage = m_layerItem->image();
              QImage subImage = mainImage.copy(x, y, mask.width(), mask.height());
              subImage = subImage.convertToFormat(QImage::Format_ARGB32);
              int backgroundPixelColor = Config::isWhiteBackgroundImage ? 255 : 0;
              for ( int y = 0; y < subImage.height(); ++y ) {
               auto *rowData = reinterpret_cast<QRgb*>(subImage.scanLine(y));
               const auto *maskRowData = reinterpret_cast<const QRgb*>(mask.constScanLine(y));  
               for ( int x = 0; x < subImage.width(); ++x ) {
                // OLD: if ( qRed(rowData[x]) == backgroundPixelColor || qAlpha(maskRowData[x]) != 255 ) {
                if ( qRed(rowData[x]) == backgroundPixelColor && qGreen(rowData[x]) == backgroundPixelColor && qBlue(rowData[x]) == backgroundPixelColor && qAlpha(maskRowData[x]) == 255 ) {
                 rowData[x] = 0; 
                }
               }
              }
              newLayer = new LayerItem("SubImage",subImage);
              isBinaryMask = false;
           } else {
              newLayer = new LayerItem("MaskImage",mask);
              isBinaryMask = false;
           }
         }
         newLayer->setIndex(id);
         newLayer->setParent(this);
         newLayer->setUndoStack(m_imageView->undoStack());
         Layer* layer = new Layer(id,mask);
         layer->m_binaryMask = isBinaryMask;
         layer->m_name      = name;
         layer->m_creator   = creator;
         layer->m_modelName = layerObj.value("model").toString();
         layer->m_item    = newLayer;
         layer->m_bounds = rect;
         newLayer->setLayer(layer);
         m_imageView->layers().push_back(layer);
         m_imageView->getScene()->addItem(newLayer);
         nCreatedLayers += 1;
        } else if (PolygonLayerData::isCompact(layerObj)) {
          warnSkippedLayer(layerObj, tr("it could not be rebuilt from the polygon history"));
        } else if (!layerObj.contains("srcLayerId")) {
          warnSkippedLayer(layerObj, tr("it has no image data or source layer reference"));
        }
      }
    }
    // Pass 2: load duplicate layers (srcLayerId), source is now in scene
    for ( const QJsonValue& v : layerArray ) {
      QJsonObject layerObj = v.toObject();
      int id = layerObj["id"].toInt();
      if ( id != 0 && layerObj.contains("srcLayerId") ) {
        QString name = layerObj["name"].toString();
        const int srcId = layerObj["srcLayerId"].toInt(-1);
        LayerItem* srcItem = nullptr;
        for ( auto* item : m_imageView->getScene()->items() ) {
          auto* li = dynamic_cast<LayerItem*>(item);
          if ( li && li->id() == srcId ) { srcItem = li; break; }
        }
        if ( srcItem ) {
          LayerItem* newLayer = new LayerItem(name, srcItem->pixmap());
          newLayer->setIndex(id);
          newLayer->setParent(this);
          newLayer->setUndoStack(m_imageView->undoStack());
          Layer* layer = new Layer(id, srcItem->image());
          layer->m_name       = name;
          layer->m_creator    = layerObj.value("creator").toString();
          layer->m_srcLayerId = srcId;
          layer->m_item       = newLayer;
          newLayer->setLayer(layer);
          m_imageView->layers().push_back(layer);
          m_imageView->getScene()->addItem(newLayer);
          nCreatedLayers += 1;
        } else {
          warnSkippedLayer(layerObj, tr("its source layer (ID %1) could not be loaded").arg(srcId));
        }
      }
    }
    if ( nCreatedLayers > 0 ) {
      rebuildLayerList();
    }
    
    QList<LayerItem*> layers;
    for ( auto* item : m_imageView->getScene()->items(Qt::DescendingOrder) ) {
      auto* layer = dynamic_cast<LayerItem*>(item);
      if ( layer ) {
        layers << layer;
      }  
    }

    // --- 3. Restore Undo/Redo Stack ---
    // Suppress both screen repaints and intermediate QPixmap::fromImage() conversions
    // during loading. Each push() would otherwise trigger updatePixmap() and
    // prepareGeometryChange() for every command. We apply the final pixmap once at the end.
    m_imageView->setUpdatesEnabled(false);
    for (auto* item : m_imageView->getScene()->items()) {
        if (auto* li = dynamic_cast<LayerItem*>(item))
            li->setSuppressPixmapUpdate(true);
    }
    QHash<int, QRectF> boundingBoxLayerMap;
    QList<EditablePolygonCommand*> editablePolygonCommands;
    EditablePolygonCommand* editablePolyCommand = nullptr;
    bool legacyPolygonWithoutLayerId = false;
    QHash<int, EditablePolygonCommand*> polygonControllers;
    QJsonArray undoArray = root["undoStack"].toArray();
    for ( const QJsonValue& v : undoArray ) {
        QJsonObject cmdObj = v.toObject();
        QString type = cmdObj["type"].toString();
        QString text = cmdObj["text"].toString();
        qCDebug(logEditor) << "MainWindow::loadProject(): Found undo call: type=" << type << ", text=" << text;
        AbstractCommand* cmd = nullptr;
        if (type == "LayerMaskEdit") {
           cmd = LayerMaskEditCommand::fromJson(cmdObj, layers);
        } else if ( type == "PaintStroke" || type == "PaintStrokeCommand" ) {
           cmd = PaintStrokeCommand::fromJson(cmdObj, layers);
        } else if ( type == "LassoCut" || type == "LassoCutCommand" ) {
           const int id = cmdObj["newLayerId"].toInt(-1);
           const auto polygonCut = polygonCuts.constFind(id);
           const QImage cutImage = polygonCut == polygonCuts.cend() ? QImage() : polygonCut->image;
           auto* cutCommand = LassoCutCommand::fromJson(cmdObj, layers, nullptr, cutImage);
           cmd = cutCommand;
           if ( cutCommand != nullptr ) {
             cutCommand->setController(polygonControllers.value(id, legacyPolygonWithoutLayerId ? editablePolyCommand : nullptr));
             boundingBoxLayerMap.insert(cutCommand->layerId(),cutCommand->rect());
           }
        } else if ( type == "MoveLayer" || type == "MoveLayerCommand" ) {
           cmd = MoveLayerCommand::fromJson(cmdObj, layers);
        } else if ( type == "MirrorLayer" || type == "MirrorLayerCommand" ) {
           cmd = MirrorLayerCommand::fromJson(cmdObj, layers);
        } else if ( type == "CageWarp" || type == "CageWarpCommand" ) {
           cmd = CageWarpCommand::fromJson(cmdObj, layers);
        } else if ( type == "TransformLayer" || type == "TransformLayerCommand" ) {
           cmd = TransformLayerCommand::fromJson(cmdObj, layers);
        } else if ( type == "PerspectiveTransform" || type == "PerspectiveTransformCommand" ) {
           // cmd = PerspectiveTransformCommand::fromJson(cmdObj, layers);
        } else if ( type == "PerspectiveWarp" || type == "PerspectiveWarpCommand" ) {
           cmd = PerspectiveWarpCommand::fromJson(cmdObj, layers);
        } else if ( type == "EditablePolygon" || type == "EditablePolygonCommand" ) {
           cmd = EditablePolygonCommand::fromJson(cmdObj, layers);
           editablePolyCommand = dynamic_cast<EditablePolygonCommand*>(cmd);
           legacyPolygonWithoutLayerId = !cmdObj.contains("childLayerId");
           if ( editablePolyCommand != nullptr ) {
             if (editablePolyCommand->childLayerId() > 0)
                 polygonControllers.insert(editablePolyCommand->childLayerId(), editablePolyCommand);
             int npolygons = m_imageView->pushEditablePolygon(editablePolyCommand->model());
             if (legacyPolygonWithoutLayerId || (npolygons < 0 && editablePolyCommand->childLayerId() > 0)) {
               editablePolygonCommands.push_back(editablePolyCommand);
             }
           }
        } else if ( type == "DuplicateLayer" || type == "DuplicateLayerCommand" ) {
            cmd = DuplicateLayerCommand::fromJson(cmdObj, layers);
        } else if ( type == "SetPivot" ) {
            cmd = SetPivotCommand::fromJson(cmdObj, layers);
        } else if ( type == "DeleteUndoEntry" || type == "DeleteUndoEntryCommand" ) {
            cmd = DeleteUndoEntryCommand::fromJson(undoStack, cmdObj, layers);
        } else {
           qDebug() << LogColor::Red << "MainWindow::loadProject(): " << type << " not yet processed."  << LogColor::Reset;
        }
        // ggf. weitere Command-Typen hier hinzufügen
        if ( cmd )
          undoStack->push(cmd);
    }
    
    // --- 4. Correct misnamed polygon - layer couples ---
    if ( !editablePolygonCommands.isEmpty() ) {
      for ( int i = 0; i < editablePolygonCommands.size(); i++ ) {
        QRectF polyBox = editablePolygonCommands[i]->polygon().boundingRect();
        int bestMatchLayerId = -1;
        double smallestArea = std::numeric_limits<double>::max();
        QHashIterator<int, QRectF> ibt(boundingBoxLayerMap);
        while ( ibt.hasNext() ) {
          ibt.next();
          QRectF layerBox = ibt.value();
          if ( layerBox.contains(polyBox) ) {
            double currentArea = layerBox.width() * layerBox.height();
            if ( currentArea < smallestArea ) {
                smallestArea = currentArea;
                bestMatchLayerId = ibt.key();
            }
          }
        }
        if ( bestMatchLayerId != -1 ) {
            editablePolygonCommands[i]->setChildLayerId(bestMatchLayerId);
            editablePolygonCommands[i]->setName(QString("Polygon %1").arg(bestMatchLayerId));
        } else {
            QRectF polyBox = editablePolygonCommands[i]->polygon().boundingRect();
            qDebug() << "WARNING: No layer match found for polygon " << editablePolygonCommands[i]->text() << ": " << polyBox;
            QHashIterator<int, QRectF> ibt(boundingBoxLayerMap);
            while ( ibt.hasNext() ) {
              ibt.next();
              QRectF layerBox = ibt.value();
              qDebug() << " + layer " << ibt.key() << " rect :" << layerBox;
            }
        }
      }
    }
    
    // --- 5. Fix z-order and inpainting positions after load ---
    // loadImage() calls scene->clear() and re-adds the base layer at z=1. All other layers
    // added in Pass 1 default to z=0, which places them behind the base. Fresh creation sets
    // z = base+1 via createNewLayer()/executeInpainting(), but that code does not run on load.
    // Fix: collect all non-base layers, sort by id (= creation order) so the layer created
    // first gets the lowest z, and assign ascending z-values starting at base+1. Inpainting
    // layers additionally need their scene position corrected (image coords → scene coords).
    if ( m_layerItem ) {
        const qreal baseZ = m_layerItem->zValue();
        QList<Layer*> sortedLayers;
        for ( Layer* layer : m_imageView->layers() )
            if ( layer->m_item && layer->m_item != m_layerItem )
                sortedLayers.append(layer);
        std::sort(sortedLayers.begin(), sortedLayers.end(),
                  [](Layer* a, Layer* b){ return a->id() < b->id(); });
        for ( int i = 0; i < sortedLayers.size(); ++i ) {
            Layer* layer = sortedLayers[i];
            layer->m_item->setZValue(baseZ + 1.0 + i);
            if ( layer->creator() == "Inpainting" ) {
                if ( !layer->m_bounds.isNull() )
                    layer->m_item->setPos(m_layerItem->mapToScene(QPointF(layer->m_bounds.topLeft())));
                layer->m_item->setFlag(QGraphicsItem::ItemIsMovable, false);
                if ( auto* li = dynamic_cast<LayerItem*>(layer->m_item) )
                    li->resetDragStartPos();
            }
        }
    }

    // Re-enable updates: apply the final pixmap to every layer once, then repaint.
    for (auto* item : m_imageView->getScene()->items()) {
        if (auto* li = dynamic_cast<LayerItem*>(item)) {
            li->setSuppressPixmapUpdate(false);
            li->updatePixmap();
        }
    }
    m_imageView->setUpdatesEnabled(true);
    m_imageView->applyDisplayAdjustments();
    m_imageView->viewport()->update();

    // --- 6. set clean flag in undo stack ---
    // Called after all synchronous post-load operations so any signals they emit
    // are already processed. The deferred call catches any QTimer::singleShot(0)
    // operations that were queued before loadProject() was invoked (e.g., openBigTiff).
    m_imageView->undoStack()->setClean();
    QTimer::singleShot(0, this, [this]{
        if (m_imageView && m_imageView->undoStack())
            m_imageView->undoStack()->setClean();
    });

    if (hasLayerWarnings)
        showMessage(tr("Project loaded with warnings. See Messages for details."));

    return true;
  }
}

void MainWindow::loadHistory( const QString& file )
{
  qCDebug(logEditor) << "MainWindow::loadHistory(): filename =" << file;
  {
    QFile f(file);
    if ( !f.open(QIODevice::ReadOnly) )
        return;
    loadProject(file, m_layerItem == nullptr ? false : true ); 
  }
}

void MainWindow::openHistory()
{
  qCDebug(logEditor) << "MainWindow::openHistory(): Open history...";

  QDialog dlg(this);
  dlg.setWindowTitle(tr("Open history file"));
  dlg.setMinimumSize(700, 420);

  QTabWidget* tabs = new QTabWidget(&dlg);

  // --- Tab 0: local file ---
  QFileDialog* fileDlg = new QFileDialog(tabs);
  fileDlg->setWindowFlags(Qt::Widget);
  fileDlg->setOption(QFileDialog::DontUseNativeDialog);
  fileDlg->setOption(QFileDialog::DontUseCustomDirectoryIcons);
  fileDlg->setFileMode(QFileDialog::ExistingFile);
  fileDlg->setNameFilter(tr("JSON Files (*.json);;All Files (*)"));
  for ( auto* btn : fileDlg->findChildren<QDialogButtonBox*>() )
    btn->hide();
  connect(fileDlg, &QFileDialog::fileSelected, &dlg, [&dlg](const QString&){ dlg.accept(); });
  tabs->addTab(fileDlg, tr("Open from local disk"));

  // --- Tab 1: URL ---
  QWidget* urlTab = new QWidget;
  QVBoxLayout* urlLayout = new QVBoxLayout(urlTab);
  QLabel* urlLabel = new QLabel(tr("Project file URL (https:// or github://):"), urlTab);
  QLineEdit* urlEdit = new QLineEdit(urlTab);
  urlEdit->setPlaceholderText("https://  or  github://path/to/project.json");
  QPushButton* urlLoadBtn = new QPushButton(tr("Load"), urlTab);
  urlLayout->addWidget(urlLabel);
  urlLayout->addWidget(urlEdit);
  urlLayout->addWidget(urlLoadBtn);
  urlLayout->addStretch();
  connect(urlLoadBtn, &QPushButton::clicked, &dlg, [&](){
    if ( !urlEdit->text().trimmed().isEmpty() ) dlg.accept();
  });
  connect(urlEdit, &QLineEdit::returnPressed, &dlg, [&](){
    if ( !urlEdit->text().trimmed().isEmpty() ) dlg.accept();
  });
  tabs->addTab(urlTab, tr("Open from web"));

  QDialogButtonBox* bbox = new QDialogButtonBox(QDialogButtonBox::Cancel);
  connect(bbox, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

  QVBoxLayout* mainLayout = new QVBoxLayout(&dlg);
  mainLayout->addWidget(tabs);
  mainLayout->addWidget(bbox);

  if ( dlg.exec() != QDialog::Accepted ) return;

  QString fileName;
  if ( tabs->currentIndex() == 0 ) {
    const QStringList sel = fileDlg->selectedFiles();
    if ( sel.isEmpty() ) return;
    fileName = sel.first();
  } else {
    fileName = urlEdit->text().trimmed();
    if ( fileName.isEmpty() ) return;
  }

  // expand github:// shorthand
  if ( fileName.startsWith("github://") )
    fileName = EditorStyle::instance().githubBaseUrl() + "/" + fileName.mid(9);

  // download if URL
  if ( fileName.startsWith("http://") || fileName.startsWith("https://") ) {
    auto downloadUrl = [&](const QString& url) -> QString {
      QNetworkAccessManager nam;
      QUrl qurl(url);
      QNetworkRequest req(qurl);
      req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                       QNetworkRequest::NoLessSafeRedirectPolicy);
      req.setSslConfiguration(QSslConfiguration::defaultConfiguration());
      QNetworkReply* reply = nam.get(req);
      QObject::connect(reply, &QNetworkReply::sslErrors, reply,
                       [reply](const QList<QSslError>&){ reply->ignoreSslErrors(); });
      QProgressDialog prog(tr("Downloading project…"), tr("Cancel"), 0, 0, this);
      prog.setWindowModality(Qt::WindowModal);
      prog.setMinimumDuration(400);
      prog.setMinimumWidth(420);
      QObject::connect(reply, &QNetworkReply::downloadProgress, &prog,
          [&prog](qint64 got, qint64 total) {
              prog.setMaximum(total > 0 ? static_cast<int>(total) : 0);
              prog.setValue(static_cast<int>(got));
          });
      QObject::connect(&prog, &QProgressDialog::canceled, reply, &QNetworkReply::abort);
      QEventLoop loop;
      QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
      loop.exec();
      if ( reply->error() != QNetworkReply::NoError ) {
        QMessageBox::critical(this, tr("Download failed"), reply->errorString());
        reply->deleteLater();
        return {};
      }
      const QByteArray data = reply->readAll();
      reply->deleteLater();
      const QString tempPath = QDir::tempPath() + "/imageeditor_project_download.json";
      QFile f(tempPath);
      if ( !f.open(QIODevice::WriteOnly) ) return {};
      f.write(data);
      f.close();
      return tempPath;
    };
    std::cout << "Downloading project from URL: " << fileName.toStdString() << std::endl;
    fileName = downloadUrl(fileName);
    if ( fileName.isEmpty() ) return;
  }

  loadHistory(fileName);
}

// ---------------------- Mask Image ----------------------
void MainWindow::createMaskImage()
{
    LayerItem* item = m_imageView->baseLayer();
    if ( item ) {
      m_imageView->createMaskLayer(item->image().size());
    }
}

// ---------------------- Create ----------------------
void MainWindow::createDockWidgets()
{
  qCDebug(logEditor) << "MainWindow::createDockWidgets(): Processing...";
  {
   // overview dock — always in layout (hidden when flag is off); order: overview → layers → history
   m_overviewWidget = new OverviewWidget;
   m_overviewDock = new QDockWidget(tr("Overview"), this);
   m_overviewDock->setAllowedAreas(Qt::RightDockWidgetArea);
   m_overviewDock->setFeatures(QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetMovable);
   m_overviewDock->setWidget(m_overviewWidget);
   addDockWidget(Qt::RightDockWidgetArea, m_overviewDock);

   // layer dock — placed below overview
   m_layerDock = new QDockWidget("Layers", this);
   m_layerDock->setAllowedAreas(Qt::RightDockWidgetArea);
   m_layerList = new QListWidget;
   m_layerList->setFocusPolicy(Qt::NoFocus);
   m_layerList->setSelectionMode(QAbstractItemView::SingleSelection);
   m_layerList->setDragDropMode(QAbstractItemView::InternalMove);
   m_layerList->setDefaultDropAction(Qt::MoveAction);
   m_layerDock->setWidget(m_layerList);
   // color correction + histogram dock — sits directly below overview
   if (EditorStyle::instance().showHistogram()) {
       m_histogramWidget = new HistogramWidget;
       m_histogramWidget->setBrightness(EditorStyle::instance().brightness());
       m_histogramWidget->setContrast(EditorStyle::instance().contrast());
       m_histogramDock = new QDockWidget(tr("Color Correction"), this);
       m_histogramDock->setAllowedAreas(Qt::RightDockWidgetArea);
       m_histogramDock->setFeatures(QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetMovable);
       m_histogramDock->setWidget(m_histogramWidget);
       addDockWidget(Qt::RightDockWidgetArea, m_histogramDock);
       splitDockWidget(m_overviewDock, m_histogramDock, Qt::Vertical);
       splitDockWidget(m_histogramDock, m_layerDock, Qt::Vertical);
   } else {
       splitDockWidget(m_overviewDock, m_layerDock, Qt::Vertical);
   }
   for ( Layer* layer : m_imageView->layers() ) {
    QListWidgetItem* item = new QListWidgetItem(layer->name(), m_layerList);
    item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
    item->setCheckState(layer->m_visible ? Qt::Checked : Qt::Unchecked);
    QIcon eyeIcon(layer->m_visible ? ":/icons/eye_open.png" : ":/icons/eye_closed.png");
    item->setIcon(eyeIcon);
   }
   connect(m_layerList, &QListWidget::itemChanged, this, &MainWindow::toggleLayerVisibility);
   connect(m_imageView, &ImageView::layerAdded, this, &MainWindow::rebuildLayerList);
   connect(m_imageView, &ImageView::lassoLayerAdded, this, &MainWindow::newLassoLayerCreated);
   // Reihenfolge Drag & Drop → Scene aktualisieren
   connect(m_layerList->model(), &QAbstractItemModel::rowsMoved, this, [this]() {
     const int count = m_layerList->count();
     for ( int i=0 ; i<count ; ++i ) {
       QListWidgetItem* item = m_layerList->item(i);
       Layer* layer = static_cast<Layer*>(item->data(Qt::UserRole).value<void*>());
       if ( layer && layer->m_item ) {
         layer->m_item->setZValue(count - i); // oberste Layer = höchster Z-Wert
       }
     }
     m_imageView->getScene()->update();
   });
   // Kontextmenü für Layer
   m_layerList->setContextMenuPolicy(Qt::CustomContextMenu);
   connect(m_layerList, &QListWidget::customContextMenuRequested,this, &MainWindow::showLayerContextMenu);
   connect(m_layerList, &QListWidget::itemClicked, this, &MainWindow::onLayerItemClicked);
   connect(m_imageView, &ImageView::viewportChanged, this, [this](const QRectF& vis, const QRectF& full) {
       if ( m_overviewWidget && m_overviewDock && m_overviewDock->isVisible() )
           m_overviewWidget->setVisibleRect(vis, full);
   });
   connect(m_overviewDock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
       if ( visible && m_overviewWidget && m_imageView ) {
           const QRectF vis  = m_imageView->mapToScene(m_imageView->viewport()->rect()).boundingRect();
           const QRectF full = m_imageView->sceneRect();
           m_overviewWidget->setVisibleRect(vis, full);
       }
   });
   connect(m_overviewWidget, &OverviewWidget::centerRequested, this, [this](const QPointF& scenePos) {
       m_statusPosLabel->setText(QString("|  Pos: %1, %2")
           .arg(qRound(scenePos.x())).arg(qRound(scenePos.y())));
#ifdef HASTIFF
       if ( m_centralStack->currentIndex() == 2 ) { m_bigTiffViewer->centerOn(scenePos); return; }
#endif
#ifdef HASHDF5
       if ( m_centralStack->currentIndex() == 3 ) { m_hdf5Viewer->centerOn(scenePos); return; }
#endif
       m_imageView->centerOn(scenePos);
   });

   // histogram widget signals (dock was already created above near layer dock)
   if (m_histogramWidget) {
       connect(m_histogramWidget, &HistogramWidget::brightnessChanged, this, [this](int v) {
           EditorStyle::instance().setBrightness(v);
           m_imageView->setBrightness(v);
#ifdef HASTIFF
           if (m_bigTiffViewer) m_bigTiffViewer->setBrightness(v);
#endif
#ifdef HASHDF5
           if (m_hdf5Viewer) m_hdf5Viewer->setBrightness(v);
#endif
           scheduleOverviewRefresh();
       });
       connect(m_histogramWidget, &HistogramWidget::contrastChanged, this, [this](int v) {
           EditorStyle::instance().setContrast(v);
           m_imageView->setContrast(v);
#ifdef HASTIFF
           if (m_bigTiffViewer) m_bigTiffViewer->setContrast(v);
#endif
#ifdef HASHDF5
           if (m_hdf5Viewer) m_hdf5Viewer->setContrast(v);
#endif
           scheduleOverviewRefresh();
       });
   }

   // history dock
   m_undoView = new QUndoView(m_imageView->undoStack());
   m_undoView->setFocusPolicy(Qt::NoFocus);
   m_undoView->setContextMenuPolicy(Qt::CustomContextMenu);
   m_undoViewDelegate = new DarkHistoryDelegate(m_undoView);
   m_undoView->setItemDelegate(m_undoViewDelegate);
   //** m_undoViewDelegate->setHighlightedRows({1, 2});
   m_undoView->setWindowTitle("History");
   m_undoView->setStyleSheet("QUndoView { background-color: #1e1e1e; border: none; }");
 
 #ifdef TTT  
   m_undoView->setStyleSheet(
      /* Gesamtansicht */
      "QUndoView {"
      "   background-color: #1e1e1e;" // Dunkles Anthrazit
      "   color: #e0e0e0;"            // Hellgraue Schrift für gute Lesbarkeit
      "   border: 1px solid #333333;"
      "   outline: none;"             // Entfernt den Fokus-Rahmen
      "}"
      /* Einzelne Einträge */
      "QUndoView::item {"
      "   padding: 6px 10px;"
      "   border-bottom: 1px solid #2d2d2d;"
      "}"
      /* Die "Zukunft" (Rückgängig gemachte Befehle) */
      "QUndoView::item:!enabled {"
      "   color: #555555;"           
      "   background-color: #1a1a1a;" 
      "   font-style: italic;"
      "}"
      /* Hover-Effekt (Maus fährt drüber) */
      "QUndoView::item:hover {"
      "   background-color: #333333;"
      "}"
      /* Der aktuell ausgewählte/aktive Stand */
      "QUndoView::item:selected {"
      "   background-color: #094771;" // Dunkelblaues Highlight
      "   color: #ffffff;"
      "   border-left: 3px solid #007acc;" // Akzent-Linie links
      "}"
   );
 #endif
 
   // m_undoView->setAlternatingRowColors(true);
   m_historyDock = new QDockWidget("Undo History", this);
   m_historyDock->setFocusPolicy(Qt::NoFocus);
   m_historyDock->setWidget(m_undoView);
   m_historyDock->setAllowedAreas(Qt::RightDockWidgetArea);
   m_historyDock->setFeatures(QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetMovable);

   // Custom title bar: title label + save-history info button + close button
   {
       auto* titleWidget = new QWidget(m_historyDock);
       auto* tl = new QHBoxLayout(titleWidget);
       tl->setContentsMargins(6, 2, 2, 2);
       tl->setSpacing(2);
       auto* titleLabel = new QLabel(tr("Undo History"), titleWidget);
       tl->addWidget(titleLabel);
       tl->addStretch();
       auto* infoBtn = new QToolButton(titleWidget);
       {
           static const char* svg =
               "<svg viewBox='0 0 16 16' xmlns='http://www.w3.org/2000/svg'>"
               "<circle cx='8' cy='8' r='7' fill='none' stroke='#b0b0b0' stroke-width='1.5'/>"
               "<rect x='7.1' y='6.8' width='1.8' height='5.4' rx='0.6' fill='#b0b0b0'/>"
               "<circle cx='8' cy='4.2' r='1.1' fill='#b0b0b0'/>"
               "</svg>";
           QByteArray svgData(svg);
           QSvgRenderer renderer(svgData);
           QPixmap pm(14, 14);
           pm.fill(Qt::transparent);
           QPainter p(&pm);
           renderer.render(&p);
           infoBtn->setIcon(QIcon(pm));
       }
       infoBtn->setToolTip(tr("Show save history"));
       infoBtn->setAutoRaise(true);
       infoBtn->setFixedSize(18, 18);
       infoBtn->setStyleSheet("QToolButton { border: none; background: transparent; }"
                              "QToolButton:hover { background: rgba(255,255,255,40); border-radius: 3px; }");
       tl->addWidget(infoBtn);

       // --- Load JSON history button (floppy-disk icon) ---
       auto* loadJsonBtn = new QToolButton(titleWidget);
       {
           static const char* svg =
               "<svg viewBox='0 0 16 16' xmlns='http://www.w3.org/2000/svg'>"
               // body with top-right corner notch
               "<path d='M2 1.5 L11 1.5 L14.5 5 L14.5 14.5 L1.5 14.5 L1.5 1.5 Z'"
               " fill='none' stroke='#b0b0b0' stroke-width='1.2' stroke-linejoin='round'/>"
               // notch corner lines
               "<line x1='11' y1='1.5' x2='11' y2='5' stroke='#b0b0b0' stroke-width='1.2'/>"
               "<line x1='11' y1='5'   x2='14.5' y2='5' stroke='#b0b0b0' stroke-width='1.2'/>"
               // bottom label area
               "<rect x='3.5' y='9' width='9' height='5' rx='0.5' fill='#808080'/>"
               // top write-protect window
               "<rect x='5'   y='2' width='4' height='3.5' rx='0.4' fill='#707070'/>"
               "</svg>";
           QByteArray svgData(svg);
           QSvgRenderer renderer(svgData);
           QPixmap pm(14, 14);
           pm.fill(Qt::transparent);
           QPainter p(&pm);
           renderer.render(&p);
           loadJsonBtn->setIcon(QIcon(pm));
       }
       loadJsonBtn->setToolTip(tr("Load JSON history from input file"));
       loadJsonBtn->setAutoRaise(true);
       loadJsonBtn->setFixedSize(18, 18);
       loadJsonBtn->setStyleSheet("QToolButton { border: none; background: transparent; }"
                                  "QToolButton:hover { background: rgba(255,255,255,40); border-radius: 3px; }");
       tl->addWidget(loadJsonBtn);
       connect(loadJsonBtn, &QToolButton::clicked, this, [this]() {
           const QString src = !m_currentDisplayName.isEmpty() ? m_currentDisplayName
                                                                : m_projectFileName;
           if (src.isEmpty()) {
               QMessageBox::information(this, tr("Load JSON History"),
                                        tr("No input file loaded."));
               return;
           }
           // Warn if there are already history entries that would be overwritten
           const bool hasEntries = !m_imageView->layers().isEmpty() ||
                                   (m_imageView->undoStack() && m_imageView->undoStack()->count() > 0);
           if (hasEntries) {
               QMessageBox msgBox(this);
               msgBox.setWindowTitle(tr("Load JSON History"));
               msgBox.setText(tr("The current session already contains history entries that will be lost."));
               msgBox.setInformativeText(tr("What do you want to do?"));
               auto* overwriteBtn = msgBox.addButton(tr("Overwrite"),        QMessageBox::DestructiveRole);
               auto* saveBtn      = msgBox.addButton(tr("Save && Overwrite"), QMessageBox::AcceptRole);
               auto* cancelBtn    = msgBox.addButton(QMessageBox::Cancel);
               msgBox.setDefaultButton(cancelBtn);
               msgBox.exec();
               if (msgBox.clickedButton() == cancelBtn)              return;
               if (msgBox.clickedButton() == saveBtn && !saveHistory()) return;
               Q_UNUSED(overwriteBtn)
           }
           const QUrl url(src);
           const bool isRemote = url.scheme() == "ftp" || url.scheme() == "http" || url.scheme() == "https";
           if (isRemote) {
               QString path = url.path();
               const int dot = path.lastIndexOf('.');
               const QString jsonPath = (dot >= 0) ? path.left(dot) + ".json" : path + ".json";
               QUrl jsonUrl = url;
               jsonUrl.setPath(jsonPath);
               QNetworkAccessManager nam;
               QNetworkRequest req(jsonUrl);
               req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                                 QNetworkRequest::NoLessSafeRedirectPolicy);
               req.setSslConfiguration(QSslConfiguration::defaultConfiguration());
               QNetworkReply* reply = nam.get(req);
               QObject::connect(reply, &QNetworkReply::sslErrors, reply,
                                [reply](const QList<QSslError>&){ reply->ignoreSslErrors(); });
               QEventLoop loop;
               connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
               loop.exec();
               if (reply->error() != QNetworkReply::NoError) {
                   QMessageBox::critical(this, tr("Load JSON History"),
                                         tr("Download failed:\n%1\n\n%2")
                                         .arg(jsonUrl.toString(), reply->errorString()));
                   reply->deleteLater();
                   return;
               }
               const QByteArray data = reply->readAll();
               reply->deleteLater();
               const QString tmpPath = QDir::tempPath() + "/imageeditor_json_history.json";
               QFile f(tmpPath);
               if (!f.open(QIODevice::WriteOnly)) {
                   QMessageBox::critical(this, tr("Load JSON History"),
                                         tr("Could not write temporary file."));
                   return;
               }
               f.write(data);
               f.close();
               loadProject(tmpPath, true);
           } else {
               const QFileInfo fi(src);
               const QString jsonPath = fi.absolutePath() + "/" + fi.completeBaseName() + ".json";
               if (!QFile::exists(jsonPath)) {
                   QMessageBox::information(this, tr("Load JSON History"),
                                            tr("No JSON history file found:\n%1").arg(jsonPath));
                   return;
               }
               loadProject(jsonPath, true);
           }
       });

       // --- Clear history button (trash icon) ---
       auto* clearHistoryBtn = new QToolButton(titleWidget);
       {
           static const char* svg =
               "<svg viewBox='0 0 16 16' xmlns='http://www.w3.org/2000/svg'>"
               // lid
               "<rect x='2.5' y='2' width='11' height='1.5' rx='0.5' fill='#b0b0b0'/>"
               "<rect x='5.5' y='0.5' width='5' height='1.7' rx='0.5' fill='#b0b0b0'/>"
               // bin body
               "<path d='M3.5 4 L4.2 14 L11.8 14 L12.5 4 Z' fill='none' stroke='#b0b0b0' stroke-width='1.2' stroke-linejoin='round'/>"
               // vertical lines inside bin
               "<line x1='6.5' y1='5.5' x2='6.5' y2='12.5' stroke='#b0b0b0' stroke-width='1'/>"
               "<line x1='9.5' y1='5.5' x2='9.5' y2='12.5' stroke='#b0b0b0' stroke-width='1'/>"
               "</svg>";
           QByteArray svgData(svg);
           QSvgRenderer renderer(svgData);
           QPixmap pm(14, 14);
           pm.fill(Qt::transparent);
           QPainter p(&pm);
           renderer.render(&p);
           clearHistoryBtn->setIcon(QIcon(pm));
       }
       clearHistoryBtn->setToolTip(tr("Clear history"));
       clearHistoryBtn->setAutoRaise(true);
       clearHistoryBtn->setFixedSize(18, 18);
       clearHistoryBtn->setStyleSheet("QToolButton { border: none; background: transparent; }"
                                      "QToolButton:hover { background: rgba(255,255,255,40); border-radius: 3px; }");
       tl->addWidget(clearHistoryBtn);
       connect(clearHistoryBtn, &QToolButton::clicked, this, [this]() {
           const bool hasEntries = !m_imageView->layers().isEmpty() ||
                                   (m_imageView->undoStack() && m_imageView->undoStack()->count() > 0);
           if (!hasEntries) {
               QMessageBox::information(this, tr("Clear History"), tr("The history is already empty."));
               return;
           }
           QMessageBox msgBox(this);
           msgBox.setWindowTitle(tr("Clear History"));
           msgBox.setText(tr("All history entries will be permanently deleted."));
           msgBox.setInformativeText(tr("What do you want to do?"));
           auto* clearBtn  = msgBox.addButton(tr("Clear"),          QMessageBox::DestructiveRole);
           auto* saveBtn   = msgBox.addButton(tr("Save && Clear"),  QMessageBox::AcceptRole);
           auto* cancelBtn = msgBox.addButton(QMessageBox::Cancel);
           msgBox.setDefaultButton(cancelBtn);
           msgBox.exec();
           if (msgBox.clickedButton() == cancelBtn)             return;
           if (msgBox.clickedButton() == saveBtn && !saveHistory()) return;
           // Undo everything so commands restore whatever they changed, then wipe state
           QUndoStack* undoStack = m_imageView->undoStack();
           if (undoStack && undoStack->index() > 0) {
               undoStack->blockSignals(true);
               undoStack->setIndex(0);
               undoStack->blockSignals(false);
               for (Layer* layer : m_imageView->layers()) {
                   if (layer->m_item && !layer->m_item->scene()) {
                       delete layer->m_item;
                       layer->m_item = nullptr;
                   }
               }
           }
           if (undoStack) undoStack->clear();
           m_imageView->setSelectedLayer(0, static_cast<LayerItem*>(nullptr));
           auto* scene = m_imageView->getScene();
           if (m_layerItem) scene->removeItem(m_layerItem);
           scene->clear();
           if (m_layerItem) scene->addItem(m_layerItem);
           m_imageView->clearLayers();
           rebuildLayerList();
       });

       auto* closeBtn = new QToolButton(titleWidget);
       closeBtn->setIcon(style()->standardIcon(QStyle::SP_DockWidgetCloseButton));
       closeBtn->setAutoRaise(true);
       closeBtn->setFixedSize(18, 18);
       tl->addWidget(closeBtn);
       m_historyDock->setTitleBarWidget(titleWidget);
       connect(closeBtn, &QToolButton::clicked, m_historyDock, &QDockWidget::hide);
       connect(infoBtn,  &QToolButton::clicked, this, [this]() {
           auto* dlg = new QDialog(this);
           const QString displayFile = m_projectFileName.isEmpty()
               ? tr("unsaved project")
               : QFileInfo(m_projectFileName).fileName();
           dlg->setWindowTitle(tr("Save History — %1").arg(displayFile));
           dlg->setAttribute(Qt::WA_DeleteOnClose);
           auto* vl = new QVBoxLayout(dlg);
           auto* table = new QTableWidget(m_saveHistory.size(), 4, dlg);
           table->setHorizontalHeaderLabels({tr("Saved at"), tr("Version"), tr("Name"), tr("Comment")});
           table->horizontalHeader()->setStretchLastSection(true);
           table->verticalHeader()->setVisible(false);
           table->setEditTriggers(QAbstractItemView::NoEditTriggers);
           table->setSelectionMode(QAbstractItemView::NoSelection);
           table->setFocusPolicy(Qt::NoFocus);
           table->setAlternatingRowColors(true);
           table->setShowGrid(true);
           table->setStyleSheet(
               "QTableWidget { background: #1e1e1e; alternate-background-color: #252525;"
               "  color: #d4d4d4; gridline-color: #383838; border: none; }"
               "QTableWidget::item { border: none; padding: 2px 6px; }"
               "QHeaderView::section { background: #2d2d2d; color: #d4d4d4;"
               "  padding: 4px 6px; border: none;"
               "  border-right: 1px solid #404040; border-bottom: 1px solid #505050;"
               "  font-weight: bold; }"
           );
           for (int i = 0; i < m_saveHistory.size(); ++i) {
               const QJsonObject e = m_saveHistory[i].toObject();
               auto na = [](const QString& s) { return s.isEmpty() ? tr("not available") : s; };
               auto mkItem = [](const QString& text, const QString& tip = {}) {
                   auto* it = new QTableWidgetItem(text);
                   if (!tip.isEmpty()) it->setToolTip(tip);
                   return it;
               };
               table->setItem(i, 0, mkItem(na(e["savedAt"].toString())));
               table->setItem(i, 1, mkItem(na(e["version"].toString())));
               table->setItem(i, 2, mkItem(na(e["name"].toString())));
               const QString comment = e["comment"].toString();
               // Wrap tooltip at ~80 chars on word boundaries
               QString tip;
               if (!comment.isEmpty()) {
                   const int wrap = 80;
                   int col = 0;
                   for (const QString& word : comment.split(' ')) {
                       if (!tip.isEmpty()) {
                           if (col + 1 + word.length() > wrap) { tip += '\n'; col = 0; }
                           else                                 { tip += ' ';  col += 1; }
                       }
                       tip += word;
                       col += word.length();
                   }
               }
               table->setItem(i, 3, mkItem(na(comment), tip));
           }
           table->resizeColumnsToContents();
           table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
           vl->addWidget(table);
           auto* bb = new QDialogButtonBox(QDialogButtonBox::Close, dlg);
           vl->addWidget(bb);
           connect(bb, &QDialogButtonBox::rejected, dlg, &QDialog::close);
           dlg->resize(860, 300);
           dlg->exec();
       });
   }
   splitDockWidget(m_layerDock, m_historyDock, Qt::Vertical);
   m_historyDock->setMinimumWidth(200);
   m_overviewDock->hide();
   m_layerDock->hide();
   if (m_histogramDock) m_histogramDock->hide();
   m_historyDock->hide();
   const auto syncDocksButton = [this] {
       m_showDockWidgets->setChecked(m_overviewDock->isVisible()
                                    || m_layerDock->isVisible()
                                    || m_historyDock->isVisible()
                                    || (m_histogramDock && m_histogramDock->isVisible()));
   };
   for (auto* dock : {m_overviewDock, m_layerDock, m_historyDock, m_histogramDock}) {
       if (dock)
           connect(dock, &QDockWidget::visibilityChanged, m_showDockWidgets, syncDocksButton);
   }
   connect(m_undoView, &QUndoView::activated, this, [this](const QModelIndex &index){
     int i = index.row();
     m_imageView->undoStack()->setIndex(i);
   });
   // Switch the control toolbar whenever the undo-stack index changes
   // (single click in history list, Undo, Redo).
   connect(m_imageView->undoStack(), &QUndoStack::indexChanged, this, [this](int idx){
     if ( idx <= 0 ) return;
     const QUndoCommand* cmd = m_imageView->undoStack()->command(idx - 1);
     if ( dynamic_cast<const PaintStrokeCommand*>(cmd) ) {
         m_paintControlAction->setChecked(true);
     }
   });
   // "Window" menu — one toggle entry per dock, added after all docks exist
   {
       QMenu* winMenu = menuBar()->addMenu(tr("Windows"));
       winMenu->addAction(m_layerDock->toggleViewAction());
       winMenu->addAction(m_historyDock->toggleViewAction());
       winMenu->addAction(m_overviewDock->toggleViewAction());
       if ( m_histogramDock )
           winMenu->addAction(m_histogramDock->toggleViewAction());
       auto* messagesAction = m_messageConsoleDock->toggleViewAction();
       messagesAction->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_M));
       winMenu->addAction(messagesAction);
   }

   connect(m_undoView, &QUndoView::customContextMenuRequested, this, [this](const QPoint &pos) {
    QModelIndex index = m_undoView->indexAt(pos);
    if ( !index.isValid() ) return;
    QMenu menu(this);
    QAction *jumpAction = menu.addAction(tr("Jump back to this point"));
    QAction *renameAction = menu.addAction(tr("Rename command"));
    QAction *deleteAction = menu.addAction(tr("Delete command"));
    QAction *selectedAction = menu.exec(m_undoView->mapToGlobal(pos));
    if ( selectedAction == jumpAction ) {
        m_imageView->undoStack()->setIndex(index.row()); 
    } else if ( selectedAction == renameAction ) {
        QUndoCommand *cmd = const_cast<QUndoCommand*>(m_imageView->undoStack()->command(index.row() - 1));
        bool ok;
        QString newText = QInputDialog::getText(this, tr("Rename command"),
                                                 tr("New name:"), QLineEdit::Normal,
                                                 cmd->text(), &ok);
        if ( ok && !newText.isEmpty() ) {
            cmd->setText(newText);
            m_undoView->viewport()->update();
        }
    } else if ( selectedAction == deleteAction ) {
        QUndoCommand *cmd = const_cast<QUndoCommand*>(m_imageView->undoStack()->command(index.row() - 1));
        QString labelText = QString(
            "Do you really want to delete this history command?<br><br>"
            "Press <b>Revert</b> to remove this layer and its history entries. "
            "The polygon outline and operations on other layers will be kept.<br><br>"
            "Press <b>Delete</b> to remove the command but keep a history entry, so it can be "
            "restored later via undo."
        );
        int result = QWidgetUtils::showIconDialog(this,QString("Delete %1").arg(cmd->text()),labelText);
        if ( result == 1 ) {
           const auto* ac = dynamic_cast<const AbstractCommand*>(cmd);
           const int layerId = (ac && ac->layer()) ? ac->layer()->id() : -1;
           if ( layerId > 0 ) {
               m_imageView->removeOperationsByIdUndoStack(layerId);
               rebuildLayerList();
               m_imageView->applyDisplayAdjustments();
               scheduleOverviewRefresh();
           }
        } else if ( result == 2 ) {
           QUndoStack *undoStack = m_imageView->undoStack();
           if ( undoStack ) {
             QString name = cmd->text();
             int layerId = QWidgetUtils::getLayerIndexFromString(name);
             undoStack->push(new DeleteUndoEntryCommand(undoStack,name,layerId));
           }
        }
    }
   });
 }  
}

void MainWindow::toggleDocks(bool show)
{
  if (!show) {
      m_docksToRestore.clear();
      for (auto* dock : {m_overviewDock, m_layerDock, m_historyDock, m_histogramDock}) {
          if (dock && dock->isVisible())
              m_docksToRestore.append(dock);
      }
      for (auto* dock : std::as_const(m_docksToRestore))
          dock->hide();
  } else if (!m_docksToRestore.isEmpty()) {
      for (auto* dock : std::as_const(m_docksToRestore))
          dock->show();
      m_docksToRestore.clear();
  } else {
      m_overviewDock->show();
      m_historyDock->show();
      m_layerDock->show();
      if (m_histogramDock && EditorStyle::instance().showHistogram()) m_histogramDock->show();
  }
}

// --------------------------------- Layer tools ---------------------------------
void MainWindow::selectLayerItem( const QString &itemName )
{
  qCDebug(logEditor) << "MainWindow::selectLayerItem(): name =" << itemName;
  {
    if ( !itemName.isEmpty() ) {
      // select active layer
      m_selectedLayerItemName = itemName;
      // update layer list
      QList<QListWidgetItem*> items = m_layerList->findItems(itemName, Qt::MatchExactly);
      if ( !items.isEmpty() ) {
        QListWidgetItem* item = items.first();
        {
         const QSignalBlocker blocker(m_layerList);
         m_layerList->setCurrentItem(item);
         item->setSelected(true);
        }
      }
      // update active layer — match by layer ID stored in combo data, not by name suffix
      int targetId = m_selectLayerItem->itemData(m_selectLayerItem->currentIndex()).toInt();
      for ( Layer* l : m_imageView->layers() ) {
         if ( l->m_item ) {
          LayerItem *layerItem = dynamic_cast<LayerItem*>(l->m_item);
          if ( layerItem != nullptr ) {
            if ( l->id() == targetId ) {
              layerItem->setIsSelected(6,true);
              layerItem->setZValue(3);
            } else {
              layerItem->setIsSelected(7,false);
              layerItem->setZValue(2);
            }
          }
         }
      }
      // misc
      QString numberString = itemName; 
      numberString.remove(QRegularExpression("\\D"));
      m_imageView->setOnlyCageVisible(numberString.toInt());
      showMessage(QString("Select %1").arg(itemName));
    }
  }
}

void MainWindow::toggleLayerVisibility(  QListWidgetItem* item )
{
  qCDebug(logEditor) << "MainWindow::toggleLayerVisibility(): Processing...";
  {
    if ( !item ) return;
    if ( m_updatingLayerList ) return; // ⚡ verhindert Rekursion
    Layer* layer = static_cast<Layer*>(item->data(Qt::UserRole).value<void*>());
    if ( !layer || !layer->m_item ) return;
    // Sichtbarkeit umschalten
    layer->m_visible = !layer->m_visible;
    layer->m_item->setVisible(layer->m_visible);
    // Flag setzen, damit wir Änderungen nicht rekursiv triggern
    m_updatingLayerList = true;
    // Update Auge-Icon
    item->setIcon(QIcon(layer->m_visible
        ? ":/icons/eye_open.png"
        : ":/icons/eye_closed.png"));
    // Update CheckState
    item->setCheckState(layer->m_visible ? Qt::Checked : Qt::Unchecked);
    m_updatingLayerList = false;
    // Update message
    showMessage(QString("%1 layer %2").arg(layer->m_visible?"Show":"Hide").arg(layer->id()));
  }   
}

void MainWindow::updateLayerList() {
   rebuildLayerList();
}

void MainWindow::rebuildLayerList()
{
  qCDebug(logEditor) << "MainWindow::rebuildLayerList(): Rebuild layer list...";
  {
    // updating layer list in docks widget
    m_updatingLayerList = true;
    m_layerList->clear();
    const auto& layers = m_imageView->layers();
    for ( int i = layers.size()-1; i >= 0; --i ) {
        Layer* layer = layers[i];
        if ( !layer || !layer->m_item || !layer->m_active ) continue;
        QListWidgetItem* item = new QListWidgetItem(QString("Layer %1").arg(layer->id())); // layer->name());
        item->setCheckState(layer->m_visible ? Qt::Checked : Qt::Unchecked);
        item->setData(Qt::UserRole, QVariant::fromValue<void*>(layer));
        //item->setIcon(layer->m_visible?m_iconOpen:m_iconClosed);
        //item->setIcon(QIcon(layer->m_visible
        //    ? ":/icons/eye_open.png"
        //    : ":/icons/eye_closed.png"));
        m_layerList->addItem(item);
    }
    m_updatingLayerList = false;
    // updating layer list in m_selectLayerItem WITHOUT sending a signal 
    {
     const QSignalBlocker blocker(m_selectLayerItem);
     int nItems = 0;
     int currentId = m_selectLayerItem->currentData().toInt();
     m_selectLayerItem->clear();
     for ( int i = layers.size()-1; i >= 0; --i ) {
      Layer* layer = layers[i];
      if ( !layer || !layer->m_item || !layer->m_active ) continue;
      m_selectLayerItem->addItem(QString("Layer %1").arg(layer->id()), layer->id());
      nItems += 1;
     }
     // hide all sub toolbars
     hideAllLayerToolbars();
     // next
     if ( nItems == 0 ) {
       m_selectLayerItem->addItems({"None yet defined"});
     } else {
       int index = m_selectLayerItem->findData(currentId);
       if ( index != -1 ) {
        m_selectLayerItem->setCurrentIndex(index);
       }
     }
    }
    updateImageDependentActions();
  }
}

// HINT: Is called frequently
void MainWindow::setSelectedLayer( int caller, const QString &name, bool forcedEnabled )
{
  qCDebug(logEditor) << "MainWindow::setSelectedLayer(): caller =" << caller << ", name =" << name;
  {
    int index = -1;
    if ( !name.isEmpty() ) {
      // set layer index
      index = m_selectLayerItem->findText(name);
      if ( index != m_selectLayerItem->currentIndex() ) {
        m_selectLayerItem->setCurrentIndex(index);
      }
    }
    qCDebug(logEditor) << "MainWindow::setSelectedLayer(): index =" << index;
    bool isEnabled = index == -1 ? false : true;
    isEnabled = forcedEnabled ? true : isEnabled;
    // Inpainting layers are composited overlays — block all geometric transforms.
    if ( isEnabled ) {
        const int layerId = m_selectLayerItem->itemData(index).toInt();
        for ( Layer* l : m_imageView->layers() ) {
            if ( l->id() == layerId && l->creator() == "Inpainting" ) {
                isEnabled = false;
                break;
            }
        }
    }
    m_translateLayerToolbar->setEnabled(isEnabled);
    m_canvasWarpLayerToolbar->setEnabled(isEnabled);
    m_rotateLayerToolbar->setEnabled(isEnabled);
    m_scaleLayerToolbar->setEnabled(isEnabled);
    m_mirrorLayerToolbar->setEnabled(isEnabled);
    m_perspectiveLayerToolbar->setEnabled(isEnabled);
    m_transformLayerItem->setEnabled(isEnabled);
    // Sync history highlight so Tab-key layer switches colour the undo view
    // the same way a layers-panel click does.
    bool ok = false;
    const int layerNum = name.section(' ', 1, 1).toInt(&ok);
    if ( ok && layerNum > 0 ) {
      const int undoCount = m_imageView ? m_imageView->undoStack()->count() : 0;
      if ( layerNum != m_lastHighlightedLayer || undoCount != m_lastHighlightUndoCount ) {
        m_lastHighlightedLayer  = layerNum;
        m_lastHighlightUndoCount = undoCount;
        updateHistoryHighlight(layerNum);
      }
    } else {
      if ( m_lastHighlightedLayer != -1 ) {
        m_lastHighlightedLayer   = -1;
        m_lastHighlightUndoCount = -1;
        m_undoViewDelegate->setHighlightedRows({});
        m_undoView->viewport()->update();
      }
    }
  }
}

void MainWindow::layerItemClicked( QListWidgetItem* item )
{
  qCDebug(logEditor) << "MainWindow::layerItemClicked(): Processing...";
  {
    if ( !item ) return;
    toggleLayerVisibility(item);  // Auge/CheckState
    // Layer markieren in der Scene
    Layer* layer = static_cast<Layer*>(item->data(Qt::UserRole).value<void*>());
    if ( !layer || !layer->m_item ) return;
    // Alle Items deselektieren
    for ( Layer* l : m_imageView->layers() ) {
        if ( l->m_item )
            l->m_item->setSelected(false);
    }
    layer->m_item->setSelected(true);
  }
}

// activated if layer item n is selected
void MainWindow::onLayerItemClicked( QListWidgetItem* item )
{
  if ( !item ) return;

  // If layer editor is active, switch it to the newly selected layer
  if (m_centralStack && m_centralStack->currentIndex() == 1) {
      void* ptr = item->data(Qt::UserRole).value<void*>();
      if (Layer* layer = static_cast<Layer*>(ptr))
          editLayer(layer);
      return;
  }

  bool ok = false;
  int layerNumber = item->text().section(' ', 1, 1).toInt(&ok);
  layerNumber = ok ? layerNumber : -1;
  qCDebug(logEditor) << "MainWindow::onLayerItemClicked(): name =" << item->text() << ", number =" << layerNumber;
  {
    int selectedLayerId = -1;
    void* ptr = item->data(Qt::UserRole).value<void*>();
    Layer* layer = static_cast<Layer*>(ptr);
    if ( layer ) {
     for ( Layer* l : m_imageView->layers() ) {
       if ( l->m_item ) {
         LayerItem *layerItem = m_imageView->getLayerItem(l->name());
         if ( layerItem != nullptr ) {
           if ( l == layer ) {
             l->m_item->setSelected(!l->m_item->isSelected());  // toggle
             if( l->m_item->isSelected() ) {
               setSelectedLayer(1,item->text());
               l->m_item->setZValue(3);
             } else {
               setSelectedLayer(2,"");
               l->m_item->setZValue(2);
             }
             m_selectedLayerItemName = l->name();
             item->setSelected(l->m_item->isSelected());
             selectedLayerId = l->m_item->isSelected() ? layerNumber : -1;
             showMessage(QString("%1 layer %2").arg(layer->m_visible?"Select":"De-select").arg(layer->id()));
           } else {
             l->m_item->setSelected(false);
             l->m_item->setZValue(2);
           }
         }
       }
     }
    }
    if ( selectedLayerId > 0 )
      updateHistoryHighlight(selectedLayerId);
    else {
      m_undoViewDelegate->setHighlightedRows({});
      m_undoView->viewport()->update();
    }
  }
}

void MainWindow::updateHistoryHighlight( int layerNumber )
{
  QSet<int> selectedItemIdents;
  int polygonIndex = -1;
  const QAbstractItemModel* model = m_undoView->model();
  for ( int row = 0; row < model->rowCount(); ++row ) {
    const QString text = model->data(model->index(row, 0), Qt::DisplayRole).toString();
    if ( QRegularExpression(QString("Layer %1(?!\\d)").arg(layerNumber)).match(text).hasMatch() ) {
      QRegularExpressionMatch match = QRegularExpression("Polygon (\\d+)").match(text);
      if ( match.hasMatch() )
        polygonIndex = match.captured(1).toInt();
      selectedItemIdents.insert(row);
    }
  }
  if ( polygonIndex > 0 ) {
    for ( int row = 0; row < model->rowCount(); ++row ) {
      const QString text = model->data(model->index(row, 0), Qt::DisplayRole).toString();
      if ( QRegularExpression(QString("Polygon %1(?!\\d)").arg(polygonIndex)).match(text).hasMatch() )
        selectedItemIdents.insert(row);
    }
  }
  m_undoViewDelegate->setHighlightedRows(selectedItemIdents);
  m_undoView->viewport()->update();
}

void MainWindow::showLayerContextMenu( const QPoint& pos )
{
  qCDebug(logEditor) << "MainWindow::showLayerContextMenu(): pos =" << pos;
  {
    QListWidgetItem* item = m_layerList->itemAt(pos);
    if ( !item ) return;
    QMenu menu(this);
    #ifdef _HAS_LAYER_MASKING
     menu.addAction("Mask Layer", this, [this, item]() {
      Layer* layer = static_cast<Layer*>(item->data(Qt::UserRole).value<void*>());
      if ( !layer ) return;
      qCDebug(logEditor) << "MainWindow::showLayerContextMenu(): Masking layer " << layer->name();
     });
    #endif
    menu.addAction("Save Layer as...",  [this, item]() {
        Layer* layer = static_cast<Layer*>(item->data(Qt::UserRole).value<void*>());
        if ( !layer ) return;
        QString fileName = QFileDialog::getSaveFileName(this,
                        tr("Save Layer Image As"),QString(),tr("PNG Image Files (*.png);All Files (*)"),
                        nullptr, QFileDialog::DontUseNativeDialog);
        if ( !fileName.isEmpty() ) {
          layer->image().save(fileName, "PNG", 80);
          qCDebug(logEditor) << "Saved layer " << layer->name() << " image as " << fileName;
          qCDebug(logEditor) << "  geometry: " << layer->m_item->boundingRect();
        }
    });
    menu.addAction("Edit Layer", [this, item]() {
        Layer* layer = static_cast<Layer*>(item->data(Qt::UserRole).value<void*>());
        if ( !layer ) return;
        editLayer(layer);
    });
    menu.addAction("Delete Layer", this, &MainWindow::deleteLayer);
    menu.addAction("Merge Layer", this, &MainWindow::mergeLayer);
    menu.addAction("Duplicate Layer", this, &MainWindow::duplicateLayer);
    menu.addAction("Rename Layer", this, &MainWindow::renameLayer);
    menu.addAction("Link to Image", [this, item]() {
        Layer* layer = static_cast<Layer*>(item->data(Qt::UserRole).value<void*>());
        if ( !layer ) return;
        // Layer verknüpfen
        layer->m_linkedToImage = !layer->m_linkedToImage;
        // Icon oder Checkmark optional anpassen
        if ( layer->m_linkedToImage )
            item->setText(layer->name() + " (linked)");
        else
            item->setText(layer->name());
    });
    menu.addAction("Center Layer", [this, item]() {
        Layer* layer = static_cast<Layer*>(item->data(Qt::UserRole).value<void*>());
        if ( !layer ) return;
        m_imageView->centerOnLayer(layer);
    });
    menu.addAction("Layer Info", [this, item]() {
        Layer* layer = static_cast<Layer*>(item->data(Qt::UserRole).value<void*>());
        if ( !layer || !layer->m_item ) return;
        const QRectF  bbox   = layer->m_item->boundingRect();
        const QPointF pos    = layer->m_item->pos();
        const int polyPts    = layer->m_polygon.isEmpty() ? 0 : layer->m_polygon.size();
        QSize pixmapSize;
        if ( auto* pix = dynamic_cast<QGraphicsPixmapItem*>(layer->m_item) )
            pixmapSize = pix->pixmap().size();

        auto* dlg = new QDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->setWindowTitle(tr("LayerInfo - %1").arg(layer->name()));
        dlg->setMinimumWidth(340);

        auto* form = new QFormLayout;
        form->setLabelAlignment(Qt::AlignRight);
        auto addRow = [&](const QString& label, const QString& value) {
            auto* val = new QLabel(value, dlg);
            val->setTextInteractionFlags(Qt::TextSelectableByMouse);
            form->addRow(label + ":", val);
        };
        addRow(tr("Name"),            layer->name());
        addRow(tr("ID"),              QString::number(layer->m_id));
        if ( !layer->m_creator.isEmpty() )
            addRow(tr("Creator"),     layer->m_creator);
        addRow(tr("Opacity"),         QString::number(layer->m_opacity, 'f', 2));
        addRow(tr("Visible"),         layer->m_visible ? tr("yes") : tr("no"));
        addRow(tr("Active"),          layer->m_active ? tr("yes") : tr("no"));
        addRow(tr("Binary mask"),     layer->m_binaryMask ? tr("yes") : tr("no"));
        addRow(tr("Deleted"),         layer->m_deleted ? tr("yes") : tr("no"));
        addRow(tr("Linked to image"), layer->m_linkedToImage ? tr("yes") : tr("no"));
        addRow(tr("Position"),        QString("%1, %2").arg(pos.x(), 0, 'f', 1).arg(pos.y(), 0, 'f', 1));
        addRow(tr("Bounding box"),    QString("%1, %2  –  %3 × %4")
                                          .arg(bbox.x(), 0, 'f', 1).arg(bbox.y(), 0, 'f', 1)
                                          .arg(bbox.width(), 0, 'f', 1).arg(bbox.height(), 0, 'f', 1));
        if ( !layer->m_bounds.isNull() )
            addRow(tr("Stored bounds"), QString("%1, %2  –  %3 × %4")
                                            .arg(layer->m_bounds.x()).arg(layer->m_bounds.y())
                                            .arg(layer->m_bounds.width()).arg(layer->m_bounds.height()));
        if ( !layer->m_image.isNull() )
            addRow(tr("Image size"),  QString("%1 × %2")
                                          .arg(layer->m_image.width()).arg(layer->m_image.height()));
        if ( polyPts > 0 )
            addRow(tr("Polygon points"), QString::number(polyPts));
        if ( !pixmapSize.isEmpty() )
            addRow(tr("Pixmap size"), QString("%1 × %2").arg(pixmapSize.width()).arg(pixmapSize.height()));

        auto* bbox2 = new QDialogButtonBox(QDialogButtonBox::Close, dlg);
        connect(bbox2, &QDialogButtonBox::rejected, dlg, &QDialog::accept);

        // Right side: form + buttons — built first so we can measure its height
        auto* rightWidget = new QWidget(dlg);
        auto* vlay = new QVBoxLayout(rightWidget);
        vlay->setContentsMargins(0, 0, 0, 0);
        vlay->addLayout(form);
        vlay->addWidget(bbox2);

        // Left side: thumbnail scaled to the natural height of the right side
        auto* hlay = new QHBoxLayout(dlg);
        // Prefer the LayerItem's actual image (composited sub-image for lasso/binary layers)
        QImage srcImage;
        if ( auto* li = dynamic_cast<LayerItem*>(layer->m_item) )
            srcImage = li->image();
        if ( srcImage.isNull() )
            srcImage = layer->m_image;
        if ( !srcImage.isNull() ) {
            // Grayscale mask (Format_Grayscale8, no alpha): composite with the base image
            // region so the thumbnail shows the actual image content, not just the mask shape.
            if ( !srcImage.hasAlphaChannel() && m_layerItem && !layer->m_bounds.isNull() ) {
                const QImage base = m_layerItem->image().copy(layer->m_bounds);
                if ( !base.isNull() ) {
                    QImage comp = base.convertToFormat(QImage::Format_ARGB32);
                    const QImage grayMask = srcImage.convertToFormat(QImage::Format_Grayscale8);
                    for ( int y = 0; y < comp.height() && y < grayMask.height(); ++y ) {
                        QRgb*        row  = reinterpret_cast<QRgb*>(comp.scanLine(y));
                        const uchar* mask = grayMask.constScanLine(y);
                        for ( int x = 0; x < comp.width() && x < grayMask.width(); ++x )
                            row[x] = qRgba(qRed(row[x]), qGreen(row[x]), qBlue(row[x]), mask[x]);
                    }
                    srcImage = comp;
                }
            }
            const int thumbH = rightWidget->sizeHint().height();
            const QPixmap scaled = QPixmap::fromImage(srcImage)
                .scaledToHeight(thumbH > 0 ? thumbH : 200, Qt::SmoothTransformation);
            // Composite onto checkerboard so transparent areas are recognisable
            QPixmap thumb(scaled.size());
            {
                QPainter p(&thumb);
                const int cs = 8;
                for ( int y = 0; y < thumb.height(); y += cs )
                    for ( int x = 0; x < thumb.width(); x += cs )
                        p.fillRect(x, y, cs, cs,
                            ((x/cs + y/cs) % 2) == 0 ? QColor(180,180,180) : QColor(220,220,220));
                p.drawPixmap(0, 0, scaled);
            }
            auto* thumbLabel = new QLabel(dlg);
            thumbLabel->setPixmap(thumb);
            thumbLabel->setFixedSize(thumb.size());
            thumbLabel->setAlignment(Qt::AlignTop | Qt::AlignHCenter);
            hlay->addWidget(thumbLabel, 0, Qt::AlignTop);
        }
        hlay->addWidget(rightWidget);

        dlg->show();
    });
    menu.exec(m_layerList->viewport()->mapToGlobal(pos));
  }
}

void MainWindow::deleteLayer()
{
  qCDebug(logEditor) << "MainWindow::deleteLayer(): Processing...";
  {
    QListWidgetItem* item = m_layerList->currentItem();
    if ( !item ) return;
    Layer* layer = static_cast<Layer*>(item->data(Qt::UserRole).value<void*>());
    if ( !layer ) return;
    QString labelText = QString(
        "Do you really want to delete layer %1?<br><br>"
        "Press <b>Revert</b> to undo the operation that created this layer and restore the image "
        "to its original state. All related history entries will be permanently removed.<br><br>"
        "Press <b>Delete</b> to remove the layer but keep a history entry, so it can be restored "
        "later via undo.<br><br>"
        "Press <b>Destroy</b> to permanently remove the layer without any history entry. "
        "This cannot be undone."
    ).arg(layer->id());
    const int  layerId   = layer->id();
    const QString layerName = layer->name();
    int result = QWidgetUtils::showIconDialog(this,QString("Delete %1").arg(layerName),labelText);
    if ( result == 1 ) { // Revert — undo all ops that created/modified this layer
      m_imageView->removeOperationsByIdUndoStack(layerId);
      // Rebuild list and re-apply LUT once the stack replay is complete so the
      // colormap is correct for all remaining layers.
      rebuildLayerList();
      m_imageView->applyDisplayAdjustments();
      scheduleOverviewRefresh();
      showMessage(QString("Layer %1 reverted and removed.").arg(layerId));
    } else if ( result == 2 ) { // Delete layer (keep history entry)
      m_imageView->deleteLayer(layer);
      rebuildLayerList();
      m_imageView->rebuildUndoStack();
      showMessage(QString("Layer %1 deleted.").arg(layerId));
    } else if ( result == 3 ) { // Destroy layer (no history)
      if ( layer->m_item != nullptr ) {
        layer->m_deleted = true;
        LayerItem* m_item = dynamic_cast<LayerItem*>(layer->m_item);
        if ( m_item != nullptr ) {
          m_item->setVisible(false);
          m_item->setInActive(true);
        }
        rebuildLayerList();
        showMessage(QString("Layer %1 destroyed.").arg(layerId));
      }
    }
  }
}

void MainWindow::duplicateLayer()
{
  qCDebug(logEditor) << "MainWindow::duplicateLayer(): Processing...";
  {
    QListWidgetItem* item = m_layerList->currentItem();
    if ( !item ) return;
    Layer* srcLayer = static_cast<Layer*>(item->data(Qt::UserRole).value<void*>());
    if ( !srcLayer || !srcLayer->m_item ) return;

    LayerItem* srcItem = dynamic_cast<LayerItem*>(srcLayer->m_item);
    if ( !srcItem ) return;
    if (srcItem->image().isNull() || srcItem->pixmap().isNull()) {
      showMessage(tr("Cannot duplicate layer \"%1\" because it has no image data.").arg(srcLayer->name()), 1);
      return;
    }

    int nidx = 0;
    for ( const Layer* l : m_imageView->layers() )
      nidx = qMax(nidx, l->id());
    nidx += 1;

    Layer* newLayer       = new Layer(nidx);
    newLayer->m_name      = QString("Layer %1").arg(nidx);
    newLayer->m_visible   = true;
    newLayer->m_image     = srcItem->image();
    newLayer->m_srcLayerId = srcLayer->id();
    newLayer->m_creator    = QString("Duplicate of layer %1").arg(srcLayer->id());
    LayerItem* newItem    = new LayerItem(newLayer->m_name, srcItem->pixmap());
    newItem->setParent(this);
    newItem->setIndex(nidx);
    newItem->setLayer(newLayer);
    newItem->setUndoStack(m_imageView->undoStack());
    newItem->setPos(srcItem->pos() + QPointF(12, 12));
    newItem->setZValue(srcItem->zValue() + 1);
    newItem->setVisible(false);
    m_imageView->getScene()->addItem(newItem);
    newLayer->m_item = newItem;
    m_imageView->layers().append(newLayer);

    DuplicateLayerCommand* cmd = new DuplicateLayerCommand(newItem, nidx);
    m_imageView->undoStack()->push(cmd);

    rebuildLayerList();
  }
}

void MainWindow::mergeLayer()
{
  qDebug() << "MainWindow::mergeLayer() NOT YET CODED";
}

void MainWindow::renameLayer()
{
    QListWidgetItem* item = m_layerList->currentItem();
    if ( !item ) return;
    Layer* layer = static_cast<Layer*>(item->data(Qt::UserRole).value<void*>());
    if ( !layer ) return;
    QInputDialog dlg(this);
    dlg.setWindowTitle(tr("Rename Layer"));
    dlg.setLabelText(tr("New name:"));
    dlg.setTextValue(layer->name());
    dlg.setMinimumWidth(480);
    if ( dlg.exec() == QDialog::Accepted && !dlg.textValue().isEmpty() ) {
        layer->m_name = dlg.textValue();
        item->setText(dlg.textValue());
    }
}

// --------------------------------- Actions ---------------------------------
void MainWindow::createActions()
{
  qCDebug(logEditor) << "MainWindow::createActions(): Processing...";
  {
    m_configAction = new QAction(tr("Config"), this);
    m_configAction->setToolTip(
        "<b>Config</b><br>"
        "Open the application settings: adjust display options, binary masking behaviour, "
        "default brush parameters and other editor preferences.");
    connect(m_configAction, &QAction::triggered, this, &MainWindow::showConfig);

    m_sortHistoryAction = new QAction(tr("Sort and merge history"), this);
    m_sortHistoryAction->setToolTip(
        "<b>Sort and merge history</b><br>"
        "Rebuild and compact the undo history by sorting operations into a consistent order "
        "and merging redundant entries. Useful after complex editing sessions to clean up "
        "the history list.");
    connect(m_sortHistoryAction, &QAction::triggered, m_imageView, &ImageView::rebuildUndoStack);

    m_saveHistoryAction = new QAction(tr("Save history as..."), this);
    m_saveHistoryAction->setToolTip(
        "<b>Save history as...</b><br>"
        "Export the current undo history to a JSON file. The saved history can be reloaded "
        "later to continue editing from exactly the same state, including all layer operations "
        "and polygon annotations.");
    connect(m_saveHistoryAction, &QAction::triggered, this, &MainWindow::saveHistory);

    m_openHistoryAction = new QAction(tr("Open history file"), this);
    m_openHistoryAction->setToolTip(
        "<b>Open history file</b><br>"
        "Load a previously saved JSON history file and restore all recorded operations "
        "into the undo stack, reconstructing layers, selections and annotations.");
    connect(m_openHistoryAction, &QAction::triggered, this, &MainWindow::openHistory);

    m_openAction = new QAction(tr("Open"), this);
    m_openAction->setToolTip(
        "<b>Open</b><br>"
        "Open an image file from disk, a URL or a filelist. Supported formats include "
        "PNG, JPEG, TIFF and HDF5. The loaded image becomes the new base image for editing.");
    connect(m_openAction, &QAction::triggered, this, &MainWindow::openImage);

    m_saveAsAction = new QAction(tr("Save image as..."), this);
    m_saveAsAction->setToolTip(
        "<b>Save image as...</b><br>"
        "Export the current image (with all visible layers composited) to a file. "
        "Choose the file name, location and format (PNG, JPEG, TIFF) in the save dialog.");
    connect(m_saveAsAction, &QAction::triggered, this, &MainWindow::saveAsImage);
    
    m_pipetteAction = new QAction("Pipette", this);
    m_pipetteAction->setCheckable(true);
    m_pipetteAction->setToolTip(
        "<b>Pipette</b><br>"
        "Pick a colour from the image by clicking on any pixel. "
        "The sampled colour becomes the active foreground colour for painting.");
    connect(m_pipetteAction, &QAction::toggled, m_imageView, &ImageView::enablePipette);
    connect(m_pipetteAction, &QAction::toggled, this, &MainWindow::updateButtonState);
    
    m_zoom1to1Action = new QAction("1:1", this);
    m_zoom1to1Action->setToolTip(
        "<b>1:1</b><br>"
        "Reset the zoom to 100% so that one image pixel maps to exactly one screen pixel. "
        "Useful for inspecting fine detail without any interpolation.");
    connect(m_zoom1to1Action, &QAction::triggered, this, &MainWindow::zoom1to1);

    m_fitAction = new QAction("Fit", this);
    m_fitAction->setToolTip(
        "<b>Fit</b><br>"
        "Scale the view so the entire image fits within the current window. "
        "Use this to get an overview after zooming into a detail.");
    connect(m_fitAction, &QAction::triggered, this, &MainWindow::fitToWindow);

    m_crosshairAction = new QAction("Crosshair", this);
    m_crosshairAction->setCheckable(true);
    m_crosshairAction->setChecked(EditorStyle::instance().crosshair());
    m_crosshairAction->setToolTip(
        "<b>Crosshair</b><br>"
        "Toggle a crosshair cursor that follows the mouse pointer. "
        "Helps with precise alignment and locating coordinates on the image.");
    connect(m_crosshairAction, &QAction::toggled, m_imageView, &ImageView::setCrosshairVisible);

    m_quitAction = new QAction("Quit application", this);
    m_quitAction->setToolTip(
        "<b>Quit application</b><br>"
        "Close the editor. You will be prompted to save any unsaved changes before exiting.");
    connect(m_quitAction, &QAction::triggered, this, [this]() {
      QApplication::quit();
    });
    
    m_undoAction = m_imageView->undoStack()->createUndoAction(this, "Undo");
    m_undoAction->setToolTip(
        "<b>Undo</b><br>"
        "Step back through the undo history and reverse the last operation. "
        "The label shows which operation will be undone.");
    m_redoAction = m_imageView->undoStack()->createRedoAction(this, "Redo");
    m_redoAction->setToolTip(
        "<b>Redo</b><br>"
        "Reapply the last undone operation. "
        "The label shows which operation will be reapplied.");
    
    m_rubberAction = new QAction("Brush", this);
    m_rubberAction->setCheckable(true);
    m_rubberAction->setToolTip(
        "<b>Brush</b><br>"
        "Activate the paint brush to draw on the image. "
        "Adjust brush size, hardness and opacity in the toolbar. "
        "Use together with the Pipette to sample and apply colours.");
    connect(m_rubberAction, &QAction::toggled, m_imageView, &ImageView::setPaintToolEnabled);
    connect(m_rubberAction, &QAction::toggled, this, &MainWindow::updateButtonState);
    
    m_showDockWidgets = new QAction("Docks", this);
    m_showDockWidgets->setCheckable(true);
    m_showDockWidgets->setToolTip(
        "<b>Docks</b><br>"
        "Show or hide all floating dock panels (history, layer list, colour picker, etc.). "
        "Toggle this to quickly unclutter the workspace without closing individual panels.");
    connect(m_showDockWidgets, &QAction::triggered, this, &MainWindow::toggleDocks);
    
    m_lassoAction = new QAction("Create new lasso", this);
    m_lassoAction->setCheckable(true);
    m_lassoAction->setToolTip(
        "<b>Create new lasso</b><br>"
        "Start drawing a freehand selection. Click and drag to outline the region you want "
        "to cut out. Release to close the shape and place the selection on a new layer.");
    connect(m_lassoAction, &QAction::toggled, m_imageView, &ImageView::setLassoEnabled);
    connect(m_lassoAction, &QAction::toggled, this, &MainWindow::updateButtonState);

    m_polygonAction = new QAction(tr("Create new polygon"), this);
    m_polygonAction->setToolTip(
        "<b>Create new polygon / Create new layer from polygon</b><br>"
        "When idle: start placing vertices to build a new polygon. Click to add each point; "
        "press Escape to close and finish the shape.<br>"
        "After drawing: cut the region enclosed by the polygon out of the base image and "
        "place it on a new layer.");
    connect(m_polygonAction, &QAction::triggered, this, &MainWindow::onPolygonActionTriggered);
    
    // mask image actions
    m_createMaskImageAction = new QAction("Create new class", this);
    m_createMaskImageAction->setToolTip(
        "<b>Create new class</b><br>"
        "Add a new semantic class to the mask. Each class gets its own colour channel "
        "and can be painted independently.");
    connect(m_createMaskImageAction, &QAction::triggered, this, &MainWindow::createMaskImage);

    m_openMaskImageAction = new QAction("Open class mask", this);
    m_openMaskImageAction->setToolTip(
        "<b>Open class mask</b><br>"
        "Load an existing class mask image from disk and overlay it on the current image.");
    connect(m_openMaskImageAction, &QAction::triggered, this, &MainWindow::openImage);

    m_saveMaskImageAction = new QAction("Save class mask as...", this);
    m_saveMaskImageAction->setToolTip(
        "<b>Save class mask as...</b><br>"
        "Export the current class mask to a file. The mask is saved as a colour-coded "
        "image where each colour represents one semantic class.");
    connect(m_saveMaskImageAction, &QAction::triggered, this, &MainWindow::saveAsImage);

    m_paintMaskImageAction = new QAction("Paint", this);
    m_paintMaskImageAction->setCheckable(true);
    m_paintMaskImageAction->setToolTip(
        "<b>Paint</b><br>"
        "Paint the active class label onto the mask. Use the brush size slider "
        "to control the area covered by each stroke.");

    m_eraseMaskImageAction = new QAction("Erase", this);
    m_eraseMaskImageAction->setCheckable(true);
    m_eraseMaskImageAction->setToolTip(
        "<b>Erase</b><br>"
        "Remove the class label from pixels by painting over them. "
        "Erased pixels become unlabelled.");
    connect(m_paintMaskImageAction, &QAction::toggled, this, [=](bool on){
        if ( on ) m_eraseMaskImageAction->setChecked(false);
        m_imageView->setMaskTool(on?ImageView::MaskPaint:ImageView::None);
    });
    connect(m_eraseMaskImageAction, &QAction::toggled, this, [=](bool on){
        if ( on ) m_paintMaskImageAction->setChecked(false);
        m_imageView->setMaskTool(on?ImageView::MaskErase:ImageView::None);
    });
    connect(m_imageView, &ImageView::maskToolDisplayChanged, this, [=](bool showAsErase){
        m_paintMaskImageAction->blockSignals(true);
        m_eraseMaskImageAction->blockSignals(true);
        m_paintMaskImageAction->setChecked(!showAsErase);
        m_eraseMaskImageAction->setChecked(showAsErase);
        m_paintMaskImageAction->blockSignals(false);
        m_eraseMaskImageAction->blockSignals(false);
    });
    
    // control actions
    m_paintControlAction = new QAction("Paint", this);
    m_paintControlAction->setCheckable(true);
    m_paintControlAction->setChecked(true);
    m_paintControlAction->setToolTip(
        "<b>Paint mode</b><br>"
        "Draw directly on the image using a brush. Adjust brush size, hardness and opacity "
        "in the toolbar. Use the colour picker to sample colours from the image. "
        "Supports undo/redo for every stroke.");
    connect(m_paintControlAction, &QAction::toggled, this, &MainWindow::updateControlButtonState);

    m_maskControlAction = new QAction("Mask classes", this);
    m_maskControlAction->setCheckable(true);
    m_maskControlAction->setToolTip(
        "<b>Mask classes mode</b><br>"
        "Assign semantic class labels to image regions by painting with a class colour. "
        "Select the active class in the toolbar and paint to create or refine a pixel-wise "
        "segmentation mask. Each class is stored as a separate colour channel.");
    connect(m_maskControlAction, &QAction::toggled, this, &MainWindow::updateControlButtonState);

    m_inpaintingControlAction = new QAction("Inpainting", this);
    m_inpaintingControlAction->setCheckable(true);
    m_inpaintingControlAction->setToolTip(
        "<b>Inpainting mode</b><br>"
        "Paint the region to be inpainted, then click <b>Run</b> to fill it automatically "
        "using PatchMatch or LaMa AI inpainting. The result is placed on a new layer.");
    connect(m_inpaintingControlAction, &QAction::toggled, this, &MainWindow::updateControlButtonState);

    m_layerControlAction = new QAction("Layer", this);
    m_layerControlAction->setCheckable(true);
    m_layerControlAction->setToolTip(
        "<b>Layer mode</b><br>"
        "Manage image layers: add, duplicate, reorder, show/hide or delete layers. "
        "Each layer holds an independent image region that can be repositioned and composited "
        "over the base image. Layer operations are tracked in the undo history.");
    connect(m_layerControlAction, &QAction::toggled, this, &MainWindow::updateControlButtonState);

    m_lassoControlAction = new QAction("Free selection", this);
    m_lassoControlAction->setCheckable(true);
    m_lassoControlAction->setToolTip(
        "<b>Free selection mode</b><br>"
        "Draw a freehand lasso around any region to cut it out of the image and place it "
        "on a new layer. The cut-out can then be moved, scaled or deleted independently. "
        "The operation is recorded in the undo history.");
    connect(m_lassoControlAction, &QAction::toggled, this, &MainWindow::updateControlButtonState);

    m_polygonControlAction = new QAction("Polygon", this);
    m_polygonControlAction->setCheckable(true);
    m_polygonControlAction->setToolTip(
        "<b>Polygon mode</b><br>"
        "Define precise selections and annotations by placing polygon vertices on the image. "
        "Add, move or delete individual points to refine the shape. Finished polygons can be "
        "converted to layers or used as region boundaries for other operations.");
    connect(m_polygonControlAction, &QAction::toggled, this, &MainWindow::updateControlButtonState);

    // "Check for updates" lives in the macOS application menu (the one named
    // after the app).  ApplicationSpecificRole tells Qt to move the action
    // there automatically; on non-macOS platforms it ends up in the menu below.
    {
        const QString ver = QApplication::applicationVersion();
        QMenu* appMenu = menuBar()->addMenu(
            QString("ImageEditor %1").arg(ver));

        QAction* checkUpdateAction = new QAction(tr("Check for updates…"), this);
        checkUpdateAction->setMenuRole(QAction::ApplicationSpecificRole);
        checkUpdateAction->setToolTip(
            "<b>Check for updates</b><br>"
            "Connect to the update server and check whether a newer version of ImageEditor is available.");
        connect(checkUpdateAction, &QAction::triggered, this, [this](){
            triggerUpdateCheck(false);
        });
        appMenu->addAction(checkUpdateAction);

        QAction* aboutAction = new QAction(tr("About ImageEditor…"), this);
        aboutAction->setMenuRole(QAction::AboutRole);
        aboutAction->setToolTip(
            "<b>About ImageEditor</b><br>"
            "Show version information, licence details and credits for ImageEditor.");
        connect(aboutAction, &QAction::triggered, this, &MainWindow::showAboutDialog);
        appMenu->addAction(aboutAction);
    }
  }
}

void MainWindow::hideAllLayerToolbars()
{
  qCDebug(logEditor) << "MainWindow::hideAllLayerToolbars(): Processing...";
  {
    m_translateLayerToolbar->setVisible(false);
    m_canvasWarpLayerToolbar->setVisible(false);
    m_mirrorLayerToolbar->setVisible(false);
    m_rotateLayerToolbar->setVisible(false);
    m_scaleLayerToolbar->setVisible(false);
    m_perspectiveLayerToolbar->setVisible(false);
  }
}

void MainWindow::updatePolygonEnabledState( bool isToggled )
{
  if ( isToggled && m_polygonOperationItem )
    m_polygonOperationItem->setEnabled(false);
}

void MainWindow::updateControlButtonState() 
{
  qCDebug(logEditor) << "MainWindow::updateControlButtonState(): Processing...";
  {
    MainOperationMode operationMode;
    // --- ---
    bool isA = sender() == m_paintControlAction? 1 : 0;
    bool isB = sender() == m_lassoControlAction ? 1 : 0;
    bool isC = sender() == m_maskControlAction ? 1 : 0;
    bool isD = sender() == m_polygonControlAction ? 1 : 0;
    bool isE = sender() == m_layerControlAction ? 1 : 0;
    bool isF = sender() == m_inpaintingControlAction ? 1 : 0;
    // --- ---
    bool paintIsChecked     = m_paintControlAction->isChecked();
    bool lassoIsChecked     = m_lassoControlAction->isChecked();
    bool maskIsChecked      = m_maskControlAction->isChecked();
    bool polygonIsChecked   = m_polygonControlAction->isChecked();
    bool layerIsChecked     = m_layerControlAction->isChecked();
    bool inpaintIsChecked   = m_inpaintingControlAction->isChecked();
    // --- ---
    if ( isA && paintIsChecked && (lassoIsChecked || maskIsChecked || inpaintIsChecked || polygonIsChecked || layerIsChecked) ) {
     m_lassoControlAction->setChecked(false);
     m_maskControlAction->setChecked(false);
     m_inpaintingControlAction->setChecked(false);
     m_polygonControlAction->setChecked(false);
     m_layerControlAction->setChecked(false);
     m_polygonToolbar->setVisible(false);
     m_lassoToolbar->setVisible(false);
     m_maskToolbar->setVisible(false);
     m_inpaintingToolbar->setVisible(false);
     m_layerToolbar->setVisible(false);
    }
    if ( isB && lassoIsChecked && (paintIsChecked || maskIsChecked || inpaintIsChecked || polygonIsChecked || layerIsChecked) ) {
     m_paintControlAction->setChecked(false);
     m_maskControlAction->setChecked(false);
     m_inpaintingControlAction->setChecked(false);
     m_polygonControlAction->setChecked(false);
     m_layerControlAction->setChecked(false);
     m_polygonToolbar->setVisible(false);
     m_editToolbar->setVisible(false);
     m_maskToolbar->setVisible(false);
     m_inpaintingToolbar->setVisible(false);
     m_layerToolbar->setVisible(false);
    }
    if ( isC && maskIsChecked && (paintIsChecked || lassoIsChecked || inpaintIsChecked || polygonIsChecked || layerIsChecked) ) {
     m_paintControlAction->setChecked(false);
     m_lassoControlAction->setChecked(false);
     m_inpaintingControlAction->setChecked(false);
     m_polygonControlAction->setChecked(false);
     m_layerControlAction->setChecked(false);
     m_polygonToolbar->setVisible(false);
     m_editToolbar->setVisible(false);
     m_lassoToolbar->setVisible(false);
     m_inpaintingToolbar->setVisible(false);
     m_layerToolbar->setVisible(false);
    }
    if ( isD && polygonIsChecked && (paintIsChecked || lassoIsChecked || maskIsChecked || inpaintIsChecked || layerIsChecked) ) {
     m_paintControlAction->setChecked(false);
     m_lassoControlAction->setChecked(false);
     m_maskControlAction->setChecked(false);
     m_inpaintingControlAction->setChecked(false);
     m_layerControlAction->setChecked(false);
     m_editToolbar->setVisible(false);
     m_lassoToolbar->setVisible(false);
     m_maskToolbar->setVisible(false);
     m_inpaintingToolbar->setVisible(false);
     m_layerToolbar->setVisible(false);
    }
    if ( isE && layerIsChecked && (paintIsChecked || lassoIsChecked || maskIsChecked || inpaintIsChecked || polygonIsChecked) ) {
     m_paintControlAction->setChecked(false);
     m_lassoControlAction->setChecked(false);
     m_maskControlAction->setChecked(false);
     m_inpaintingControlAction->setChecked(false);
     m_polygonControlAction->setChecked(false);
     m_editToolbar->setVisible(false);
     m_lassoToolbar->setVisible(false);
     m_maskToolbar->setVisible(false);
     m_inpaintingToolbar->setVisible(false);
     m_polygonToolbar->setVisible(false);
    }
    if ( isF && inpaintIsChecked && (paintIsChecked || lassoIsChecked || maskIsChecked || polygonIsChecked || layerIsChecked) ) {
     m_paintControlAction->setChecked(false);
     m_lassoControlAction->setChecked(false);
     m_maskControlAction->setChecked(false);
     m_polygonControlAction->setChecked(false);
     m_layerControlAction->setChecked(false);
     m_polygonToolbar->setVisible(false);
     m_editToolbar->setVisible(false);
     m_lassoToolbar->setVisible(false);
     m_maskToolbar->setVisible(false);
     m_layerToolbar->setVisible(false);
    }
    // --- ---
    if ( !isE ) {
      hideAllLayerToolbars();
    }
    // --- ---
    if ( m_paintControlAction->isChecked() ) {
     m_editToolbar->setVisible(true);
     m_operationMode = MainOperationMode::Paint;
    } else if ( m_lassoControlAction->isChecked() ) {
     m_lassoToolbar->setVisible(true);
     m_operationMode = MainOperationMode::FreeSelection;
    } else if ( m_maskControlAction->isChecked() ) {
     m_maskToolbar->setVisible(true);
     m_operationMode = MainOperationMode::Mask;
    } else if ( m_inpaintingControlAction->isChecked() ) {
     m_inpaintingToolbar->setVisible(true);
     m_imageView->setMaskLabel(1);
     m_operationMode = MainOperationMode::Inpainting;
    } else if ( m_polygonControlAction->isChecked() ) {
     m_polygonToolbar->setVisible(true);
     m_operationMode = MainOperationMode::Polygon;
     m_imageView->setPolygonIndex( static_cast<quint8>(activePolygon("")), true );
    } else if ( m_layerControlAction->isChecked() ) {
     m_layerToolbar->setVisible(true);
     m_operationMode = MainOperationMode::ImageLayer;
    }
    m_imageView->setMaskOverlayVisible( m_operationMode == MainOperationMode::Mask
                                      || m_operationMode == MainOperationMode::Inpainting );
  }
}

void MainWindow::updateButtonState() 
{
    bool isA = sender() == m_pipetteAction? 1 : 0;
    bool isB = sender() == m_rubberAction ? 1 : 0;
    bool isC = sender() == m_lassoAction ? 1 : 0;
    bool pipetteIsChecked = m_pipetteAction->isChecked();
    bool paintIsChecked = m_rubberAction->isChecked();
    bool lassoIsChecked = m_lassoAction->isChecked();
    if ( isB && m_rubberAction->isChecked() && ( pipetteIsChecked || lassoIsChecked ) ) {
       m_pipetteAction->setChecked(false);
       m_lassoAction->setChecked(false);
    }
    if ( isA && m_pipetteAction->isChecked() && ( paintIsChecked || lassoIsChecked ) ) {
       m_rubberAction->setChecked(false);
       m_lassoAction->setChecked(false);
    }
    if ( isC && m_lassoAction->isChecked() && ( paintIsChecked || pipetteIsChecked ) ) {
       m_rubberAction->setChecked(false);
       m_pipetteAction->setChecked(false);
    }
}

// --- Default Colors ---
QComboBox* MainWindow::buildDefaultColorComboBox( const QString& name, int maxItems )
{
    QComboBox* colorComboBox = new QComboBox();
    colorComboBox->setItemDelegate(new QStyledItemDelegate(colorComboBox));
    QVector<QColor> colors = defaultMaskColors();
    colorComboBox->setIconSize(QSize(20, 20));
    colorComboBox->setMinimumWidth(110);
    unsigned int i = 0;
    int added = 0;
    for ( const auto& color : colors ) {
      if ( i!=0 ) {
        if ( maxItems > 0 && added >= maxItems ) break;
        QPixmap pixmap(24,24);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
         painter.setRenderHint(QPainter::Antialiasing);
         painter.setBrush(color);
         painter.setPen(QPen(Qt::black, 1));
         painter.drawRoundedRect(2, 2, 20, 20, 4, 4);
        painter.end();
        colorComboBox->addItem(QIcon(pixmap),QString("%1 %2").arg(name).arg(i));
        ++added;
      }
      i += 1;
    }
    // --- disable ComboBox entries ---
/*
    QStandardItemModel* model = qobject_cast<QStandardItemModel*>(colorComboBox->model());
    if ( model ) {
      for ( int i = 1; i < 10; ++i ) {
        QStandardItem* item = model->item(i);
        if ( item ) {
            item->setEnabled(false);
            // item->setFlags(Qt::NoItemFlags);
            // item->setForeground(QPalette().brush(QPalette::Disabled, QPalette::Text));
        }
       }
    }
*/
    return colorComboBox;
}

void MainWindow::createToolbars()
{
  qCDebug(logEditor) << "MainWindow::createToolbars(): Processing...";
  {
    // ============================================================
    // create first toolbar
    // ============================================================
    QToolBar *fileToolbar = new QToolBar("View",this);
    fileToolbar->setStyleSheet("QToolBar { background-color:#222222; } QToolButton { color:white; background-color:#222222; }");
    fileToolbar->setAutoFillBackground(true);
    fileToolbar->setMovable(false);
    fileToolbar->setFloatable(false);
    fileToolbar->setFixedHeight(34);
    addToolBar(Qt::TopToolBarArea,fileToolbar);
    fileToolbar->addAction(m_openAction);
    fileToolbar->addAction(m_saveAsAction);
    fileToolbar->addAction(m_zoom1to1Action);
    fileToolbar->insertSeparator(m_zoom1to1Action);
    fileToolbar->addAction(m_fitAction);
    fileToolbar->addAction(m_crosshairAction);
    // color tables
    QComboBox* colorTableCombo = new QComboBox();
    colorTableCombo->addItems({
        "Original","Invert",
        "Red","Green","Blue","Magenta","Cyan","Yellow",
        "Hot","Cold","Copper",
        "Jet","Viridis","Plasma","Inferno",
        "Nissl","Myelin"
    });
    colorTableCombo->setToolTip(
        "<b>Colormap</b><br>"
        "Apply a colour lookup table to the greyscale image for pseudo-colour visualisation. "
        "\"Original\" shows the raw grey values; scientific maps (Jet, Viridis, Plasma, Inferno) "
        "highlight intensity gradients; histology maps (Nissl, Myelin) mimic common tissue stains.");
    fileToolbar->addWidget(colorTableCombo);
    connect(colorTableCombo, &QComboBox::currentTextChanged, m_imageView, [this](const QString& text){
       // helper: build LUT by linear interpolation through anchor stops {index, r, g, b}
       struct Stop { int x; int r,g,b; };
       auto ramp = [](std::initializer_list<Stop> stops) {
           QVector<QRgb> lut(256);
           auto it = stops.begin();
           auto nx = std::next(it);
           for (int i = 0; i < 256; ++i) {
               while (nx != stops.end() && nx->x <= i) { it = nx; ++nx; }
               float t = (nx != stops.end() && nx->x > it->x)
                         ? float(i - it->x) / float(nx->x - it->x) : 0.f;
               lut[i] = qRgb(int(it->r + t*(nx->r - it->r)),
                              int(it->g + t*(nx->g - it->g)),
                              int(it->b + t*(nx->b - it->b)));
           }
           return lut;
       };

       QVector<QRgb> lut(256);
       if      (text=="Original") for(int i=0;i<256;i++) lut[i]=qRgb(i,i,i);
       else if (text=="Invert")   for(int i=0;i<256;i++) lut[i]=qRgb(255-i,255-i,255-i);
       else if (text=="Red")      for(int i=0;i<256;i++) lut[i]=qRgb(i,0,0);
       else if (text=="Green")    for(int i=0;i<256;i++) lut[i]=qRgb(0,i,0);
       else if (text=="Blue")     for(int i=0;i<256;i++) lut[i]=qRgb(0,0,i);
       else if (text=="Magenta")  for(int i=0;i<256;i++) lut[i]=qRgb(i,0,i);
       else if (text=="Cyan")     for(int i=0;i<256;i++) lut[i]=qRgb(0,i,i);
       else if (text=="Yellow")   for(int i=0;i<256;i++) lut[i]=qRgb(i,i,0);
       // ── ramp-based LUTs ──────────────────────────────────────────────────
       else if (text=="Hot")    // black → red → yellow → white
           lut = ramp({{0,0,0,0},{85,255,0,0},{170,255,255,0},{255,255,255,255}});
       else if (text=="Cold")   // black → blue → cyan → white
           lut = ramp({{0,0,0,0},{85,0,0,255},{170,0,255,255},{255,255,255,255}});
       else if (text=="Copper") // black → copper/orange → light copper
           lut = ramp({{0,0,0,0},{200,255,127,80},{255,255,200,160}});
       else if (text=="Jet") {  // blue → cyan → green → yellow → red
           for(int i=0;i<256;i++){
               float v=i/255.f;
               float r=qBound(0.f,1.5f-qAbs(4.f*v-3.f),1.f);
               float g=qBound(0.f,1.5f-qAbs(4.f*v-2.f),1.f);
               float b=qBound(0.f,1.5f-qAbs(4.f*v-1.f),1.f);
               lut[i]=qRgb(int(r*255),int(g*255),int(b*255));
           }
       }
       else if (text=="Viridis") // perceptually uniform blue-green-yellow
           lut = ramp({{0,68,1,84},{32,71,41,122},{64,59,82,139},{96,44,113,142},
                       {128,33,144,141},{160,53,183,121},{192,94,201,98},
                       {224,170,220,50},{255,253,231,37}});
       else if (text=="Plasma")  // perceptually uniform purple-red-yellow
           lut = ramp({{0,13,8,135},{32,84,2,163},{64,139,10,165},{96,185,50,137},
                       {128,219,92,104},{160,244,136,73},{192,254,188,43},
                       {224,239,234,30},{255,240,249,33}});
       else if (text=="Inferno") // perceptually uniform black-purple-orange-yellow
           lut = ramp({{0,0,0,4},{32,40,11,84},{64,101,21,110},{96,159,42,99},
                       {128,212,72,66},{160,245,125,21},{192,252,193,44},
                       {224,252,255,164},{255,252,255,164}});
       // ── histology-specific ───────────────────────────────────────────────
       else if (text=="Nissl")  // dark-purple neural cell staining
           // bright region (low gray) = unstained → white/yellow
           // dark region (high gray)  = Nissl substance → deep violet
           lut = ramp({{0,255,255,240},{64,220,200,230},{128,160,120,200},
                       {192,90,40,150},{255,30,0,80}});
       else if (text=="Myelin") // myelin sheath staining (Luxol fast blue style)
           // dark myelin = deep blue/teal, background = cream/white
           lut = ramp({{0,255,252,230},{64,200,230,210},{128,80,180,170},
                       {192,20,90,140},{255,0,30,100}});

       m_imageView->setColorTable(lut);
       if (m_histogramWidget) m_histogramWidget->setColorTable(lut);
#ifdef HASTIFF
       m_bigTiffViewer->setColorTable(lut);
#endif
#ifdef HASHDF5
       m_hdf5Viewer->setColorTable(lut);
#endif
       scheduleOverviewRefresh();
    });

    fileToolbar->addAction(m_showDockWidgets);
    fileToolbar->insertSeparator(m_showDockWidgets);
    fileToolbar->addAction(m_undoAction);
    fileToolbar->insertSeparator(m_undoAction);
    fileToolbar->addAction(m_redoAction);
    fileToolbar->addAction(m_sortHistoryAction);
    fileToolbar->insertSeparator(m_sortHistoryAction);
    fileToolbar->addAction(m_saveHistoryAction);
    fileToolbar->insertSeparator(m_saveHistoryAction);
    fileToolbar->addAction(m_openHistoryAction);
    fileToolbar->addAction(m_configAction);
    fileToolbar->insertSeparator(m_configAction);
    // add spacer
    QWidget* spacer = new QWidget();
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    QWidgetAction* spacerAction = new QWidgetAction(fileToolbar);
    spacerAction->setDefaultWidget(spacer);
    fileToolbar->addAction(spacerAction);
    fileToolbar->addAction(m_quitAction);
    
    // ============================================================
    //  toolbar break
    // ============================================================
    addToolBarBreak(Qt::TopToolBarArea);
    
    // ============================================================
    // create second toolbar
    // ============================================================
    m_controlToolbar = addToolBar(tr("Control"));
    QToolBar* controlToolbar = m_controlToolbar;
    controlToolbar->setFixedHeight(34);

    controlToolbar->setStyleSheet(("QToolBar { background-color: #303030; border-bottom: 1px solid #1e1e1e; spacing: 4px; }"));
    
   // controlToolbar->setStyleSheet("QToolBar { background-color:#220022; } QToolButton { color:white; background-color:#222222; }");
    
   // QPalette pal = controlToolbar->palette();
   // pal.setColor(QPalette::Window, Qt::red); // "Window" ist bei Toolbars oft der Hintergrund
   // controlToolbar->setPalette(pal);
   // controlToolbar->setAutoFillBackground(true);

    // controlToolbar->setStyleSheet("QToolBar { background-color:#222222; } QToolButton { color:white; background-color:#222222; }");
    
    controlToolbar->addAction(m_paintControlAction);
    controlToolbar->addAction(m_maskControlAction);
    controlToolbar->addAction(m_inpaintingControlAction);
    controlToolbar->addAction(m_lassoControlAction);
    controlToolbar->addAction(m_polygonControlAction);
    controlToolbar->addAction(m_layerControlAction);
    
    // ============================================================
    // create edit toolbar
    // ============================================================
    m_editToolbar = addToolBar(tr("Edit"));
    // When the edit toolbar is hidden (mode switch away from Paint),
    // disable the paint tool so the brush preview circle disappears.
    connect(m_editToolbar, &QToolBar::visibilityChanged, m_imageView,
            [this](bool visible){ if ( !visible ) m_imageView->setPaintToolEnabled(false); });
    m_editToolbar->addAction(m_pipetteAction);
    QLabel* pipetteColorLabel = new QLabel(" Color ");
    m_editToolbar->addWidget(pipetteColorLabel);
    QPushButton* pipetteColorButton = new QPushButton();
    pipetteColorButton->setFixedSize(20,20);
     QPixmap whitepixmap(20,20);
     whitepixmap.fill(Qt::white);
    pipetteColorButton->setIcon(whitepixmap);
    pipetteColorButton->setIconSize(QSize(20,20));
    pipetteColorButton->setFlat(true);
    pipetteColorButton->setToolTip(
        "<b>Brush colour</b><br>"
        "Shows the current paint colour. Click to open the colour picker and choose a new colour. "
        "The colour is also updated automatically when you use the Pipette to sample from the image.");
    connect(pipetteColorButton, &QPushButton::clicked, this, [this,pipetteColorButton](){
      QColor c = QColorDialog::getColor(Qt::red,this,"Select Brush Color");
      if( c.isValid() ) {
       m_imageView->setBrushColor(c);
       QPixmap pix(20,20); 
       pix.fill(c); 
       pipetteColorButton->setIcon(pix);
      }
    }); 
    connect(m_imageView, &ImageView::pickedColorChanged, this, [pipetteColorButton](const QColor& c){
     QPixmap pix(20,20); 
     pix.fill(c); 
     pipetteColorButton->setIcon(pix);
    });
    m_editToolbar->addWidget(pipetteColorButton);
    m_editToolbar->addAction(m_rubberAction);
    // Rubber size
    QLabel* brushLabel = new QLabel(" Size:");
    m_editToolbar->addWidget(brushLabel);
    QSpinBox* brushSpin = new QSpinBox();
    brushSpin->setFocusPolicy(Qt::ClickFocus);
    brushSpin->setRange(1,50);
    brushSpin->setValue(5);
    brushSpin->setToolTip(
        "<b>Brush size</b><br>"
        "Radius of the paint brush in pixels (1–50). "
        "Larger values cover more area per stroke.");
    m_editToolbar->addWidget(brushSpin);
    connect(brushSpin, QOverload<int>::of(&QSpinBox::valueChanged), m_imageView, &ImageView::setBrushRadius);
    // Brush hardness
    QLabel* hardnessLabel = new QLabel(" Hardness:");
    m_editToolbar->addWidget(hardnessLabel);
    QSlider* hardnessSlider = new QSlider(Qt::Horizontal);
    hardnessSlider->setRange(1,100); // 1..100 %
    hardnessSlider->setValue(100);
    hardnessSlider->setFixedWidth(80);
    hardnessSlider->setToolTip(
        "<b>Brush hardness</b><br>"
        "Controls the softness of the brush edge (1–100%). "
        "At 100% the edge is hard and crisp; lower values produce a feathered, soft edge.");
    m_editToolbar->addWidget(hardnessSlider);
    QLabel* hardnessValueLabel = new QLabel(QString::number(hardnessSlider->value()) + "%");
    m_editToolbar->addWidget(hardnessValueLabel);
    connect(hardnessSlider, &QSlider::valueChanged, m_imageView, [this,hardnessValueLabel](int val){
      m_imageView->setBrushHardness(val/100.0);
      hardnessValueLabel->setText(QString::number(val) + "%");
    });
    m_editToolbar->addSeparator();
    m_editToolbar->addAction(m_undoAction);
    m_editToolbar->addAction(m_redoAction);

    // ============================================================
    // create layer toolbar
    // ============================================================
    m_layerToolbar = addToolBar(tr("Layer"));
    // --- layer selection ---
    m_selectLayerItem = new QComboBox();
    m_selectLayerItem->addItems({"None yet defined"});
    m_selectLayerItem->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_selectLayerItem->setToolTip(
        "<b>Active layer</b><br>"
        "Select which layer to work on. All transform and edit operations apply to the chosen layer.");
    m_layerToolbar->addWidget(m_selectLayerItem);
    connect(m_selectLayerItem,&QComboBox::currentTextChanged,this,&MainWindow::selectLayerItem);
    connect(m_selectLayerItem, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        if (m_centralStack && m_centralStack->currentIndex() == 1) {
            const int id = m_selectLayerItem->currentData().toInt();
            for (Layer* l : m_imageView->layers()) {
                if (l->id() == id) { editLayer(l); return; }
            }
        }
    });

    auto* editorBtn = new QPushButton(tr("Editor"));
    editorBtn->setFixedHeight(24);
    editorBtn->setFocusPolicy(Qt::NoFocus);
    editorBtn->setToolTip(
        "<b>Editor</b><br>"
        "Open the layer editor panel for the currently selected layer to inspect and adjust its properties.");
    m_layerToolbar->addWidget(editorBtn);
    connect(editorBtn, &QPushButton::clicked, this, [this] {
        const int id = m_selectLayerItem->currentData().toInt();
        for (Layer* l : m_imageView->layers()) {
            if (l->id() == id) { editLayer(l); return; }
        }
    });

    // --- operation modus ---
    m_transformLayerItem = new QComboBox();
    auto *view = new QListView(m_transformLayerItem);
    view->setMouseTracking(true);
    m_transformLayerItem->setView(view);
    m_transformLayerItem->addItems({"Translate","Rotate","Scale","Mirror","Perspective","Cage warp"});
    m_transformLayerItem->setToolTip(
        "<b>Transform mode</b><br>"
        "Choose how to manipulate the active layer:<br>"
        "<b>Translate</b> — move the layer by dragging<br>"
        "<b>Rotate</b> — rotate around its centre<br>"
        "<b>Scale</b> — resize proportionally or freely<br>"
        "<b>Mirror</b> — flip horizontally or vertically<br>"
        "<b>Perspective</b> — apply a four-corner perspective warp<br>"
        "<b>Cage warp</b> — deform with a freeform control-point mesh");
    if ( !EditorStyle::instance().hasPerspective() ) {
      // disable entries (4=Perpective)
      const int perspectiveIndex = m_transformLayerItem->findText("Perspective");
      auto *model = qobject_cast<QStandardItemModel*>(m_transformLayerItem->model());
      if ( model && perspectiveIndex >= 0 ) {
        if ( QStandardItem *item = model->item(perspectiveIndex) ) {
          item->setFlags(item->flags() & ~(Qt::ItemIsEnabled | Qt::ItemIsSelectable));
        }
      }
      m_transformLayerItem->view()->setItemDelegate(
          new ComboItemDelegate(perspectiveIndex, m_transformLayerItem->view()));
    }
    // >>>
    m_layerToolbar->addWidget(m_transformLayerItem);
    connect(m_transformLayerItem, &QComboBox::currentTextChanged, this, [this](const QString& text){
    
      // --- get transform mode ---
      LayerItem::OperationMode transformMode = LayerItem::OperationMode::None;
      if ( text.startsWith("Translate") ) transformMode = LayerItem::OperationMode::Translate;
      else if ( text.startsWith("Rotate") ) transformMode = LayerItem::OperationMode::Rotate;
      else if ( text.startsWith("Scale") ) transformMode = LayerItem::OperationMode::Scale;
      else if ( text.startsWith("Mirror") ) transformMode = LayerItem::OperationMode::Flip;
      else if ( text.startsWith("Perspective") ) transformMode = LayerItem::OperationMode::Perspective;
      else if ( text.startsWith("Cage warp") ) transformMode = LayerItem::OperationMode::CageWarp;
      
      // --- update visibility of layer sub toolbar ---
      bool translateLayerIsVisible = transformMode == LayerItem::OperationMode::Translate ? true : false;
      m_translateLayerToolbar->setVisible(translateLayerIsVisible);
      bool rotateLayerIsVisible = transformMode == LayerItem::OperationMode::Rotate ? true : false;
      m_rotateLayerToolbar->setVisible(rotateLayerIsVisible);
      bool scaleLayerIsVisible = transformMode == LayerItem::OperationMode::Scale ? true : false;
      m_scaleLayerToolbar->setVisible(scaleLayerIsVisible);
      bool cageWrapLayerIsVisible = transformMode == LayerItem::OperationMode::CageWarp ? true : false;
      m_canvasWarpLayerToolbar->setVisible(cageWrapLayerIsVisible);
      bool mirrorLayerIsVisible = transformMode == LayerItem::OperationMode::Flip ? true : false;
      m_mirrorLayerToolbar->setVisible(mirrorLayerIsVisible);
      bool perspectiveLayerIsVisible = transformMode == LayerItem::OperationMode::Perspective ? true : false;
      m_perspectiveLayerToolbar->setVisible(perspectiveLayerIsVisible);
      
      // --- set operation mode ---
      m_imageView->setLayerOperationMode(transformMode);
      
      // --- set visibility of helpers ---
      m_imageView->setOverlayVisibility(1,false);  // hide transform overlay
      m_imageView->setOverlayVisibility(2,false);  // hidemperepective overlay
       
    });
    
    // --- sub toolbar layer translate ---
    m_translateLayerToolbar = addToolBar(tr("TranslateLayer"));
    QLabel* translateXLayerLabel = new QLabel(" XTranslate:");
    m_translateLayerToolbar->addWidget(translateXLayerLabel);
    m_translateXLayerSpin = new QDoubleSpinBox();
    m_translateXLayerSpin->setReadOnly(true);
    m_translateXLayerSpin->setFocusPolicy(Qt::ClickFocus);
    m_translateXLayerSpin->setRange(-100000.0,100000.0);
    m_translateXLayerSpin->setValue(0.0);
    m_translateXLayerSpin->setToolTip("<b>X position</b><br>Current horizontal offset of the layer in pixels (read-only, updated while dragging).");
    m_translateLayerToolbar->addWidget(m_translateXLayerSpin);
    QLabel* translateYLayerLabel = new QLabel(" YTranslate:");
    m_translateLayerToolbar->addWidget(translateYLayerLabel);
    m_translateYLayerSpin = new QDoubleSpinBox();
    m_translateYLayerSpin->setReadOnly(true);
    m_translateYLayerSpin->setFocusPolicy(Qt::ClickFocus);
    m_translateYLayerSpin->setRange(-100000.0,100000.0);
    m_translateYLayerSpin->setValue(0.0);
    m_translateYLayerSpin->setToolTip("<b>Y position</b><br>Current vertical offset of the layer in pixels (read-only, updated while dragging).");
    m_translateLayerToolbar->addWidget(m_translateYLayerSpin);
    m_translateLayerToolbar->setVisible(false);
    
    // --- sub toolbar layer scale ---
    m_scaleLayerToolbar = addToolBar(tr("ScaleLayer"));
    QLabel* scaleXLayerLabel = new QLabel(" XScale:");
    m_scaleLayerToolbar->addWidget(scaleXLayerLabel);
    m_scaleXLayerSpin = new QDoubleSpinBox();
    m_scaleXLayerSpin->setReadOnly(true);
    m_scaleXLayerSpin->setFocusPolicy(Qt::ClickFocus);
    m_scaleXLayerSpin->setRange(-100.0,100.0);
    m_scaleXLayerSpin->setValue(1.0);
    m_scaleXLayerSpin->setToolTip("<b>X scale</b><br>Current horizontal scale factor of the layer (read-only). 1.0 = original size.");
    m_scaleLayerToolbar->addWidget(m_scaleXLayerSpin);
    QLabel* scaleYLayerLabel = new QLabel(" YScale:");
    m_scaleLayerToolbar->addWidget(scaleYLayerLabel);
    m_scaleYLayerSpin = new QDoubleSpinBox();
    m_scaleYLayerSpin->setReadOnly(true);
    m_scaleYLayerSpin->setFocusPolicy(Qt::ClickFocus);
    m_scaleYLayerSpin->setRange(-100.0,100.0);
    m_scaleYLayerSpin->setValue(1.0);
    m_scaleYLayerSpin->setToolTip("<b>Y scale</b><br>Current vertical scale factor of the layer (read-only). 1.0 = original size.");
    m_scaleLayerToolbar->addWidget(m_scaleYLayerSpin);
    QPushButton *resetScaleAction = new QPushButton("Reset");
    resetScaleAction->setFocusPolicy(Qt::ClickFocus);
    resetScaleAction->setToolTip("<b>Reset scale</b><br>Restore the layer to its original size (scale 1:1).");
    connect(resetScaleAction, &QPushButton::clicked, this, [this]() {
      LayerItem *layerItem = m_imageView->getLayerItem(m_selectLayerItem->currentText());
      if ( layerItem != nullptr ) layerItem->scale(1.0,1.0);
    });
    m_scaleLayerToolbar->addWidget(resetScaleAction);
    m_scaleLayerToolbar->setVisible(false);
    
    // --- sub toolbar layer mirror ---
    m_mirrorLayerToolbar = addToolBar(tr("MirrorLayer"));
    QLabel* mirrorDirectionLabel = new QLabel(" Direction:");
    m_mirrorLayerToolbar->addWidget(mirrorDirectionLabel);
    m_mirrorDirectionCombo = new QComboBox();
    m_mirrorDirectionCombo->addItems({"Horizontal","Vertical"});
    m_mirrorDirectionCombo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_mirrorDirectionCombo->setToolTip(
        "<b>Mirror direction</b><br>"
        "<b>Horizontal</b> — flip the layer left–right.<br>"
        "<b>Vertical</b> — flip the layer top–bottom.");
    m_mirrorLayerToolbar->addWidget(m_mirrorDirectionCombo);
    QPushButton *doMirrorAction = new QPushButton("Apply");
    doMirrorAction->setFocusPolicy(Qt::ClickFocus);
    doMirrorAction->setToolTip("<b>Apply mirror</b><br>Flip the active layer in the selected direction.");
    connect(doMirrorAction, &QPushButton::clicked, this, [this]() {
      LayerItem *layerItem = m_imageView->getLayerItem(m_selectLayerItem->currentText());
      if ( layerItem != nullptr ) layerItem->mirror(m_mirrorDirectionCombo->currentText() == "Vertical" ? 1 : 2);
    });
    m_mirrorLayerToolbar->addWidget(doMirrorAction);
    m_mirrorLayerToolbar->setVisible(false);
    
    // --- sub toolbar layer rotate ---
    m_rotateLayerToolbar = addToolBar(tr("RotateLayer"));
    QLabel* rotationLayerAngleLabel = new QLabel(" Angle:");
    m_rotateLayerToolbar->addWidget(rotationLayerAngleLabel);
    m_rotationLayerAngleSpin = new QDoubleSpinBox();
    m_rotationLayerAngleSpin->setFocusPolicy(Qt::ClickFocus);
    m_rotationLayerAngleSpin->setRange(-180.0,180.0);
    m_rotationLayerAngleSpin->setSingleStep(EditorStyle::instance().rotationSingleStep());
    m_rotationLayerAngleSpin->setValue(0.0);
    m_rotationLayerAngleSpin->setWrapping(true);
    m_rotationLayerAngleSpin->setToolTip(
        "<b>Rotation angle</b><br>"
        "Rotation of the active layer in degrees (−180° to +180°). "
        "Positive values rotate clockwise; the spinner wraps around at the limits.");
    connect(m_rotationLayerAngleSpin, &QAbstractSpinBox::editingFinished, m_imageView, [this](){
      double value = m_rotationLayerAngleSpin->value();
      LayerItem *layer = m_imageView->getSelectedItem();
      if ( layer ) {
        m_imageView->rotateLayer(*layer, value - layer->getRotationAngle());
      } else showMessage("Rotation failed. No image layer selected.",1);
    });
    m_rotateLayerToolbar->addWidget(m_rotationLayerAngleSpin);
    m_rotateLayerToolbar->setVisible(false);
    
    // --- sub toolbar layer perspective ---
    m_perspectiveLayerToolbar = addToolBar(tr("PerspectiveLayer"));
    QPushButton *resetPerspectiveAction = new QPushButton("Reset");
    resetPerspectiveAction->setFocusPolicy(Qt::ClickFocus);
    resetPerspectiveAction->setToolTip("<b>Reset perspective</b><br>Remove all perspective distortion and restore the layer to its flat, undistorted shape.");
    connect(resetPerspectiveAction, &QPushButton::clicked, this, [this]() {
      if ( m_imageView ) {
        m_imageView->setPerspectiveWarpReset();
      }
    });
    m_perspectiveLayerToolbar->addWidget(resetPerspectiveAction);
    m_perspectiveLayerToolbar->setVisible(false);
    
    // --- sub toolbar layer cage control ---
    m_canvasWarpLayerToolbar = addToolBar(tr("CanvasWarpLayer"));
    // --- cage control points ---
    QLabel* cageControlPointsLabel = new QLabel(" Cage control points:");
    m_canvasWarpLayerToolbar->addWidget(cageControlPointsLabel);
    QToolButton* btnPlus = new QToolButton(this);
    btnPlus->setText("+");
    btnPlus->setFocusPolicy(Qt::ClickFocus);
    btnPlus->setToolTip("<b>Add control point</b><br>Increase the number of cage warp control points to allow finer local deformation.");
    QToolButton* btnMinus = new QToolButton(this);
    btnMinus->setText("−"); // unicode minus sign, visually centered
    btnMinus->setFocusPolicy(Qt::ClickFocus);
    btnMinus->setToolTip("<b>Remove control point</b><br>Decrease the number of cage warp control points for a coarser, smoother deformation.");
    const QString cpBtnStyle =
        "QToolButton { font-size: 15px; font-weight: bold; padding: 0; margin: 0; } "
        "QToolTip { font-size: 13px; font-weight: normal; }";
    btnPlus->setStyleSheet(cpBtnStyle);
    btnMinus->setStyleSheet(cpBtnStyle);
    btnPlus->setFixedSize(22, 22);
    btnMinus->setFixedSize(22, 22);
    m_canvasWarpLayerToolbar->addWidget(btnPlus);
    m_canvasWarpLayerToolbar->addWidget(btnMinus);
    connect(btnPlus, &QToolButton::clicked, m_imageView, &ImageView::setIncreaseNumberOfCageControlPoints);
    connect(btnMinus, &QToolButton::clicked, m_imageView, &ImageView::setDecreaseNumberOfCageControlPoints);
    // --- fix boundary ---
    QCheckBox* fixBoundaryCheck = new QCheckBox("Fix boundary", this);
    fixBoundaryCheck->setFocusPolicy(Qt::ClickFocus);
    fixBoundaryCheck->setToolTip("<b>Fix boundary</b><br>Lock the outer edge of the cage so only interior control points can be moved. Prevents the layer border from being distorted during warping.");
    fixBoundaryCheck->setChecked(true);
    m_canvasWarpLayerToolbar->addWidget(fixBoundaryCheck);
    connect(fixBoundaryCheck, &QCheckBox::toggled, m_imageView, &ImageView::setCageWarpFixBoundary);
    // --- relaxation ---
    QLabel* cageRelaxationLabel = new QLabel(" Relaxation:");
    m_canvasWarpLayerToolbar->addWidget(cageRelaxationLabel);
    QSpinBox* relaxationSpin = new QSpinBox();
    relaxationSpin->setFocusPolicy(Qt::ClickFocus);
    relaxationSpin->setRange(0,100);
    relaxationSpin->setValue(0);
    relaxationSpin->setToolTip(
        "<b>Relaxation steps</b><br>"
        "Number of smoothing iterations applied after each warp. "
        "Higher values spread the deformation more gradually across the mesh.");
    m_canvasWarpLayerToolbar->addWidget(relaxationSpin);
    connect(relaxationSpin, QOverload<int>::of(&QSpinBox::valueChanged), m_imageView, &ImageView::setCageWarpRelaxationSteps);
    // --- stiffness ---
    QLabel* cageStiffnessLabel = new QLabel(" Stiffness:");
    m_canvasWarpLayerToolbar->addWidget(cageStiffnessLabel);
    QDoubleSpinBox* stiffnessSpin = new QDoubleSpinBox();
    stiffnessSpin->setFocusPolicy(Qt::ClickFocus);
    stiffnessSpin->setRange(0.0,3.0);
    stiffnessSpin->setSingleStep(0.05);
    stiffnessSpin->setValue(0.0);
    stiffnessSpin->setToolTip(
        "<b>Stiffness</b><br>"
        "Controls how rigidly the mesh resists deformation (0.0–3.0). "
        "Higher values keep the shape more intact while lower values allow freer warping.");
    m_canvasWarpLayerToolbar->addWidget(stiffnessSpin);
    connect(stiffnessSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), m_imageView, &ImageView::setCageWarpStiffness);
    // --- Cage edit undo/redo ---
    m_canvasWarpLayerToolbar->addSeparator();
    QAction* cageUndoAction = new QAction(tr("Undo"), this);
    cageUndoAction->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    cageUndoAction->setToolTip("<b>Undo</b><br>Reverse the last cage warp control-point move.");
    connect(cageUndoAction, &QAction::triggered, m_imageView, &ImageView::undoCageWarpOperation);
    m_canvasWarpLayerToolbar->addAction(cageUndoAction);
    QAction* cageRedoAction = new QAction(tr("Redo"), this);
    cageRedoAction->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    cageRedoAction->setToolTip("<b>Redo</b><br>Reapply the last undone cage warp control-point move.");
    connect(cageRedoAction, &QAction::triggered, m_imageView, &ImageView::redoCageWarpOperation);
    m_canvasWarpLayerToolbar->addAction(cageRedoAction);
    m_canvasWarpLayerToolbar->addSeparator();
    // --- Reset cage ---
    QPushButton *resetCageAction = new QPushButton("Reset");
    resetCageAction->setFocusPolicy(Qt::ClickFocus);
    resetCageAction->setToolTip("<b>Reset cage warp</b><br>Remove all cage warp deformation and restore the layer to its original unwarped shape.");
    connect(resetCageAction, &QPushButton::clicked, m_imageView, &ImageView::setCageWarpReset);
    m_canvasWarpLayerToolbar->addWidget(resetCageAction);
    // --- Update for Debugging ---
    // QPushButton *updateAction = new QPushButton("Update");
    // connect(updateAction, &QPushButton::clicked, this, &MainWindow::forcedUpdate);
    // m_canvasWarpLayerToolbar->addWidget(updateAction);
    // --- add control group to toolbar
    m_canvasWarpLayerToolbar->setVisible(false);
    
    m_layerToolbar->setVisible(false);
    
    // ============================================================
    // create mask classes toolbar
    // ============================================================
    m_maskToolbar = addToolBar(tr("MaskClasses"));
    m_maskToolbar->setAutoFillBackground(true);
    m_maskToolbar->addAction(m_openMaskImageAction);
    m_maskToolbar->addAction(m_saveMaskImageAction);
    m_maskToolbar->addWidget(QWidgetUtils::getSeparatorLine());
    m_maskToolbar->addAction(m_createMaskImageAction);
    QLabel* maskIndexLabel = new QLabel(" Index:");
    m_maskToolbar->addWidget(maskIndexLabel);
    m_maskIndexBox = buildDefaultColorComboBox("Label", 10);
    m_maskIndexBox->setToolTip(
        "<b>Active class</b><br>"
        "Select the semantic class to paint with. Each class is shown with its assigned colour. "
        "The Paint and Erase tools affect only the currently selected class.");
    m_maskToolbar->addWidget(m_maskIndexBox);
    QComboBox* maskIndexBox = m_maskIndexBox; // alias for the lambdas below
    QLabel* classTypeLabel = new QLabel(" Type:");
    m_maskToolbar->addWidget(classTypeLabel);
    QComboBox* applyClassImageItem = new QComboBox();
    applyClassImageItem->addItems({"Ignore mask","Mask labels","Only mask labels","Copy where mask","Inpainting"});
    applyClassImageItem->setToolTip(
        "<b>Mask cut type</b><br>"
        "Defines how this class interacts with the lasso cut operation:<br>"
        "<b>Ignore mask</b> — this class is not used during cutting<br>"
        "<b>Mask labels</b> — masked pixels are made transparent in the cut layer<br>"
        "<b>Only mask labels</b> — only masked pixels are kept in the cut layer<br>"
        "<b>Copy where mask</b> — copy image content wherever this class is painted<br>"
        "<b>Inpainting</b> — fill masked regions using image inpainting");
    connect(maskIndexBox, &QComboBox::currentTextChanged, this, [this,applyClassImageItem](const QString& text){
      applyClassImageItem->setCurrentIndex(m_imageView->getMaskCutToolType(text));
      QString numOnly;
      for( auto c : text ) {
       if( c.isDigit() ) numOnly.append(c);
      }
      m_imageView->setMaskLabel(numOnly.toInt());
      if ( m_maskIndexBox && m_maskIndexBox->currentIndex() == m_maskIndexBox->count() - 1 )
        extendMaskComboBox();
    });
    connect(m_imageView, &ImageView::maskLoaded, this, &MainWindow::populateMaskComboBox);
    connect(applyClassImageItem, &QComboBox::currentTextChanged, this, [this,maskIndexBox](const QString& text){
      QString maskClassName = maskIndexBox->currentText();
      if ( text.startsWith("Ignore") ) {
         m_imageView->setMaskCutTool(maskClassName,ImageView::MaskCutTool::Ignore);
      } else if ( text.startsWith("Mask") ) { 
         m_imageView->setMaskCutTool(maskClassName,ImageView::MaskCutTool::Mask);
      } else if ( text.startsWith("Copy") ) { 
         m_imageView->setMaskCutTool(maskClassName,ImageView::MaskCutTool::Copy);
      } else if ( text.startsWith("Inpainting") ) { 
         m_imageView->setMaskCutTool(maskClassName,ImageView::MaskCutTool::Inpainting);
      } else {
         m_imageView->setMaskCutTool(maskClassName,ImageView::MaskCutTool::OnlyMask);
      }
    });
    m_maskToolbar->addWidget(applyClassImageItem);
    m_maskToolbar->addWidget(QWidgetUtils::getSeparatorLine());
    m_maskToolbar->addAction(m_paintMaskImageAction);
    m_maskToolbar->addAction(m_eraseMaskImageAction);
    QLabel* maskBrushLabel = new QLabel(" Brush size:");
    m_maskToolbar->addWidget(maskBrushLabel);
    QSpinBox* maskBrushSpin = new QSpinBox();
    maskBrushSpin->setFocusPolicy(Qt::ClickFocus);
    maskBrushSpin->setRange(1,50);
    maskBrushSpin->setValue(5);
    maskBrushSpin->setToolTip("<b>Brush size</b><br>Radius of the mask paint brush in pixels (1–50).");
    m_maskToolbar->addWidget(maskBrushSpin);
    connect(maskBrushSpin, QOverload<int>::of(&QSpinBox::valueChanged), m_imageView, &ImageView::setMaskBrushRadius);
    QLabel *maskOpacityLabel = new QLabel("Opacity", this);
    m_maskToolbar->addWidget(maskOpacityLabel);
    QSlider *maskOpacitySlider = new QSlider(Qt::Horizontal, this);
    maskOpacitySlider->setRange(0,100);
    maskOpacitySlider->setValue(40);
    maskOpacitySlider->setFixedWidth(100);
    maskOpacitySlider->setToolTip("<b>Mask opacity</b><br>Transparency of the mask overlay on the image (0 = invisible, 100 = fully opaque). Does not affect the saved mask data.");
    connect(maskOpacitySlider, &QSlider::valueChanged, this, [&](int v){
       m_imageView->setMaskOpacity(v/100.0); // m_maskItem->setOpacityFactor(v / 100.0);
    });
    m_maskToolbar->addWidget(maskOpacitySlider);
    m_maskToolbar->setVisible(false);

    // ============================================================
    // create inpainting toolbar
    // ============================================================
    m_inpaintingToolbar = addToolBar(tr("Inpainting"));

    m_inpaintPaintAction = new QAction(tr("Brush"), m_inpaintingToolbar);
    m_inpaintPaintAction->setCheckable(true);
    m_inpaintPaintAction->setToolTip("<b>Brush</b><br>Paint the region to be inpainted.");
    m_inpaintingToolbar->addAction(m_inpaintPaintAction);

    m_inpaintEraseAction = new QAction(tr("Eraser"), m_inpaintingToolbar);
    m_inpaintEraseAction->setCheckable(true);
    m_inpaintEraseAction->setToolTip("<b>Eraser</b><br>Erase parts of the painted inpainting region.");
    m_inpaintingToolbar->addAction(m_inpaintEraseAction);

    connect(m_inpaintPaintAction, &QAction::toggled, this, [this](bool on) {
        if ( on ) m_inpaintEraseAction->setChecked(false);
        m_imageView->setMaskTool(on ? ImageView::MaskPaint : ImageView::None);
    });
    connect(m_inpaintEraseAction, &QAction::toggled, this, [this](bool on) {
        if ( on ) m_inpaintPaintAction->setChecked(false);
        m_imageView->setMaskTool(on ? ImageView::MaskErase : ImageView::None);
    });

    // Reset brush/eraser when leaving inpainting mode or after a successful run
    auto resetInpaintBrush = [this](){
        m_inpaintPaintAction->setChecked(false);
        m_inpaintEraseAction->setChecked(false);
    };
    connect(m_inpaintingControlAction, &QAction::toggled, this, [=](bool on){
        if ( !on ) resetInpaintBrush();
    });
    connect(m_imageView, &ImageView::inpaintingCompleted, this, resetInpaintBrush);

    QLabel* inpaintBrushLabel = new QLabel(" Brush size:");
    m_inpaintingToolbar->addWidget(inpaintBrushLabel);
    QSpinBox* inpaintBrushSpin = new QSpinBox();
    inpaintBrushSpin->setFocusPolicy(Qt::ClickFocus);
    inpaintBrushSpin->setRange(1, 200);
    inpaintBrushSpin->setValue(5);
    inpaintBrushSpin->setToolTip("<b>Brush size</b><br>Radius of the inpainting brush in pixels (1–200).");
    m_inpaintingToolbar->addWidget(inpaintBrushSpin);
    connect(inpaintBrushSpin, QOverload<int>::of(&QSpinBox::valueChanged),
            m_imageView, &ImageView::setMaskBrushRadius);

    m_inpaintingToolbar->addWidget(QWidgetUtils::getSeparatorLine());

    // ── Model combobox ────────────────────────────────────────────────────────
    m_inpaintingToolbar->addWidget(new QLabel(tr(" Model:")));
    m_inpaintModelCombo = new QComboBox();
    m_inpaintModelCombo->addItem(tr("Classic (PatchMatch)"), 0);
    const bool lamaOkTb = LaMaInpainting::isAvailable();
    if ( lamaOkTb ) {
        m_inpaintModelCombo->addItem(tr("LaMa (AI)"), 1);
    } else {
        m_inpaintModelCombo->addItem(tr("LaMa (not available)"), 1);
        auto* sm = qobject_cast<QStandardItemModel*>(m_inpaintModelCombo->model());
        if ( sm ) sm->item(1)->setEnabled(false);
    }
    m_inpaintModelCombo->setFocusPolicy(Qt::NoFocus);
    m_inpaintModelCombo->setToolTip(tr("<b>Inpainting model</b><br>"
        "Classic: PatchMatch algorithm.<br>"
        "LaMa: AI-based inpainting for large regions."));
    m_inpaintingToolbar->addWidget(m_inpaintModelCombo);
    connect(m_inpaintModelCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            m_imageView, &ImageView::setInpaintModel);
    if ( lamaOkTb )
        m_inpaintModelCombo->setCurrentIndex(1); // fires signal → setInpaintModel(1)

    // ── Options button ────────────────────────────────────────────────────────
    QPushButton* inpaintOptionsBtn = new QPushButton(tr("Options"), this);
    inpaintOptionsBtn->setFocusPolicy(Qt::NoFocus);
    inpaintOptionsBtn->setToolTip(tr("<b>Options</b><br>Configure model-specific inpainting parameters."));
    m_inpaintingToolbar->addWidget(inpaintOptionsBtn);
    connect(inpaintOptionsBtn, &QPushButton::clicked, m_imageView, &ImageView::showInpaintOptions);

    // ── Run button ────────────────────────────────────────────────────────────
    QPushButton* inpaintRunBtn = new QPushButton(tr("Run"), this);
    inpaintRunBtn->setFocusPolicy(Qt::NoFocus);
    inpaintRunBtn->setToolTip(tr("<b>Run inpainting</b><br>"
        "Fill the painted region using the selected model. "
        "The result is placed on a new layer."));
    m_inpaintingToolbar->addWidget(inpaintRunBtn);
    connect(inpaintRunBtn, &QPushButton::clicked, m_imageView, &ImageView::applyInpaintingDirect);

    m_inpaintingToolbar->setVisible(false);

    // ============================================================
    // create lasso toolbar
    // ============================================================
    m_lassoToolbar = addToolBar(tr("Lasso"));
    m_lassoToolbar->addAction(m_lassoAction);
    // --- layer mask threshold ---
    QLabel* layerMaskThresholdLabel = new QLabel(" Image threshold:");
    m_lassoToolbar->addWidget(layerMaskThresholdLabel);
    QSpinBox* layerMaskThresholdSpin = new QSpinBox();
    layerMaskThresholdSpin->setFocusPolicy(Qt::ClickFocus);
    layerMaskThresholdSpin->setRange(0,255);
    layerMaskThresholdSpin->setValue(0);
    layerMaskThresholdSpin->setToolTip(
        "<b>Image threshold</b><br>"
        "Pixels below this grey value (0–255) are treated as transparent when the lasso cut is applied. "
        "Set to 0 to disable thresholding and keep all pixels.");
    m_lassoToolbar->addWidget(layerMaskThresholdSpin);
    // --- Mask image ---
    QComboBox* applyMaskImageItem = new QComboBox();
    applyMaskImageItem->addItems({"Ignore mask","Mask labels","Only mask labels","Copy where mask"});
    applyMaskImageItem->setToolTip(
        "<b>Mask cut mode</b><br>"
        "Controls how the class mask interacts with the lasso cut:<br>"
        "<b>Ignore mask</b> — cut the selected region without considering the mask<br>"
        "<b>Mask labels</b> — masked pixels are made transparent in the resulting layer<br>"
        "<b>Only mask labels</b> — only pixels that are masked are included in the layer<br>"
        "<b>Copy where mask</b> — copy image pixels wherever the mask is painted");
    connect(applyMaskImageItem, &QComboBox::currentTextChanged, this, [this](const QString& text){
      // std::cout << "applyMaskImageItem(): " << text.toStdString() << std::endl;
      QString name = "Label 0";
      if ( text.startsWith("Ignore") ) {
         m_imageView->setMaskCutTool(name,ImageView::MaskCutTool::Ignore);
      } else if ( text.startsWith("Mask") ) { 
         m_imageView->setMaskCutTool(name,ImageView::MaskCutTool::Mask);
      } else if ( text.startsWith("Copy") ) { 
         m_imageView->setMaskCutTool(name,ImageView::MaskCutTool::Copy);
      } else {
         m_imageView->setMaskCutTool(name,ImageView::MaskCutTool::OnlyMask);
      }
    });
    m_lassoToolbar->addWidget(applyMaskImageItem);
      
    // --- Finalize ---
    m_lassoToolbar->setVisible(false);
    
    // ============================================================
    // create polygon toolbar
    // ============================================================
    m_polygonToolbar = addToolBar(tr("Polygon"));
    m_polygonToolbar->installEventFilter(this);
    // App-level filter so Tab always reaches ImageView::keyPressEvent for layer
    // cycling, regardless of which widget currently holds keyboard focus.
    qApp->installEventFilter(this);
    m_polygonToolbar->setVisible(false);
    
    // --- Polygon selection stuff ---
    QLabel* polygonColorLabel = new QLabel("  Index:");
    m_polygonToolbar->addWidget(polygonColorLabel);
    m_polygonIndexBox = buildDefaultColorComboBox("Polygon", 10);
    m_polygonIndexBox->setToolTip(
        "<b>Polygon index</b><br>"
        "Select which polygon to work on. Each polygon has its own colour and index. "
        "Switching the index lets you create and edit multiple independent polygons on the same image.");
    {
        QFontMetrics fm(m_polygonIndexBox->font());
        const int w = m_polygonIndexBox->iconSize().width() + 6
                    + fm.horizontalAdvance("Polygon 999") + 4
                    + m_polygonIndexBox->style()->pixelMetric(
                          QStyle::PM_MenuButtonIndicator, nullptr, m_polygonIndexBox)
                    + 8;
        m_polygonIndexBox->setMinimumWidth(w);
    }
    connect(m_polygonIndexBox, &QComboBox::currentTextChanged, this, [this](const QString& text){
      qCDebug(logEditor) << "MainWindow::createToolbars(): New polygon index name =" << text;
      QString numOnly;
      for( auto c : text ) {
       if( c.isDigit() ) numOnly.append(c);
      }
      m_imageView->setPolygonIndex(numOnly.toInt(),true);
    });
    m_polygonToolbar->addWidget(m_polygonIndexBox);
    
    m_polygonToolbar->addAction(m_polygonAction);
    
    QLabel* polygonOperationLabel = new QLabel(" Operation mode:");
    m_polygonToolbar->addWidget(polygonOperationLabel);
    m_polygonOperationItem = new QComboBox();
    m_polygonOperationItem->setPlaceholderText("Select operation mode");
    m_polygonOperationItem->setCurrentIndex(-1);
    m_polygonOperationItem->addItems({"Select","Move polygon point","Add new polygon point","Delete polygon point","Translate polygon","Smooth polygon","Reduce polygon","Delete polygon","Information"});
    m_polygonOperationItem->setEnabled(false);
    m_polygonOperationItem->setToolTip(
        "<b>Polygon operation</b><br>"
        "Choose what clicking on the polygon does:<br>"
        "<b>Select</b> — select the polygon or a point<br>"
        "<b>Move polygon point</b> — drag an existing vertex<br>"
        "<b>Add new polygon point</b> — insert a vertex by clicking on an edge<br>"
        "<b>Delete polygon point</b> — remove a vertex by clicking it<br>"
        "<b>Translate polygon</b> — move the entire polygon<br>"
        "<b>Smooth polygon</b> — apply smoothing to reduce jagged edges<br>"
        "<b>Reduce polygon</b> — simplify by reducing the number of vertices<br>"
        "<b>Delete polygon</b> — remove the entire polygon<br>"
        "<b>Information</b> — show statistics about the polygon");
    m_polygonToolbar->addWidget(m_polygonOperationItem);
    connect(m_polygonOperationItem, &QComboBox::currentTextChanged, this, [this](const QString& text){
      LayerItem::OperationMode polygonOperationMode = LayerItem::OperationMode::Select;
      if ( text.startsWith("Move") ) polygonOperationMode = LayerItem::OperationMode::MovePoint;
      else if ( text.startsWith("Add") ) polygonOperationMode = LayerItem::OperationMode::AddPoint;
      else if ( text.startsWith("Delete polygon point") ) polygonOperationMode = LayerItem::OperationMode::DeletePoint;
      else if ( text.startsWith("Translate") ) polygonOperationMode = LayerItem::OperationMode::TranslatePolygon;
      else if ( text.startsWith("Smooth") ) polygonOperationMode = LayerItem::OperationMode::SmoothPolygon;
      else if ( text.startsWith("Reduce") ) polygonOperationMode = LayerItem::OperationMode::ReducePolygon;
      else if ( text.startsWith("Delete") ) polygonOperationMode = LayerItem::OperationMode::DeletePolygon;
      else if ( text.startsWith("Info") ) {
        polygonOperationMode = LayerItem::OperationMode::Info;
        showMessage(tr("Double-click the polygon to display its measurements."));
      }
      m_imageView->setPolygonOperationMode(polygonOperationMode);
    });
    
    QAction *polygonUndoAction = new QAction(tr("Undo"), this);
    polygonUndoAction->setToolTip(
        "<b>Undo</b><br>"
        "Remove the last placed polygon vertex or reverse the last polygon edit.");
    connect(polygonUndoAction, &QAction::triggered, m_imageView, &ImageView::undoPolygonOperation);
    m_polygonToolbar->addAction(polygonUndoAction);

    QAction *polygonRedoAction = new QAction(tr("Redo"), this);
    polygonRedoAction->setToolTip(
        "<b>Redo</b><br>"
        "Reapply the last undone polygon vertex or edit.");
    connect(polygonRedoAction, &QAction::triggered, m_imageView, &ImageView::redoPolygonOperation);
    m_polygonToolbar->addAction(polygonRedoAction);

    connect(m_imageView, &ImageView::polygonLayerStateChanged, this, [this](bool hasPolygon, bool hasLayer){
        if ( m_polygonAction ) {
            if (hasLayer) {
                m_polygonAction->setText(tr("Update layer from polygon"));
            } else if (hasPolygon) {
                m_polygonAction->setText(tr("Create new layer from polygon"));
            } else {
                m_polygonAction->setText(tr("Create new polygon"));
            }
            m_polygonAction->setEnabled(!hasLayer);
        }
        if ( hasLayer )
            extendPolygonComboBox();
    });
    connect(m_imageView, &ImageView::polygonNeedsUpdate, this, [this](bool needsUpdate){
        if ( m_polygonAction ) {
            if (m_polygonAction->text() == tr("Update layer from polygon"))
                m_polygonAction->setEnabled(needsUpdate);
        }
        if ( needsUpdate ) {
            const int cutLayerId = m_imageView->getActiveCutLayerId();
            // Collect rows (stack index + 1) of every command that represents the current
            // cut-layer state: LassoCutCommand (first cut) and UpdatePolygonLayerCommand (updates).
            // Row 0 in QUndoView is the initial-state sentinel, so row = stack_index + 1.
            QSet<int> warningRows;
            // Always highlight the EditablePolygonCommand row itself
            const int polyRow = m_imageView->getActivePolygonCmdStackIndex();
            if ( polyRow >= 0 ) warningRows.insert(polyRow + 1);
            // Highlight LassoCutCommand and UpdatePolygonLayerCommand for the cut layer
            if ( cutLayerId >= 0 ) {
                const QUndoStack* stack = m_imageView->undoStack();
                for ( int i = 0; i < stack->count(); ++i ) {
                    const auto* cmd = dynamic_cast<const AbstractCommand*>(stack->command(i));
                    if ( !cmd ) continue;
                    if ( cmd->layer() && cmd->layer()->id() == cutLayerId )
                        warningRows.insert(i + 1);
                }
            }
            m_undoViewDelegate->setWarningRows(warningRows);
        } else {
            m_undoViewDelegate->clearWarningRows();
        }
        if ( m_undoView ) m_undoView->viewport()->update();
    });

    updateImageDependentActions();
  }
}

void MainWindow::showMessage( const QString& message, int msgType )
{
  qCDebug(logEditor) << "MainWindow::showMessage(): message =" << message;
  {
    MessageConsole::recordStatus(message, msgType == 1);
    if ( m_messageLabel != nullptr ) {
      if ( msgType == 1 ) {
        m_messageLabel->setStyleSheet("QLabel { color : red; font-weight: bold; }");
        m_messageLabel->setText(QString("ERROR: %1").arg(message));
      } else {
        m_messageLabel->setStyleSheet("QLabel { color : yellow; font-weight: normal; }");
        m_messageLabel->setText(message);
      }
      m_messageLabel->repaint();
      // QTimer::singleShot(5000, m_messageLabel, &QLabel::clear);
    }
  }
}

void MainWindow::createStatusbar(bool debugMessages, bool verboseMessages)
{
  qCDebug(logEditor) << "MainWindow::createStatusbar(): Processing...";
  {
    m_messageLabel = new QLabel("Ready", this);
    m_messageLabel->setFrameStyle(QFrame::NoFrame);
    m_messageLabel->setMinimumWidth(200);
    m_messageLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    statusBar()->insertWidget(0, m_messageLabel, 1);

    auto* console = new MessageConsole(debugMessages, verboseMessages, this);
    m_messageConsoleDock = console;
    setCorner(Qt::BottomLeftCorner, Qt::BottomDockWidgetArea);
    setCorner(Qt::BottomRightCorner, Qt::BottomDockWidgetArea);
    addDockWidget(Qt::BottomDockWidgetArea, console);
    console->hide();

    auto* warnings = new QToolButton(statusBar());
    warnings->setObjectName("MessageConsoleButton");
    warnings->setIcon(style()->standardIcon(QStyle::SP_MessageBoxWarning));
    warnings->setText(QStringLiteral("0"));
    warnings->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    warnings->setAccessibleName(tr("Warnings and diagnostics"));
    warnings->setToolTip(tr("Show or hide warnings and diagnostics"));
    warnings->setCheckable(true);
    statusBar()->insertWidget(0, warnings);
    warnings->hide();
    connect(warnings, &QToolButton::clicked, console, [console, warnings] {
        console->toggleFromStatusBar();
        warnings->setChecked(console->isVisible());
    });
    connect(console, &QDockWidget::visibilityChanged, warnings, &QToolButton::setChecked);
    connect(console, &MessageConsole::warningCountChanged, warnings, [warnings](int count) {
        warnings->setText(QString::number(count));
        warnings->setVisible(count > 0);
    });

    m_statusScaleLabel  = new QLabel(this);
    m_statusPosLabel    = new QLabel(this);
    m_statusColorSwatch = new QLabel(this);
    m_statusColorSwatch->setFixedSize(24, 24);
    m_statusColorText   = new QLabel(this);

    statusBar()->addPermanentWidget(m_statusScaleLabel);
    statusBar()->addPermanentWidget(m_statusPosLabel);
    statusBar()->addPermanentWidget(m_statusColorText);
    statusBar()->addPermanentWidget(m_statusColorSwatch);

    connect(m_imageView, &ImageView::scaleChanged, this, [this](double scale){
        m_statusScaleLabel->setText(QString("Scale: %1×").arg(scale, 0, 'f', 2));
    });

    connect(m_imageView, &ImageView::cursorPositionChanged, this, [this](int x, int y){
        m_statusPosLabel->setText(QString("|  Pos: %1, %2").arg(x).arg(y));
    });

    connect(m_imageView, &ImageView::cursorColorChanged, this, [this](const QColor& c){
        QPixmap pix(24, 24);
        pix.fill(c);
        m_statusColorSwatch->setPixmap(pix);
        m_statusColorText->setText(QString("|  Color: R:%1 G:%2 B:%3").arg(c.red()).arg(c.green()).arg(c.blue()));
        m_statusColorSwatch->setToolTip(QString("R:%1 G:%2 B:%3 A:%4")
                                        .arg(c.red()).arg(c.green()).arg(c.blue()).arg(c.alpha()));
    });

#ifdef HASTIFF
    connect(m_bigTiffViewer, &BigTiffViewer::scaleChanged, this, [this](double scale){
        m_statusScaleLabel->setText(QString("Scale: %1×").arg(scale, 0, 'f', 4));
    });
    connect(m_bigTiffViewer, &BigTiffViewer::cursorPositionChanged, this, [this](int x, int y){
        m_statusPosLabel->setText(QString("|  Pos: %1, %2").arg(x).arg(y));
    });
    connect(m_bigTiffViewer, &BigTiffViewer::cursorColorChanged, this, [this](const QColor& c){
        QPixmap pix(24, 24);
        pix.fill(c);
        m_statusColorSwatch->setPixmap(pix);
        m_statusColorText->setText(QString("|  Color: R:%1 G:%2 B:%3").arg(c.red()).arg(c.green()).arg(c.blue()));
        m_statusColorSwatch->setToolTip(QString("R:%1 G:%2 B:%3 A:%4")
                                        .arg(c.red()).arg(c.green()).arg(c.blue()).arg(c.alpha()));
    });
    connect(m_bigTiffViewer, &BigTiffViewer::viewportChanged, this, [this](const QRectF& vis, const QRectF& full) {
        if ( m_overviewWidget && m_overviewDock && m_overviewDock->isVisible() )
            m_overviewWidget->setVisibleRect(vis, full);
    });
#endif
  }
}

/* =================== Misc =================== */

void MainWindow::updateLayerOperationParameter( const QString &aCaller, const QString &layerName, int mode, double value1, double value2 )
{
  qCDebug(logEditor) << "MainWindow::updateLayerOperationParameter(" << aCaller << "): layerName =" << layerName << ", layerOpMode =" << LayerItem::operationModeName(mode) 
                 << ", mainOpMode =" << mainOperationModeName(m_operationMode) << ", value =" << value1;
  {
    if ( m_operationMode == MainOperationMode::ImageLayer ) {
     if ( mode == LayerItem::OperationMode::Rotate ) {
      m_rotationLayerAngleSpin->blockSignals(true);
      m_rotationLayerAngleSpin->setValue(value1);
      m_rotationLayerAngleSpin->blockSignals(false);
     } else if ( mode == LayerItem::OperationMode::Translate ) {
      m_translateXLayerSpin->blockSignals(true);
      m_translateXLayerSpin->setValue(value1);
      m_translateXLayerSpin->blockSignals(false);
      m_translateYLayerSpin->blockSignals(true);
      m_translateYLayerSpin->setValue(value2);
      m_translateYLayerSpin->blockSignals(false);
     } else if ( mode == LayerItem::OperationMode::Scale ) {
      m_scaleXLayerSpin->blockSignals(true);
      m_scaleXLayerSpin->setValue(value1);
      m_scaleXLayerSpin->blockSignals(false);
      m_scaleYLayerSpin->blockSignals(true);
      m_scaleYLayerSpin->setValue(value2);
      m_scaleYLayerSpin->blockSignals(false);
     } else if ( mode == LayerItem::OperationMode::Flip ) {
      m_mirrorDirectionCombo->setCurrentIndex(0);
     } else if ( mode == LayerItem::OperationMode::Flop ) {
      m_mirrorDirectionCombo->setCurrentIndex(1);
     }
    }
  }
}

double MainWindow::getLayerOperationParameter( int mode )
{
  if ( mode == LayerItem::OperationMode::Rotate ) {
    return  m_rotationLayerAngleSpin->value();
  } else if ( mode == LayerItem::OperationMode::Flip ) {
    return m_mirrorDirectionCombo->currentIndex() == 1 ? +1 : -1;
  }
  return 0.0;
}

void MainWindow::showConfig()
{
  qCDebug(logEditor) << "MainWindow::showConfig(): Processing...";
  const EditorStyle& style = EditorStyle::instance();
  const bool overviewWasEnabled = style.showOverviewMap();
  const bool histogramWasEnabled = style.showHistogram();
  ConfigDialog dlg(this);
  // Live preview of brightness/contrast changes while the dialog is open.
  connect(&dlg, &ConfigDialog::cursorChanged, this, [](int size, const QColor& fill, const QColor& border) {
      QApplication::restoreOverrideCursor();
      setEnlargedStandardCursor(size, fill, border);
  });
  connect(&dlg, &ConfigDialog::displayAdjustmentChanged, this, [this](int b, int c) {
      m_imageView->setBrightness(b);
      m_imageView->setContrast(c);
#ifdef HASTIFF
      m_bigTiffViewer->setBrightness(b);
      m_bigTiffViewer->setContrast(c);
#endif
#ifdef HASHDF5
      m_hdf5Viewer->setBrightness(b);
      m_hdf5Viewer->setContrast(c);
#endif
      scheduleOverviewRefresh();
  });
  dlg.exec();
  // Re-apply cursor — size or color may have changed in the dialog.
  {
      const EditorStyle& s = EditorStyle::instance();
      QApplication::restoreOverrideCursor();
      setEnlargedStandardCursor(s.cursorSize(), s.cursorFillColor(), s.cursorBorderColor());
  }
  // Re-check LaMa availability — model path may have changed in the config dialog.
  if ( m_inpaintModelCombo ) {
      auto* sm = qobject_cast<QStandardItemModel*>(m_inpaintModelCombo->model());
      if ( sm && sm->rowCount() > 1 ) {
          const bool lamaOk = LaMaInpainting::isAvailable();
          QStandardItem* lamaItem = sm->item(1);
          lamaItem->setText(lamaOk ? tr("LaMa (AI)") : tr("LaMa (not available)"));
          lamaItem->setEnabled(lamaOk);
          if ( !lamaOk && m_inpaintModelCombo->currentIndex() == 1 )
              m_inpaintModelCombo->setCurrentIndex(0);
      }
  }
  // Apply changed dock preferences without overwriting manual visibility choices.
  if (m_layerDock->isVisible()) {
      if (m_overviewDock && style.showOverviewMap() != overviewWasEnabled)
          m_overviewDock->setVisible(style.showOverviewMap());
      if (m_histogramDock && style.showHistogram() != histogramWasEnabled)
          m_histogramDock->setVisible(style.showHistogram());
  }
  // Apply final brightness/contrast to all viewers in case live preview was not in sync.
  {
      const int b = EditorStyle::instance().brightness();
      const int c = EditorStyle::instance().contrast();
      m_imageView->setBrightness(b);
      m_imageView->setContrast(c);
#ifdef HASTIFF
      m_bigTiffViewer->setBrightness(b);
      m_bigTiffViewer->setContrast(c);
#endif
#ifdef HASHDF5
      m_hdf5Viewer->setBrightness(b);
      m_hdf5Viewer->setContrast(c);
#endif
      scheduleOverviewRefresh();
  }
  // Update rotation spin box step size if it changed.
  if ( m_rotationLayerAngleSpin )
      m_rotationLayerAngleSpin->setSingleStep(EditorStyle::instance().rotationSingleStep());
  // Refresh all cage control points and overlay items so size/colour changes take effect immediately.
  if ( m_imageView && m_imageView->getScene() ) {
    for ( QGraphicsItem* item : m_imageView->getScene()->items() ) {
      if ( auto* cp = dynamic_cast<CageControlPointItem*>(item) )
        cp->refreshStyle();
      else if ( auto* ov = dynamic_cast<CageOverlayItem*>(item) )
        ov->update();
      else if ( auto* ep = dynamic_cast<EditablePolygonItem*>(item) )
        ep->refreshStyle();
    }
  }
}

void MainWindow::editLayer(Layer* layer)
{
  if (m_centralStack->currentIndex() == 1 && m_layerEditorView->isModified()) {
    QMessageBox dlg(this);
    dlg.setWindowTitle(tr("Layer Editor"));
    dlg.setText(tr("The layer currently in the workflow has not yet been updated. "
                   "Any edits made will be lost when switching layers if an update has not been "
                   "carried out beforehand. Should an update be carried out now?"));
    dlg.setIcon(QMessageBox::Warning);
    auto* yesBtn    = dlg.addButton(tr("Yes"),         QMessageBox::NoRole);
    auto* skipBtn   = dlg.addButton(tr("Skip update"), QMessageBox::NoRole);
    auto* cancelBtn = dlg.addButton(tr("Cancel"),      QMessageBox::NoRole);
    dlg.setDefaultButton(cancelBtn);
    dlg.exec();
    if (dlg.clickedButton() == cancelBtn) return;
    if (dlg.clickedButton() == yesBtn)
        onLayerUpdateRequested(m_layerEditorView->layerImage());
  }

  m_editingLayer = layer;

  QImage layerImg;
  if (layer->m_item) {
      if (auto* li = dynamic_cast<LayerItem*>(layer->m_item))
          layerImg = li->image();
      else if (auto* pi = dynamic_cast<QGraphicsPixmapItem*>(layer->m_item))
          layerImg = pi->pixmap().toImage();
  }
  if (layerImg.isNull())
      layerImg = layer->image();

  const QImage mainImg = m_layerItem ? m_layerItem->image() : QImage();
  const QPoint origin  = layer->m_item ? layer->m_item->pos().toPoint() : QPoint();
  const bool preserveMode = (m_centralStack->currentIndex() == 1);
  m_layerEditorBaseline = layerImg;
  m_layerEditorView->setImages(layerImg, mainImg, origin, preserveMode, layer->m_name);
  m_centralStack->setCurrentIndex(1);
}

void MainWindow::onLayerUpdateRequested(const QImage& modifiedImage)
{
  if (!m_editingLayer || !m_editingLayer->m_item) return;
  auto* li = dynamic_cast<LayerItem*>(m_editingLayer->m_item);
  if (!li) return;

  if (auto* command = LayerMaskEditCommand::create(li, m_layerEditorBaseline, modifiedImage)) {
      m_imageView->undoStack()->push(command);
      scheduleOverviewRefresh();
  }
  m_layerEditorBaseline = modifiedImage;
}

void MainWindow::setLayerOperationMode( int mode, bool updateMode ) 
{
  qCDebug(logEditor) << "MainWindow::setLayerOperationMode(): layerOpMode =" << LayerItem::operationModeName(mode) << ", mainOpMode =" 
                  << mainOperationModeName(m_operationMode) << ", update =" << updateMode;
  {
    if ( m_operationMode != MainOperationMode::ImageLayer ) 
      return;
    if ( updateMode == false ) { 
      m_transformLayerItem->blockSignals(true);
      hideAllLayerToolbars();
    }
    switch ( mode ) {
      case LayerItem::OperationMode::Translate:   
         m_transformLayerItem->setCurrentIndex(0); 
         m_translateLayerToolbar->setVisible(true);
         break;
      case LayerItem::OperationMode::Rotate:      
         m_transformLayerItem->setCurrentIndex(1);  
         m_rotateLayerToolbar->setVisible(true);
         break;
      case LayerItem::OperationMode::Scale:       
         m_transformLayerItem->setCurrentIndex(2); 
         m_scaleLayerToolbar->setVisible(true); 
         break;
      case LayerItem::OperationMode::Flip:
      case LayerItem::OperationMode::Flop:       
         m_transformLayerItem->setCurrentIndex(3); 
         m_mirrorLayerToolbar->setVisible(true);
         break;
      case LayerItem::OperationMode::Perspective: 
         m_transformLayerItem->setCurrentIndex(4);  
         m_perspectiveLayerToolbar->setVisible(true);
         break;
      case LayerItem::OperationMode::CageWarp:    
         m_transformLayerItem->setCurrentIndex(5);  
         m_canvasWarpLayerToolbar->setVisible(true);
         break;
    }
    if ( updateMode == false ) { 
      m_transformLayerItem->blockSignals(false);
    }
  }
}

void MainWindow::setPolygonOperationMode( int mode ) 
{
  qCDebug(logEditor) << "MainWindow::setPolygonOperationMode(): mode =" << mode;
  {
    if ( mode == -1 ) {
     m_polygonAction->setText(tr("Create new polygon"));
     m_polygonAction->setEnabled(true);
    } else if ( mode == -2 ) {
     // In "Update layer from polygon" mode, enabling is deferred to polygonNeedsUpdate(true).
     if ( m_polygonAction->text() != tr("Update layer from polygon") )
         m_polygonAction->setEnabled(true);
    } else if ( mode == -3 ) {
     if ( m_polygonOperationItem ) m_polygonOperationItem->setEnabled(false);
    } else if ( mode == -4 ) {
     if ( m_polygonOperationItem ) m_polygonOperationItem->setEnabled(true);
    } else {
     m_polygonOperationItem->setCurrentIndex(mode-10);
    }
  }
}

void MainWindow::setPolygonActionText( const QString& text )
{
    if ( m_polygonAction )
        m_polygonAction->setText(text);
}

void MainWindow::onPolygonActionTriggered()
{
    if ( !m_polygonAction || !m_imageView ) return;
    const QString text = m_polygonAction->text();
    if ( text == tr("Create new polygon") ) {
        m_imageView->setPolygonEnabled(true);
        showMessage(tr("To draw a closed polygon click to place points. Press Escape to finish the shape."));
    } else if ( text == tr("End polygon drawing") ) {
        m_imageView->setPolygonEnabled(false);
    } else {
        m_imageView->createPolygonLayer();
    }
}

void MainWindow::setMainOperationMode( MainOperationMode mode )
{
  qCDebug(logEditor) << "MainWindow::setMainOperationMode(): mode =" << mode;
  {
    if ( mode == MainOperationMode::ImageLayer ) {
      m_layerControlAction->setChecked(true);
    } else if ( mode == MainOperationMode::FreeSelection ) {
      m_lassoAction->blockSignals(true);
      m_lassoAction->setChecked(!m_lassoAction->isChecked());
      m_lassoAction->blockSignals(false);
    } else if ( mode == MainOperationMode::CreatePolygon ) {
      m_polygonAction->blockSignals(true);
      m_polygonAction->setChecked(false);
      m_polygonAction->blockSignals(false);
      if ( m_polygonOperationItem ) m_polygonOperationItem->setEnabled(true);
    } else if ( mode == MainOperationMode::Polygon ) {
      m_polygonControlAction->setChecked(true);
    }
  }
}

int MainWindow::activePolygon( const QString& polygonName )
{
  qCDebug(logEditor) << "MainWindow::activePolygon(): polygonName =" << polygonName;
  {
   if ( polygonName.isEmpty() ) {
     return m_polygonIndexBox->currentText().section(' ',1).toInt();;
   }
   int index = m_polygonIndexBox->findText(polygonName);
   if ( index != -1 ) {
    m_polygonIndexBox->setCurrentIndex(index);
   } 
   return index;
  }
}

QString MainWindow::getSelectedLayerItemName() 
{ 
  return m_selectedLayerItemName; 
}

/* =================== Signal calls =================== */

void MainWindow::newLassoLayerCreated()
{
  m_lassoAction->setChecked(false);
  rebuildLayerList();
}

void MainWindow::ensurePolygonComboBoxCoversIndex( int targetIdx )
{
    if ( !m_polygonIndexBox ) return;
    const QVector<QColor> colors = defaultMaskColors();
    while ( m_polygonIndexBox->count() < targetIdx ) {
        const int nextIdx = m_polygonIndexBox->count() + 1;
        if ( nextIdx >= colors.size() ) break;
        const QColor& color = colors[nextIdx];
        QPixmap pix(24, 24);
        pix.fill(Qt::transparent);
        QPainter painter(&pix);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setBrush(color);
        painter.setPen(QPen(Qt::black, 1));
        painter.drawRoundedRect(2, 2, 20, 20, 4, 4);
        painter.end();
        m_polygonIndexBox->addItem(QIcon(pix), QString("Polygon %1").arg(nextIdx));
    }
    if ( targetIdx > 999 ) {
        QFontMetrics fm(m_polygonIndexBox->font());
        const int w = m_polygonIndexBox->iconSize().width() + 6
                    + fm.horizontalAdvance(QString("Polygon %1").arg(targetIdx)) + 4
                    + m_polygonIndexBox->style()->pixelMetric(
                          QStyle::PM_MenuButtonIndicator, nullptr, m_polygonIndexBox)
                    + 8;
        m_polygonIndexBox->setMinimumWidth(w);
    }
}

void MainWindow::extendPolygonComboBox()
{
    if ( !m_polygonIndexBox ) return;
    // Only extend when the just-completed polygon is the last entry in the box.
    const int completedIdx = activePolygon("");
    if ( completedIdx != m_polygonIndexBox->count() ) return;
    const QVector<QColor> colors = defaultMaskColors();
    if ( completedIdx + 1 >= colors.size() ) return;
    ensurePolygonComboBoxCoversIndex(completedIdx + 1);
}

void MainWindow::extendMaskComboBox()
{
    if ( !m_maskIndexBox ) return;
    const int nextIdx = m_maskIndexBox->count() + 1; // labels start at 1; count() == last label
    const QVector<QColor> colors = defaultMaskColors();
    if ( nextIdx >= colors.size() ) return;
    const QColor& color = colors[nextIdx];
    QPixmap pixmap(24, 24);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setBrush(color);
    painter.setPen(QPen(Qt::black, 1));
    painter.drawRoundedRect(2, 2, 20, 20, 4, 4);
    painter.end();
    m_maskIndexBox->addItem(QIcon(pixmap), QString("Label %1").arg(nextIdx));
}

void MainWindow::populateMaskComboBox(int numClasses)
{
    if ( !m_maskIndexBox ) return;
    const int n = qMax(1, numClasses);
    const QVector<QColor> colors = defaultMaskColors();
    m_maskIndexBox->clear();
    for ( int i = 1; i <= n && i < colors.size(); ++i ) {
        const QColor& color = colors[i];
        QPixmap pixmap(24, 24);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setBrush(color);
        painter.setPen(QPen(Qt::black, 1));
        painter.drawRoundedRect(2, 2, 20, 20, 4, 4);
        painter.end();
        m_maskIndexBox->addItem(QIcon(pixmap), QString("Label %1").arg(i));
    }
}

/* =================== View Helpers =================== */

void MainWindow::zoom1to1() { m_imageView->resetTransform(); m_imageView->updateLayerTransformModes(); }
void MainWindow::forcedUpdate() { m_imageView->forcedUpdate(); }

void MainWindow::fitToWindow() {
  if ( m_layerItem != nullptr ) {
     m_imageView->fitInView(m_layerItem,Qt::KeepAspectRatio);
     m_imageView->updateLayerTransformModes();
  }
}

/* =================== About Dialog =================== */

void MainWindow::showAboutDialog()
{
    AboutDialog dlg(this);
    dlg.exec();
}

/* =================== Update Checker =================== */

void MainWindow::triggerUpdateCheck(bool silent)
{
    m_silentUpdateCheck = silent;
    if ( !m_updater ) {
        m_updater = new Updater(QApplication::applicationVersion(), this);
        connect(m_updater, &Updater::updateAvailable, this,
                [this](const QString& ver, const QString& url){
            showUpdateAvailableDialog(ver, url);
        });
        connect(m_updater, &Updater::noUpdateAvailable, this, [this](){
            if ( !m_silentUpdateCheck ) {
                const QString ver   = QApplication::applicationVersion();
                const QString build = QString("%1 at %2").arg(__DATE__, __TIME__);
                QMessageBox::information(this, tr("Software up to date"),
                    tr("Your application (Version %1, Build %2) is up to date, "
                       "and no new updates are available.")
                    .arg(ver, build));
            }
        });
        connect(m_updater, &Updater::localVersionNewer, this,
                [this](const QString& localVer, const QString& githubVer){
            if ( !m_silentUpdateCheck ) {
                QMessageBox::warning(this, tr("GitHub repository outdated"),
                    tr("Your installed version (%1) is newer than the latest release "
                       "on GitHub (%2). The GitHub repository is not up to date and "
                       "requires an update.")
                    .arg(localVer, githubVer));
            }
        });
        connect(m_updater, &Updater::checkFailed, this, [this](const QString& err){
            if ( !m_silentUpdateCheck ) {
                QMessageBox::warning(this, tr("Update check failed"), err);
            }
        });
    }
    m_updater->checkForUpdates();
}

void MainWindow::showUpdateAvailableDialog(const QString& newVersion,
                                            const QString& releaseUrl)
{
    const QString installed = QApplication::applicationVersion();
    const QString text = tr("Program is outdated. Latest version in GitHub repository is %1, "
                            "installed version is %2.").arg(newVersion, installed);

    QMessageBox box(this);
    box.setWindowTitle(tr("Update available"));
    box.setIcon(QMessageBox::Information);
    box.setText(text);

    QPushButton* skipBtn   = box.addButton(tr("Skip"),   QMessageBox::RejectRole);
    QPushButton* updateBtn = box.addButton(tr("Update"), QMessageBox::AcceptRole);
    Q_UNUSED(skipBtn)

    box.exec();

    if ( box.clickedButton() == updateBtn )
        QDesktopServices::openUrl(QUrl(releaseUrl));
}
