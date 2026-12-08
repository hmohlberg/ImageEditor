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

#pragma once

#include "../core/Config.h"
#include "../core/IMainSystem.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QCheckBox>
#include <QComboBox>
#include <QMainWindow>
#include <QString>
#include <QUndoView>
#include <QListWidget>
#include <QSpinBox>
#include <QToolBar>
#include <QLabel>
#include <QIcon>
#include <QStackedWidget>

class ImageView;
class LayerEditorView;
class OverviewWidget;
#ifdef HASTIFF
class BigTiffViewer;
#endif
#ifdef HASHDF5
class Hdf5Viewer;
#endif
class LayerItem;
class Layer;
class DarkHistoryDelegate;
class HistogramWidget;

class MainWindow : public QMainWindow, public IMainSystem
{
    Q_OBJECT
    
 public:

    enum MainOperationMode { None, Paint, Mask, Inpainting, FreeSelection, Polygon, ImageLayer, CreateLasso, CreatePolygon };
    
    static QString mainOperationModeName( int mode );
                
    explicit MainWindow( const QJsonObject& options, QWidget* parent = nullptr );
    ~MainWindow();
                
    // --- ---
    void updateLayerList();
    
    // --- global setter and getter ---
    ImageView* getViewer() const { return m_imageView; }
    void setMainOperationMode( MainOperationMode = ImageLayer );
    MainOperationMode getOperationMode() const { return m_operationMode; }
    int activePolygon( const QString& polygonName );
    void setLayerOperationMode( int mode, bool updateMode = true );
    void setPolygonOperationMode( int mode );
    void setPolygonActionText( const QString& text );
    void setSelectedLayer( int caller, const QString &name, bool forcedEnabled = false );
    
    // --- override methods ---
    void updateLayerOperationParameter( const QString &aCaller, const QString &layerName, int mode, double value1, double value2 = 0.0 ) override;
    void showMessage( const QString& message, int msgType=0 ) override;
    double getLayerOperationParameter( int mode ) override;
    QString getSelectedLayerItemName() override;
    
 protected:

    void closeEvent( QCloseEvent *event ) override;
    bool eventFilter( QObject *obj, QEvent *event ) override;
    // bool focusNextPrevChild( bool next ) override;
    
 public slots:
    
    void selectLayerItem( const QString& itemName );

 private slots:

    void rebuildLayerList();
    void newLassoLayerCreated();
    void toggleLayerVisibility( QListWidgetItem* item );
    void layerItemClicked( QListWidgetItem* item );
    void onLayerItemClicked( QListWidgetItem* item );
    void showLayerContextMenu( const QPoint& pos );
    
    void deleteLayer();
    void duplicateLayer();
    void renameLayer();
    void mergeLayer();
    
    void zoom1to1();
    void fitToWindow();
    void openImage();
    void saveAsImage();
    void openHistory();
    bool saveHistory();
    void toggleDocks(bool show);
    void createMaskImage();
    void forcedUpdate();
    void showConfig();
    void editLayer(Layer* layer);
    void onLayerUpdateRequested(const QImage& modifiedImage);
#ifdef HASTIFF
    void openBigTiff(const QString& filePath);
#endif
#ifdef HASHDF5
    void openHdf5(const QString& filePath);
#endif
    void scheduleOverviewRefresh();

    void updateButtonState();
    void updateControlButtonState();
    void updatePolygonEnabledState( bool isToggled );
    void onPolygonActionTriggered();

 private:

    void setEditorToolbarsEnabled( bool enabled );
    void updateHistoryHighlight( int layerNumber );
    bool checkUnsavedData( bool isCloseProgram = true );
    bool loadImage( const QString&, bool askForNewLoad=false );
    void loadHistory( const QString& );
    bool saveProject( const QString&, const QString& name = {}, const QString& comment = {} );
    bool loadProject( const QString&, bool );
    
    void createDockWidgets();
    void createActions();
    void createToolbars();
    void createStatusbar(bool debugMessages, bool verboseMessages);
    void createIcons();
    
    void hideAllLayerToolbars();
    
    QComboBox* buildDefaultColorComboBox( const QString& name = "Label", int maxItems = -1 );
    void extendPolygonComboBox();
    void ensurePolygonComboBoxCoversIndex( int targetIdx );
    void extendMaskComboBox();
    void updateImageDependentActions();
    void populateMaskComboBox(int numClasses);
    
    ImageView*       m_imageView       = nullptr;
    LayerEditorView* m_layerEditorView = nullptr;
#ifdef HASTIFF
    BigTiffViewer*   m_bigTiffViewer   = nullptr;
#endif
#ifdef HASHDF5
    Hdf5Viewer*      m_hdf5Viewer      = nullptr;
#endif
    QStackedWidget*  m_centralStack    = nullptr;
    LayerItem*       m_layerItem       = nullptr;
    Layer*           m_editingLayer    = nullptr;
    QImage           m_layerEditorBaseline;
    
    QUndoView* m_undoView;
    DarkHistoryDelegate* m_undoViewDelegate;
    
    QDockWidget*    m_overviewDock   = nullptr;
    QDockWidget*    m_layerDock      = nullptr;
    QDockWidget*    m_historyDock    = nullptr;
    QDockWidget*    m_histogramDock  = nullptr;
    QList<QDockWidget*> m_docksToRestore;
    QDockWidget*    m_messageConsoleDock = nullptr;
    QListWidget*    m_layerList      = nullptr;
    OverviewWidget* m_overviewWidget = nullptr;
    HistogramWidget* m_histogramWidget = nullptr;
    
    QToolBar* m_controlToolbar = nullptr;
    QToolBar* m_editToolbar = nullptr;
    QToolBar* m_lassoToolbar = nullptr;
    QToolBar* m_layerToolbar = nullptr;
    QToolBar* m_maskToolbar = nullptr;
    QToolBar* m_inpaintingToolbar = nullptr;
    QComboBox* m_inpaintModelCombo = nullptr;
    QAction* m_inpaintPaintAction  = nullptr;
    QAction* m_inpaintEraseAction  = nullptr;
    QToolBar* m_polygonToolbar = nullptr;
    
    QToolBar* m_canvasWarpLayerToolbar = nullptr;
    QToolBar* m_rotateLayerToolbar = nullptr;
    QToolBar* m_scaleLayerToolbar = nullptr;
    QToolBar* m_mirrorLayerToolbar = nullptr;
    QToolBar* m_perspectiveLayerToolbar = nullptr;
    QToolBar* m_translateLayerToolbar = nullptr;
    
    MainOperationMode m_operationMode = Paint;
    
    QAction* m_quitAction = nullptr;
    QAction* m_saveHistoryAction = nullptr;
    QAction* m_openHistoryAction = nullptr;
    QAction* m_sortHistoryAction = nullptr;
    QAction* m_createMaskImageAction = nullptr;
    QAction* m_openMaskImageAction = nullptr;
    QAction* m_saveMaskImageAction = nullptr;
    QAction* m_paintMaskImageAction = nullptr;
    QAction* m_eraseMaskImageAction = nullptr;
    QAction* m_paintControlAction = nullptr;
    QAction* m_lassoControlAction = nullptr;
    QAction* m_maskControlAction = nullptr;
    QAction* m_inpaintingControlAction = nullptr;
    QAction* m_layerControlAction = nullptr;
    QAction* m_polygonControlAction = nullptr;
    QAction* m_polygonCreateLayerAction = nullptr;
    QAction* m_openAction = nullptr;
    QAction* m_saveAsAction = nullptr;
    QAction* m_cutAction = nullptr;
    QAction* m_pipetteAction = nullptr;
    QAction* m_zoom1to1Action = nullptr;
    QAction* m_fitAction = nullptr;
    QAction* m_crosshairAction = nullptr;
    QAction* m_undoAction = nullptr;
    QAction* m_redoAction = nullptr;
    QAction* m_rubberAction = nullptr;
    QAction* m_showDockWidgets = nullptr;
    QAction* m_lassoAction = nullptr;
    QAction* m_polygonAction = nullptr;
    QAction* m_configAction = nullptr;
    
    QLabel* m_messageLabel      = nullptr;
    QLabel* m_statusScaleLabel  = nullptr;
    QLabel* m_statusPosLabel    = nullptr;
    QLabel* m_statusColorText   = nullptr;
    QLabel* m_statusColorSwatch = nullptr;
    
    QComboBox* m_polygonIndexBox = nullptr;
    QComboBox* m_maskIndexBox    = nullptr;
    QComboBox* m_transformLayerItem = nullptr;
    QComboBox* m_polygonOperationItem = nullptr;
    QComboBox* m_selectLayerItem = nullptr;
    QComboBox* m_mirrorDirectionCombo = nullptr;

    QDoubleSpinBox* m_rotationLayerAngleSpin = nullptr;
    QDoubleSpinBox* m_scaleXLayerSpin = nullptr;
    QDoubleSpinBox* m_scaleYLayerSpin = nullptr;
    QDoubleSpinBox* m_translateXLayerSpin = nullptr;
    QDoubleSpinBox* m_translateYLayerSpin = nullptr;
    
    struct FileListEntry {
        QString title;
        QString imagePath;
        QString projectPath;
        QString comment;
    };

    QString m_selectedLayerItemName;
    QString m_mainImageName;
    QString m_projectFileName;
    QString m_saveJsonPath;
    QJsonArray m_saveHistory;
    QList<FileListEntry> m_fileList;
    QString m_currentDisplayName;
    int     m_lastOpenTabIndex = 0;
    int     m_lastHighlightedLayer = -1;
    int     m_lastHighlightUndoCount = -1;

    bool m_updatingLayerList = false;
    bool m_saveImageDataInProjectFile = false;
    bool m_silentUpdateCheck = false;

    class Updater* m_updater = nullptr;

    void triggerUpdateCheck(bool silent);
    void showAboutDialog();
    void showUpdateAvailableDialog(const QString& newVersion,
                                   const QString& releaseUrl);
};