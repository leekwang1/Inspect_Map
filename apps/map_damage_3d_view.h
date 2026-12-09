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

class MapDamage3DView : public QVTKOpenGLNativeWidget {
public:
    explicit MapDamage3DView(QWidget *parent = nullptr);

    bool load(const QString &projectDb, const QString &inspectionId, const QString &datasetId,
              const QString &modelRoot, const ProjectionBatch &batch, QString *error);
    void setParts(const QStringList &parts);
    void setSelectedDamages(const QSet<QString> &ids);
    void setShowCloud(bool show);
    void setShowCameras(bool show);
    void setShowFrustum(bool show);
    void setWireframe(bool wireframe);
    void setSelectedCamera(const QString &imageId);
    void fit();
    void focusDamage(const QString &id);
    bool stale() const { return stale_; }
    QStringList cameraNames() const;
    QStringList cameraIds() const;
    std::function<void(const QString &)> damagePicked;

protected:
    void mousePressEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;

private:
    struct Camera {
        QString id;
        QString name;
        PreviewCamera pose;
    };
    void renderScene(bool refit = false);
    void loadCloud();

    vtkSmartPointer<vtkGenericOpenGLRenderWindow> window_;
    vtkSmartPointer<vtkRenderer> renderer_;
    vtkSmartPointer<vtkPolyData> model_;
    vtkSmartPointer<vtkActor> cloudActor_;
    vtkSmartPointer<vtkMatrix4x4> matrix_;
    QHash<QString, vtkSmartPointer<vtkPolyData>> modelParts_;
    QHash<QString, vtkSmartPointer<vtkActor>> damageActors_;
    QHash<vtkActor *, QString> actorIds_;
    QList<Camera> cameras_;
    ProjectionBatch batch_;
    QString modelRoot_, cloudPath_, registrationId_, selectedCameraId_;
    QStringList visibleParts_;
    QSet<QString> selectedDamages_;
    QPoint pressPosition_;
    bool stale_ = false, showCloud_ = false, showCameras_ = false;
    bool showFrustum_ = false, wireframe_ = false, fitted_ = false;
};
