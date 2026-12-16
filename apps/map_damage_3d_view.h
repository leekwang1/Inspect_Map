#pragma once

#include "inspection_map_workflow.h"
#include "lidar_preview.h"

#include <QHash>
#include <QSet>
#include <QStringList>
#include <QVTKOpenGLNativeWidget.h>
#include <vtkSmartPointer.h>

#include <functional>
#include <memory>

class vtkActor;
class vtkGenericOpenGLRenderWindow;
class vtkMatrix4x4;
class vtkPolyData;
class vtkRenderer;
class vtkStaticCellLocator;

class MapDamage3DView : public QVTKOpenGLNativeWidget {
public:
    explicit MapDamage3DView(QWidget *parent = nullptr);

    bool load(const QString &projectDb, const QString &inspectionId, const QString &datasetId,
              const QString &modelRoot, const ProjectionBatch &batch, QString *error);
    void setParts(const QStringList &parts);
    QStringList modelPartIds() const;
    void setVisibleModelParts(const QSet<QString> &parts);
    void setSelectedDamages(const QSet<QString> &ids);
    void setExternalDamages(const QList<ProjectedDamage> &damages);
    void setShowExternalDamages(bool show);
    void setShowCloud(bool show);
    void setShowCameras(bool show);
    void setShowFrustum(bool show);
    void setShowImage(bool show);
    void setAllImages(bool all);
    void setSurfaceImageSelection(bool select);
    void setImageOpacity(int percent);
    void setModelOpacity(int percent);
    void setWireframe(bool wireframe);
    void setSelectedCamera(const QString &imageId);
    void fit();
    void focusDamage(const QString &id);
    bool stale() const { return stale_; }
    QStringList cameraNames() const;
    QStringList cameraIds() const;
    QString imageProjectionStatus() const { return imageProjectionStatus_; }
    bool allImagesReady() const { return allImagesReady_; }
    std::function<void(const QString &)> damagePicked;
    std::function<void(const QString &)> imageProjectionChanged;

protected:
    void mousePressEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;

private:
    struct Camera {
        QString id;
        QString name;
        PreviewCamera pose;
        QString imagePath;
        double fx = 0, fy = 0, cx = 0, cy = 0;
    };
    void renderScene(bool refit = false);
    void loadCloud();
    void prepareImageOverlay();
    void prepareAllImageOverlays();
    void buildNextOriginalImage(quint64 generation);
    void buildNextMosaicChunk(quint64 generation);
    struct MosaicJob;

    vtkSmartPointer<vtkGenericOpenGLRenderWindow> window_;
    vtkSmartPointer<vtkRenderer> renderer_;
    vtkSmartPointer<vtkPolyData> model_;
    vtkSmartPointer<vtkStaticCellLocator> modelLocator_;
    vtkSmartPointer<vtkActor> cloudActor_;
    vtkSmartPointer<vtkActor> imageOverlay_;
    QVector<vtkSmartPointer<vtkActor>> imageOverlays_;
    vtkSmartPointer<vtkMatrix4x4> matrix_;
    QHash<QString, vtkSmartPointer<vtkPolyData>> modelParts_;
    QHash<QString, vtkSmartPointer<vtkActor>> damageActors_;
    QHash<vtkActor *, QString> actorIds_;
    QList<ProjectedDamage> externalDamages_;
    QList<Camera> cameras_;
    ProjectionBatch batch_;
    QString modelRoot_, cloudPath_, registrationId_, selectedCameraId_, projectedImageId_;
    QString imageProjectionStatus_;
    QStringList visibleParts_;
    QSet<QString> visibleModelParts_;
    QSet<QString> selectedDamages_;
    QPoint pressPosition_;
    bool stale_ = false, showCloud_ = false, showCameras_ = false;
    bool showFrustum_ = false, showImage_ = false, allImages_ = false;
    bool surfaceImageSelection_ = false;
    bool allImagesReady_ = false;
    bool wireframe_ = false, fitted_ = false;
    bool showExternalDamages_ = false;
    std::shared_ptr<MosaicJob> mosaicJob_;
    quint64 imageGeneration_ = 0;
    int nextImageCamera_ = 0;
    int imageOpacity_ = 75;
    int modelOpacity_ = 20;
};
