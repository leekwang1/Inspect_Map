#pragma once

#include "inspection_map_workflow.h"
#include "lidar_preview.h"

#include <QHash>
#include <QSet>
#include <QStringList>
#include <QVTKOpenGLNativeWidget.h>
#include <vtkSmartPointer.h>

#include <functional>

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
    void setShowCloud(bool show);
    void setShowCameras(bool show);
    void setShowFrustum(bool show);
    void setShowImage(bool show);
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
    std::function<void(const QString &)> damagePicked;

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

    vtkSmartPointer<vtkGenericOpenGLRenderWindow> window_;
    vtkSmartPointer<vtkRenderer> renderer_;
    vtkSmartPointer<vtkPolyData> model_;
    vtkSmartPointer<vtkStaticCellLocator> modelLocator_;
    vtkSmartPointer<vtkActor> cloudActor_;
    vtkSmartPointer<vtkActor> imageOverlay_;
    vtkSmartPointer<vtkMatrix4x4> matrix_;
    QHash<QString, vtkSmartPointer<vtkPolyData>> modelParts_;
    QHash<QString, vtkSmartPointer<vtkActor>> damageActors_;
    QHash<vtkActor *, QString> actorIds_;
    QList<Camera> cameras_;
    ProjectionBatch batch_;
    QString modelRoot_, cloudPath_, registrationId_, selectedCameraId_, projectedImageId_;
    QString imageProjectionStatus_;
    QStringList visibleParts_;
    QSet<QString> visibleModelParts_;
    QSet<QString> selectedDamages_;
    QPoint pressPosition_;
    bool stale_ = false, showCloud_ = false, showCameras_ = false;
    bool showFrustum_ = false, showImage_ = false, wireframe_ = false, fitted_ = false;
    int imageOpacity_ = 75;
    int modelOpacity_ = 20;
};
