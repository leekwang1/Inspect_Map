#include "map_damage_3d_view.h"
#include "registration_engine.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMouseEvent>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <vtkActor.h>
#include <vtkCamera.h>
#include <vtkCellArray.h>
#include <vtkCellPicker.h>
#include <vtkGenericOpenGLRenderWindow.h>
#include <vtkLookupTable.h>
#include <vtkMatrix4x4.h>
#include <vtkNew.h>
#include <vtkPoints.h>
#include <vtkPointData.h>
#include <vtkPolyData.h>
#include <vtkPolyDataMapper.h>
#include <vtkProperty.h>
#include <vtkRenderer.h>
#include <vtkRenderWindowInteractor.h>
#include <vtkUnsignedShortArray.h>

#include <algorithm>

namespace {
vtkSmartPointer<vtkMatrix4x4> readMatrix(const QString &json) {
    const auto rows = QJsonDocument::fromJson(json.toUtf8()).array();
    if (rows.size() != 4) return nullptr;
    auto result = vtkSmartPointer<vtkMatrix4x4>::New();
    for (int row = 0; row < 4; ++row) {
        const auto columns = rows[row].toArray();
        if (columns.size() != 4) return nullptr;
        for (int column = 0; column < 4; ++column)
            result->SetElement(row, column, columns[column].toDouble());
    }
    return result;
}

vtkSmartPointer<vtkActor> actor(vtkPolyData *geometry, const double color[3], double opacity) {
    vtkNew<vtkPolyDataMapper> mapper;
    mapper->SetInputData(geometry);
    auto result = vtkSmartPointer<vtkActor>::New();
    result->SetMapper(mapper);
    result->GetProperty()->SetColor(color[0], color[1], color[2]);
    result->GetProperty()->SetOpacity(opacity);
    result->PickableOff();
    return result;
}

vtkSmartPointer<vtkActor> damageActor(const ProjectedDamage &damage) {
    vtkNew<vtkPoints> points;
    vtkNew<vtkCellArray> lines;
    for (const auto &path : damage.paths) {
        if (path.size() < 2) continue;
        lines->InsertNextCell(path.size());
        for (const auto &point : path)
            lines->InsertCellPoint(points->InsertNextPoint(point.x(), point.y(), point.z()));
    }
    if (!lines->GetNumberOfCells()) return nullptr;
    vtkNew<vtkPolyData> geometry;
    geometry->SetPoints(points);
    geometry->SetLines(lines);
    const double red[]{0.95, 0.23, 0.19};
    auto result = actor(geometry, red, 1.0);
    result->GetProperty()->SetLineWidth(5.0);
    result->GetProperty()->LightingOff();
    result->PickableOn();
    return result;
}

void setDamageSelected(vtkActor *actor, bool selected) {
    actor->GetProperty()->SetColor(selected ? 1.0 : 0.95,
                                   selected ? 0.55 : 0.23,
                                   selected ? 0.10 : 0.19);
}

vtkSmartPointer<vtkActor> cameraActor(const QVector<QVector3D> &positions) {
    vtkNew<vtkPoints> points;
    vtkNew<vtkCellArray> vertices;
    for (const auto &position : positions) {
        vertices->InsertNextCell(1);
        vertices->InsertCellPoint(points->InsertNextPoint(position.x(), position.y(), position.z()));
    }
    vtkNew<vtkPolyData> geometry;
    geometry->SetPoints(points);
    geometry->SetVerts(vertices);
    const double cyan[]{0.15, 0.85, 0.95};
    auto result = actor(geometry, cyan, 1.0);
    result->GetProperty()->SetPointSize(8.0);
    result->GetProperty()->LightingOff();
    return result;
}

vtkSmartPointer<vtkActor> frustumActor(const PreviewCamera &camera) {
    const auto &origin = camera.position;
    const auto &rotation = camera.orientation;
    const auto forward = rotation.rotatedVector(QVector3D(1, 0, 0));
    const auto right = rotation.rotatedVector(QVector3D(0, 1, 0));
    const auto up = rotation.rotatedVector(QVector3D(0, 0, 1));
    const QVector3D center = origin + forward * 0.8f;
    const QVector<QVector3D> corners{
        center - right * 0.52f + up * 0.39f, center + right * 0.52f + up * 0.39f,
        center + right * 0.52f - up * 0.39f, center - right * 0.52f - up * 0.39f};
    vtkNew<vtkPoints> points;
    points->InsertNextPoint(origin.x(), origin.y(), origin.z());
    for (const auto &corner : corners) points->InsertNextPoint(corner.x(), corner.y(), corner.z());
    vtkNew<vtkCellArray> lines;
    for (vtkIdType i = 1; i <= 4; ++i) {
        lines->InsertNextCell(2); lines->InsertCellPoint(0); lines->InsertCellPoint(i);
        lines->InsertNextCell(2); lines->InsertCellPoint(i); lines->InsertCellPoint(i % 4 + 1);
    }
    vtkNew<vtkPolyData> geometry;
    geometry->SetPoints(points);
    geometry->SetLines(lines);
    const double yellow[]{1.0, 0.75, 0.22};
    auto result = actor(geometry, yellow, 1.0);
    result->GetProperty()->SetLineWidth(2.0);
    result->GetProperty()->LightingOff();
    return result;
}
}

MapDamage3DView::MapDamage3DView(QWidget *parent) : QVTKOpenGLNativeWidget(parent) {
    window_ = vtkSmartPointer<vtkGenericOpenGLRenderWindow>::New();
    renderer_ = vtkSmartPointer<vtkRenderer>::New();
    renderer_->SetBackground(0.08, 0.13, 0.17);
    window_->AddRenderer(renderer_);
    setRenderWindow(window_);
}

bool MapDamage3DView::load(const QString &projectDb, const QString &inspectionId,
                           const QString &datasetId, const QString &modelRoot,
                           const ProjectionBatch &batch, QString *error) {
    if (modelRoot_ != modelRoot || !model_) {
        vtkNew<vtkPolyData> combined;
        QVector<RegistrationPart> parts;
        if (!RegistrationEngine::loadModel(modelRoot, 0.001, &parts, combined, error)) return false;
        model_ = vtkSmartPointer<vtkPolyData>::New();
        model_->DeepCopy(combined);
        modelParts_.clear();
        for (const auto &part : parts) modelParts_.insert(part.id, part.geometry);
        modelRoot_ = modelRoot;
        fitted_ = false;
    }
    batch_ = batch;
    cameras_.clear();
    matrix_ = nullptr;
    QString nextCloudPath;
    QString registrationId;
    bool databaseOpened = false;
    const QString connection = QUuid::createUuid().toString(QUuid::WithoutBraces);
    {
        auto db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
        db.setDatabaseName(projectDb);
        databaseOpened = db.open();
        if (!databaseOpened) {
            if (error) *error = db.lastError().text();
        } else {
            QSqlQuery registration(db);
            registration.prepare(QStringLiteral("SELECT registration_id,source_cloud_path,matrix_json "
                "FROM registration_result WHERE inspection_id=? AND dataset_id=? AND active=1 "
                "AND review_status='CONFIRMED' ORDER BY confirmed_at DESC LIMIT 1"));
            registration.addBindValue(inspectionId);
            registration.addBindValue(datasetId);
            if (!registration.exec()) {
                if (error) *error = registration.lastError().text();
            } else if (registration.next()) {
                registrationId = registration.value(0).toString();
                nextCloudPath = registration.value(1).toString();
                matrix_ = readMatrix(registration.value(2).toString());
            }
            registration.finish();
            if (!registrationId.isEmpty()) {
                QSqlQuery poses(db);
                poses.prepare(QStringLiteral("SELECT i.image_id,COALESCE(NULLIF(i.display_name,''),i.source_identifier),"
                    "p.pose_json FROM image i JOIN camera_pose p ON p.image_id=i.image_id "
                    "WHERE i.dataset_id=? AND p.pose_stage='MODEL_ALIGNED' AND p.status='VALID' "
                    "ORDER BY i.capture_time,i.display_name,i.image_id"));
                poses.addBindValue(datasetId);
                if (poses.exec()) while (poses.next()) {
                    const QString poseJson = poses.value(2).toString();
                    const auto poseObject = QJsonDocument::fromJson(poseJson.toUtf8()).object();
                    if (poseObject.value(QStringLiteral("registration_id")).toString() != registrationId) continue;
                    const auto pose = parsePreviewCamera(poseJson);
                    if (pose.valid) cameras_.append({poses.value(0).toString(), poses.value(1).toString(), pose});
                }
            }
            db.close();
        }
    }
    QSqlDatabase::removeDatabase(connection);
    if (!databaseOpened || (error && !error->isEmpty())) return false;
    stale_ = !batch.runId.isEmpty() && batch.registrationId != registrationId;
    if (cloudPath_ != nextCloudPath || registrationId_ != registrationId) cloudActor_ = nullptr;
    cloudPath_ = nextCloudPath;
    registrationId_ = registrationId;
    selectedCameraId_ = cameras_.isEmpty() ? QString() : cameras_.first().id;
    if (showCloud_) loadCloud();
    renderScene(!fitted_);
    return true;
}

QStringList MapDamage3DView::cameraNames() const {
    QStringList result;
    for (const auto &camera : cameras_) result.append(camera.name);
    return result;
}

QStringList MapDamage3DView::cameraIds() const {
    QStringList result;
    for (const auto &camera : cameras_) result.append(camera.id);
    return result;
}

void MapDamage3DView::setParts(const QStringList &parts) { visibleParts_ = parts; renderScene(); }
void MapDamage3DView::setSelectedDamages(const QSet<QString> &ids) {
    selectedDamages_ = ids;
    for (auto it = damageActors_.begin(); it != damageActors_.end(); ++it) {
        const bool selected = ids.contains(it.key());
        setDamageSelected(it.value(), selected);
    }
    renderWindow()->Render();
}
void MapDamage3DView::setShowCloud(bool show) { showCloud_ = show; if (show) loadCloud(); renderScene(); }
void MapDamage3DView::setShowCameras(bool show) { showCameras_ = show; renderScene(); }
void MapDamage3DView::setShowFrustum(bool show) { showFrustum_ = show; renderScene(); }
void MapDamage3DView::setWireframe(bool wireframe) { wireframe_ = wireframe; renderScene(); }
void MapDamage3DView::setSelectedCamera(const QString &imageId) { selectedCameraId_ = imageId; renderScene(); }
void MapDamage3DView::fit() {
    if (!model_ || !model_->GetNumberOfPoints()) return;
    double bounds[6];
    model_->GetBounds(bounds);
    bool selected = false;
    for (const auto &part : visibleParts_) {
        const auto found = modelParts_.constFind(part);
        if (found == modelParts_.cend()) continue;
        double partBounds[6];
        found.value()->GetBounds(partBounds);
        if (!selected) std::copy(partBounds, partBounds + 6, bounds);
        else for (int axis = 0; axis < 3; ++axis) {
            bounds[axis*2] = std::min(bounds[axis*2], partBounds[axis*2]);
            bounds[axis*2+1] = std::max(bounds[axis*2+1], partBounds[axis*2+1]);
        }
        selected = true;
    }
    const double x = (bounds[0] + bounds[1]) * 0.5;
    const double y = (bounds[2] + bounds[3]) * 0.5;
    const double z = (bounds[4] + bounds[5]) * 0.5;
    const double extent = std::max({bounds[1]-bounds[0], bounds[3]-bounds[2],
                                    bounds[5]-bounds[4], 1.0});
    auto *camera = renderer_->GetActiveCamera();
    camera->SetFocalPoint(x, y, z);
    camera->SetPosition(x + extent * 1.4, y - extent * 1.7, z + extent * 0.8);
    camera->SetViewUp(0, 0, 1);
    renderer_->ResetCamera(bounds);
    renderer_->ResetCameraClippingRange();
    renderWindow()->Render();
    fitted_ = true;
}

void MapDamage3DView::focusDamage(const QString &id) {
    const auto found = damageActors_.constFind(id);
    if (found == damageActors_.cend()) return;
    double bounds[6];
    found.value()->GetBounds(bounds);
    const double x = (bounds[0] + bounds[1]) * 0.5;
    const double y = (bounds[2] + bounds[3]) * 0.5;
    const double z = (bounds[4] + bounds[5]) * 0.5;
    const double extent = std::max({bounds[1]-bounds[0], bounds[3]-bounds[2],
                                    bounds[5]-bounds[4], 0.5});
    auto *camera = renderer_->GetActiveCamera();
    camera->SetFocalPoint(x, y, z);
    camera->SetPosition(x + extent * 1.6, y - extent * 1.9, z + extent);
    camera->SetViewUp(0, 0, 1);
    renderer_->ResetCameraClippingRange();
    renderWindow()->Render();
}

void MapDamage3DView::loadCloud() {
    if (cloudActor_ || cloudPath_.isEmpty() || !matrix_) return;
    const auto cloud = readLasPreview(cloudPath_, 120000);
    if (!cloud.error.isEmpty() || cloud.points.isEmpty()) return;
    vtkNew<vtkPolyData> geometry;
    geometry->DeepCopy(RegistrationEngine::cloudGeometry(cloud.points));
    vtkNew<vtkUnsignedShortArray> intensity;
    intensity->SetName("intensity");
    for (const auto value : cloud.intensities) intensity->InsertNextValue(value);
    geometry->GetPointData()->SetScalars(intensity);
    vtkNew<vtkLookupTable> colors;
    colors->SetHueRange(0.6, 0.12);
    colors->SetRange(cloud.intensityLow, std::max<int>(cloud.intensityHigh, cloud.intensityLow + 1));
    colors->Build();
    vtkNew<vtkPolyDataMapper> mapper;
    mapper->SetInputData(geometry);
    mapper->SetLookupTable(colors);
    mapper->SetScalarRange(colors->GetRange());
    cloudActor_ = vtkSmartPointer<vtkActor>::New();
    cloudActor_->SetMapper(mapper);
    cloudActor_->SetUserMatrix(matrix_);
    cloudActor_->GetProperty()->SetPointSize(2.0);
    cloudActor_->PickableOff();
}

void MapDamage3DView::renderScene(bool refit) {
    if (!renderer_) return;
    renderer_->RemoveAllViewProps();
    damageActors_.clear();
    actorIds_.clear();
    if (!model_) { renderWindow()->Render(); return; }
    const double base[]{0.63, 0.70, 0.74};
    auto context = actor(model_, base, wireframe_ ? 0.35 : 0.18);
    if (wireframe_) context->GetProperty()->SetRepresentationToWireframe();
    renderer_->AddActor(context);
    const double selected[]{0.20, 0.78, 0.69};
    for (const auto &part : visibleParts_) {
        auto found = modelParts_.constFind(part);
        if (found == modelParts_.cend()) continue;
        auto highlight = actor(found.value(), selected, wireframe_ ? 0.9 : 0.2);
        if (wireframe_) highlight->GetProperty()->SetRepresentationToWireframe();
        renderer_->AddActor(highlight);
    }
    if (showCloud_ && cloudActor_) renderer_->AddActor(cloudActor_);
    if (!stale_) for (const auto &damage : batch_.items) {
        if (damage.status != QStringLiteral("PROJECTED") ||
            damage.reviewState == QStringLiteral("DEFERRED") ||
            (!visibleParts_.isEmpty() && !visibleParts_.contains(damage.partId))) continue;
        auto overlay = damageActor(damage);
        if (!overlay) continue;
        const bool selected = selectedDamages_.contains(damage.objectId);
        setDamageSelected(overlay, selected);
        renderer_->AddActor(overlay);
        damageActors_.insert(damage.objectId, overlay);
        actorIds_.insert(overlay.GetPointer(), damage.objectId);
    }
    if (showCameras_ && !cameras_.isEmpty()) {
        QVector<QVector3D> positions;
        for (const auto &camera : cameras_) positions.append(camera.pose.position);
        renderer_->AddActor(cameraActor(positions));
    }
    if (showFrustum_) for (const auto &camera : cameras_) if (camera.id == selectedCameraId_) {
        renderer_->AddActor(frustumActor(camera.pose));
        break;
    }
    if (refit || !fitted_) fit();
    else { renderer_->ResetCameraClippingRange(); renderWindow()->Render(); }
}

void MapDamage3DView::mousePressEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton) pressPosition_ = event->pos();
    QVTKOpenGLNativeWidget::mousePressEvent(event);
}

void MapDamage3DView::mouseReleaseEvent(QMouseEvent *event) {
    QVTKOpenGLNativeWidget::mouseReleaseEvent(event);
    if (event->button() != Qt::LeftButton ||
        (event->pos() - pressPosition_).manhattanLength() > 4 || !damagePicked) return;
    vtkNew<vtkCellPicker> picker;
    picker->SetTolerance(0.01);
    if (!picker->Pick(event->position().x(), height() - event->position().y(), 0, renderer_)) return;
    const auto found = actorIds_.constFind(picker->GetActor());
    if (found != actorIds_.cend()) damagePicked(found.value());
}
