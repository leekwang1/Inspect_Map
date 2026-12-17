#include "map_damage_3d_view.h"
#include "inspection_map_engine.h"
#include "registration_engine.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMouseEvent>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTimer>
#include <QUuid>
#include <vtkActor.h>
#include <vtkCamera.h>
#include <vtkCellArray.h>
#include <vtkCell.h>
#include <vtkCellPicker.h>
#include <vtkFloatArray.h>
#include <vtkGenericOpenGLRenderWindow.h>
#include <vtkImageData.h>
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
#include <vtkStaticCellLocator.h>
#include <vtkTexture.h>
#include <vtkTriangleFilter.h>
#include <vtkUnsignedCharArray.h>
#include <vtkUnsignedShortArray.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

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

vtkSmartPointer<vtkActor> damageActor(const ProjectedDamage &damage, bool external = false) {
    vtkNew<vtkPoints> points;
    vtkNew<vtkCellArray> lines;
    vtkNew<vtkCellArray> vertices;
    for (const auto &path : damage.paths) {
        if (path.size() == 1) {
            vertices->InsertNextCell(1);
            vertices->InsertCellPoint(points->InsertNextPoint(path[0].x(), path[0].y(), path[0].z()));
            continue;
        }
        if (path.size() < 2) continue;
        lines->InsertNextCell(path.size());
        for (const auto &point : path)
            lines->InsertCellPoint(points->InsertNextPoint(point.x(), point.y(), point.z()));
    }
    if (!lines->GetNumberOfCells() && !vertices->GetNumberOfCells()) return nullptr;
    vtkNew<vtkPolyData> geometry;
    geometry->SetPoints(points);
    geometry->SetLines(lines);
    geometry->SetVerts(vertices);
    const double color[]{external ? 0.72 : 0.95, external ? 1.0 : 0.23,
                         external ? 0.02 : 0.19};
    auto result = actor(geometry, color, 1.0);
    result->GetProperty()->SetLineWidth(external ? 7.0 : 5.0);
    result->GetProperty()->SetPointSize(external ? 9.0 : 5.0);
    result->GetProperty()->LightingOff();
    if (external) result->PickableOff();
    else result->PickableOn();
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

bool readProjection(const QString &path, double *fx, double *fy, double *cx, double *cy) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    const auto rows = QJsonDocument::fromJson(file.readAll()).object().value(QStringLiteral("P")).toArray();
    if (rows.size() < 2 || rows[0].toArray().size() < 3 || rows[1].toArray().size() < 3) return false;
    *fx = rows[0].toArray()[0].toDouble();
    *fy = rows[1].toArray()[1].toDouble();
    *cx = rows[0].toArray()[2].toDouble();
    *cy = rows[1].toArray()[2].toDouble();
    return std::isfinite(*fx) && std::isfinite(*fy) && *fx > 0 && *fy > 0 &&
        std::isfinite(*cx) && std::isfinite(*cy);
}

vtkSmartPointer<vtkActor> projectedImageActor(vtkStaticCellLocator *locator,
    const PreviewCamera &camera, const QString &path, double fx, double fy, double cx, double cy,
    double opacity, int step = 24, int textureSize = 2048) {
    QImageReader reader(path);
    reader.setAutoTransform(false); // Keep sensor pixels for P; cameraRay applies EXIF to the pose frame.
    const int imageTransformation = int(reader.transformation());
    QImage source = reader.read();
    if (source.isNull()) return nullptr;
    const int width = source.width(), height = source.height();
    if (width < 2 || height < 2) return nullptr;
    const QImage pixels = source.scaled(QSize(textureSize, textureSize), Qt::KeepAspectRatio,
                                       Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB888);
    vtkNew<vtkImageData> image;
    image->SetDimensions(pixels.width(), pixels.height(), 1);
    image->AllocateScalars(VTK_UNSIGNED_CHAR, 3);
    for (int y = 0; y < pixels.height(); ++y)
        std::memcpy(image->GetScalarPointer(0, pixels.height()-1-y, 0), pixels.constScanLine(y),
                    size_t(pixels.width()) * 3);

    struct Hit { QVector3D point; double distance = 0; bool valid = false; };
    const QVector3D origin = camera.position;
    const double start[3]{origin.x(), origin.y(), origin.z()};
    auto cast = [&](double x, double y) {
        Hit result;
        const QVector3D ray = InspectionMapEngine::cameraRay(
            QVector3D(float(x), float(y), 0), fx, fy, cx, cy,
            camera.orientation, imageTransformation);
        const double end[3]{start[0] + 1000.0 * ray.x(), start[1] + 1000.0 * ray.y(),
                            start[2] + 1000.0 * ray.z()};
        double t = 0, point[3], pcoords[3];
        int subId = 0;
        vtkIdType cellId = -1;
        if (!locator->IntersectWithLine(start, end, 1e-6, t, point, pcoords, subId, cellId))
            return result;
        result.point = QVector3D(float(point[0]), float(point[1]), float(point[2]));
        result.distance = double((result.point - origin).length());
        result.valid = true;
        return result;
    };

    const int columns = (width-1 + step-1) / step + 1;
    const int rows = (height-1 + step-1) / step + 1;
    QVector<Hit> hits(columns * rows);
    vtkNew<vtkPoints> points;
    vtkNew<vtkFloatArray> coordinates;
    coordinates->SetNumberOfComponents(2);
    for (int row = 0; row < rows; ++row) for (int col = 0; col < columns; ++col) {
        const int x = std::min(col * step, width-1);
        const int y = std::min(row * step, height-1);
        Hit &hit = hits[row * columns + col];
        hit = cast(x, y);
        QVector3D raised = hit.point;
        if (hit.valid) raised += (origin-raised).normalized() * 0.004f;
        points->InsertNextPoint(raised.x(), raised.y(), raised.z());
        coordinates->InsertNextTuple2(double(x) / (width-1), 1.0 - double(y) / (height-1));
    }
    vtkNew<vtkCellArray> triangles;
    for (int row = 0; row + 1 < rows; ++row) for (int col = 0; col + 1 < columns; ++col) {
        const int a = row * columns + col, b = a + 1;
        const int d = a + columns, c = d + 1;
        if (!hits[a].valid || !hits[b].valid || !hits[c].valid || !hits[d].valid) continue;
        const double meanDistance = (hits[a].distance + hits[b].distance + hits[c].distance + hits[d].distance) / 4;
        const double tolerance = std::max(0.05, meanDistance * 0.03);
        const auto [minimum, maximum] = std::minmax({hits[a].distance, hits[b].distance,
                                                     hits[c].distance, hits[d].distance});
        if (maximum-minimum > tolerance) continue;
        const double midX = (std::min(col*step, width-1) + std::min((col+1)*step, width-1)) / 2.0;
        const double midY = (std::min(row*step, height-1) + std::min((row+1)*step, height-1)) / 2.0;
        const Hit center = cast(midX, midY);
        if (!center.valid || (center.point - (hits[a].point + hits[b].point +
                                           hits[c].point + hits[d].point) * 0.25f).length() > tolerance)
            continue;
        for (const auto &indices : {std::array<vtkIdType, 3>{a, b, c},
                                    std::array<vtkIdType, 3>{a, c, d}}) {
            triangles->InsertNextCell(3);
            for (const auto index : indices) triangles->InsertCellPoint(index);
        }
    }
    if (!triangles->GetNumberOfCells()) return nullptr;
    vtkNew<vtkPolyData> surface;
    surface->SetPoints(points);
    surface->SetPolys(triangles);
    surface->GetPointData()->SetTCoords(coordinates);
    vtkNew<vtkTexture> texture;
    texture->SetInputData(image);
    texture->InterpolateOn();
    texture->RepeatOff();
    const double white[]{1, 1, 1};
    auto result = actor(surface, white, opacity);
    result->SetTexture(texture);
    result->GetProperty()->LightingOff();
    return result;
}
}

struct MapDamage3DView::MosaicJob {
    struct Photo {
        Camera camera;
        QImage image;
        int width = 0, height = 0, transformation = 0;
        vtkSmartPointer<vtkPoints> points = vtkSmartPointer<vtkPoints>::New();
        vtkSmartPointer<vtkFloatArray> coordinates = vtkSmartPointer<vtkFloatArray>::New();
        vtkSmartPointer<vtkCellArray> triangles = vtkSmartPointer<vtkCellArray>::New();

        bool project(const QVector3D &world, QPointF *pixel) const {
            const QVector3D local = camera.pose.orientation.conjugated().rotatedVector(
                world-camera.pose.position);
            if (local.x() <= 0.01f) return false;
            const double orientedRight = -double(local.y())/local.x();
            const double orientedDown = -double(local.z())/local.x();
            double right = orientedRight, down = orientedDown;
            switch (transformation) {
            case 1: right = -orientedRight; break;
            case 2: down = -orientedDown; break;
            case 3: right = -orientedRight; down = -orientedDown; break;
            case 4: right = orientedDown; down = -orientedRight; break;
            case 5: right = orientedDown; down = orientedRight; break;
            case 6: right = -orientedDown; down = -orientedRight; break;
            case 7: right = -orientedDown; down = orientedRight; break;
            default: break;
            }
            const double x = camera.cx + camera.fx*right;
            const double y = camera.cy + camera.fy*down;
            if (!std::isfinite(x) || !std::isfinite(y) || x < 0 || y < 0 ||
                x >= width || y >= height) return false;
            if (pixel) *pixel = QPointF(x, y);
            return true;
        }
    };
    QVector<Photo> photos;
    vtkSmartPointer<vtkPolyData> surface;
    vtkIdType nextCell = 0;
};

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
        modelLocator_ = vtkSmartPointer<vtkStaticCellLocator>::New();
        modelLocator_->SetDataSet(model_);
        modelLocator_->BuildLocator();
        modelParts_.clear();
        visibleModelParts_.clear();
        for (const auto &part : parts) {
            modelParts_.insert(part.id, part.geometry);
            visibleModelParts_.insert(part.id);
        }
        modelRoot_ = modelRoot;
        fitted_ = false;
    }
    batch_ = batch;
    ++imageGeneration_;
    imageOverlays_.clear();
    mosaicJob_.reset();
    nextImageCamera_ = 0;
    allImagesReady_ = false;
    cameras_.clear();
    imageOverlay_ = nullptr;
    projectedImageId_.clear();
    imageProjectionStatus_.clear();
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
                    "p.x_m,p.y_m,p.z_m,p.omega_deg,p.phi_deg,p.kappa_deg,p.registration_id "
                    "FROM image i JOIN camera_pose p ON p.image_id=i.image_id "
                    "WHERE i.dataset_id=? AND p.pose_stage='MODEL_ALIGNED' AND p.status='VALID' "
                    "ORDER BY i.capture_time,i.display_name,i.image_id"));
                poses.addBindValue(datasetId);
                if (poses.exec()) while (poses.next()) {
                    if (poses.value(8).toString() != registrationId) continue;
                    CameraPoseOpk values{poses.value(2).toDouble(), poses.value(3).toDouble(),
                        poses.value(4).toDouble(), poses.value(5).toDouble(),
                        poses.value(6).toDouble(), poses.value(7).toDouble(), true};
                    for (int i = 2; i <= 7; ++i) values.valid = values.valid && !poses.value(i).isNull();
                    const auto pose = previewCamera(values);
                    if (!pose.valid) continue;
                    Camera camera{poses.value(0).toString(), poses.value(1).toString(), pose};
                    QSqlQuery variant(db);
                    variant.prepare(QStringLiteral("SELECT storage_path,calibration_sha256 FROM image_variant "
                        "WHERE image_id=? AND variant_type='DEVICE_UNDISTORTED' "
                        "AND status='VALID' AND is_active=1 ORDER BY rowid DESC LIMIT 1"));
                    variant.addBindValue(camera.id);
                    if (variant.exec() && variant.next()) {
                        camera.imagePath = QDir(QFileInfo(projectDb).absolutePath())
                            .filePath(variant.value(0).toString());
                        const QString profile = QDir(QFileInfo(projectDb).absolutePath())
                            .filePath(QStringLiteral("source/calibration/") +
                                      variant.value(1).toString() + QStringLiteral(".json"));
                        if (!readProjection(profile, &camera.fx, &camera.fy, &camera.cx, &camera.cy))
                            camera.imagePath.clear();
                    }
                    cameras_.append(camera);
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
    if (std::none_of(cameras_.cbegin(), cameras_.cend(), [&](const auto &camera) {
            return camera.id == selectedCameraId_; }))
        selectedCameraId_ = cameras_.isEmpty() ? QString() : cameras_.first().id;
    if (showImage_) {
        if (allImages_) prepareAllImageOverlays();
        else prepareImageOverlay();
    }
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
QStringList MapDamage3DView::modelPartIds() const {
    QStringList ids = modelParts_.keys();
    ids.sort();
    return ids;
}
void MapDamage3DView::setVisibleModelParts(const QSet<QString> &parts) {
    if (visibleModelParts_ == parts) return;
    visibleModelParts_ = parts;
    renderScene();
}
void MapDamage3DView::setSelectedDamages(const QSet<QString> &ids) {
    selectedDamages_ = ids;
    for (auto it = damageActors_.begin(); it != damageActors_.end(); ++it) {
        const bool selected = ids.contains(it.key());
        setDamageSelected(it.value(), selected);
    }
    renderWindow()->Render();
}
void MapDamage3DView::setExternalDamages(const QList<ProjectedDamage> &damages) {
    externalDamages_ = damages;
    renderScene();
}
void MapDamage3DView::setShowExternalDamages(bool show) {
    if (showExternalDamages_ == show) return;
    showExternalDamages_ = show;
    renderScene();
}
void MapDamage3DView::setShowCloud(bool show) { showCloud_ = show; if (show) loadCloud(); renderScene(); }
void MapDamage3DView::setShowCameras(bool show) { showCameras_ = show; renderScene(); }
void MapDamage3DView::setShowFrustum(bool show) { showFrustum_ = show; renderScene(); }
void MapDamage3DView::setShowImage(bool show) {
    showImage_ = show;
    if (show) {
        if (allImages_) prepareAllImageOverlays();
        else prepareImageOverlay();
    } else {
        ++imageGeneration_;
        if (!allImagesReady_) { imageOverlays_.clear(); mosaicJob_.reset(); }
    }
    renderScene();
}
void MapDamage3DView::setAllImages(bool all) {
    if (allImages_ == all) return;
    allImages_ = all;
    ++imageGeneration_;
    if (!all && !allImagesReady_) mosaicJob_.reset();
    if (showImage_) {
        if (all) prepareAllImageOverlays();
        else prepareImageOverlay();
    }
    renderScene();
}
void MapDamage3DView::setSurfaceImageSelection(bool select) {
    if (surfaceImageSelection_ == select) return;
    surfaceImageSelection_ = select;
    ++imageGeneration_;
    imageOverlays_.clear();
    mosaicJob_.reset();
    allImagesReady_ = false;
    nextImageCamera_ = 0;
    if (showImage_ && allImages_) prepareAllImageOverlays();
    renderScene();
}
void MapDamage3DView::setImageOpacity(int percent) {
    imageOpacity_ = std::clamp(percent, 0, 100);
    if (imageOverlay_) imageOverlay_->GetProperty()->SetOpacity(imageOpacity_ / 100.0);
    for (const auto &overlay : imageOverlays_)
        overlay->GetProperty()->SetOpacity(imageOpacity_ / 100.0);
    renderWindow()->Render();
}
void MapDamage3DView::setModelOpacity(int percent) {
    const int next = std::clamp(percent, 0, 100);
    if (modelOpacity_ == next) return;
    modelOpacity_ = next;
    renderScene();
}
void MapDamage3DView::setWireframe(bool wireframe) { wireframe_ = wireframe; renderScene(); }
void MapDamage3DView::setSelectedCamera(const QString &imageId) {
    if (selectedCameraId_ == imageId) return;
    selectedCameraId_ = imageId;
    if (showImage_ && !allImages_) prepareImageOverlay();
    renderScene();
}

void MapDamage3DView::prepareImageOverlay() {
    if (projectedImageId_ == selectedCameraId_ && imageOverlay_) return;
    imageOverlay_ = nullptr;
    projectedImageId_ = selectedCameraId_;
    const auto found = std::find_if(cameras_.cbegin(), cameras_.cend(), [&](const Camera &camera) {
        return camera.id == selectedCameraId_;
    });
    if (found == cameras_.cend() || found->imagePath.isEmpty() || !QFileInfo::exists(found->imagePath)) {
        imageProjectionStatus_ = QStringLiteral("선택 영상의 보정 영상 또는 카메라 행렬(P)이 없습니다.");
        return;
    }
    if (!modelLocator_) {
        imageProjectionStatus_ = QStringLiteral("투영할 모델이 없습니다.");
        return;
    }
    imageOverlay_ = projectedImageActor(modelLocator_, found->pose, found->imagePath,
        found->fx, found->fy, found->cx, found->cy, imageOpacity_ / 100.0);
    imageProjectionStatus_ = imageOverlay_ ?
        QStringLiteral("선택한 보정 영상을 모델의 가시 표면에 표시했습니다.") :
        QStringLiteral("영상 시야와 교차하는 모델 표면이 없습니다.");
    if (imageProjectionChanged) imageProjectionChanged(imageProjectionStatus_);
}
void MapDamage3DView::prepareAllImageOverlays() {
    if (allImagesReady_) return;
    ++imageGeneration_;
    const quint64 generation = imageGeneration_;
    imageOverlays_.clear();
    if (!surfaceImageSelection_) {
        mosaicJob_.reset();
        nextImageCamera_ = 0;
        imageProjectionStatus_ = QStringLiteral("전체 영상 원본 중첩 중 · 0/%1장").arg(cameras_.size());
        if (imageProjectionChanged) imageProjectionChanged(imageProjectionStatus_);
        QTimer::singleShot(0, this, [this, generation] { buildNextOriginalImage(generation); });
        return;
    }
    mosaicJob_ = std::make_shared<MosaicJob>();
    vtkNew<vtkTriangleFilter> triangles;
    triangles->SetInputData(model_);
    triangles->Update();
    mosaicJob_->surface = vtkSmartPointer<vtkPolyData>::New();
    mosaicJob_->surface->DeepCopy(triangles->GetOutput());
    for (const auto &camera : cameras_) {
        if (camera.imagePath.isEmpty()) continue;
        QImageReader reader(camera.imagePath);
        reader.setAutoTransform(false);
        const int transformation = int(reader.transformation());
        QImage source = reader.read();
        if (source.isNull()) continue;
        MosaicJob::Photo photo;
        photo.camera = camera;
        photo.width = source.width();
        photo.height = source.height();
        photo.transformation = transformation;
        photo.image = source.scaled(QSize(1024, 1024), Qt::KeepAspectRatio,
                                    Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB888);
        photo.coordinates->SetNumberOfComponents(2);
        mosaicJob_->photos.append(std::move(photo));
    }
    imageProjectionStatus_ = QStringLiteral("영상 %1장 · 모델 표면 배치 중").arg(mosaicJob_->photos.size());
    if (imageProjectionChanged) imageProjectionChanged(imageProjectionStatus_);
    QTimer::singleShot(0, this, [this, generation] { buildNextMosaicChunk(generation); });
}

void MapDamage3DView::buildNextOriginalImage(quint64 generation) {
    if (generation != imageGeneration_ || !showImage_ || !allImages_ ||
        surfaceImageSelection_) return;
    if (nextImageCamera_ >= cameras_.size()) {
        allImagesReady_ = true;
        imageProjectionStatus_ = QStringLiteral("원본 중첩 · 영상 %1장 검사 · %2장 표시")
            .arg(cameras_.size()).arg(imageOverlays_.size());
        if (imageProjectionChanged) imageProjectionChanged(imageProjectionStatus_);
        renderScene();
        return;
    }
    const auto &camera = cameras_[nextImageCamera_++];
    if (!camera.imagePath.isEmpty() && QFileInfo::exists(camera.imagePath)) {
        auto overlay = projectedImageActor(modelLocator_, camera.pose, camera.imagePath,
            camera.fx, camera.fy, camera.cx, camera.cy, imageOpacity_ / 100.0, 48, 1024);
        if (overlay) imageOverlays_.append(overlay);
    }
    imageProjectionStatus_ = QStringLiteral("전체 영상 원본 중첩 중 · %1/%2장")
        .arg(nextImageCamera_).arg(cameras_.size());
    if (imageProjectionChanged) imageProjectionChanged(imageProjectionStatus_);
    QTimer::singleShot(0, this, [this, generation] { buildNextOriginalImage(generation); });
}

void MapDamage3DView::buildNextMosaicChunk(quint64 generation) {
    if (generation != imageGeneration_ || !showImage_ || !allImages_ || !mosaicJob_) return;
    auto &job = *mosaicJob_;
    const vtkIdType cellCount = job.surface->GetNumberOfCells();
    if (job.nextCell >= cellCount) {
        const double white[]{1, 1, 1};
        for (auto &photo : job.photos) {
            if (!photo.triangles->GetNumberOfCells()) continue;
            vtkNew<vtkPolyData> surface;
            surface->SetPoints(photo.points);
            surface->SetPolys(photo.triangles);
            surface->GetPointData()->SetTCoords(photo.coordinates);
            vtkNew<vtkImageData> image;
            image->SetDimensions(photo.image.width(), photo.image.height(), 1);
            image->AllocateScalars(VTK_UNSIGNED_CHAR, 3);
            for (int y = 0; y < photo.image.height(); ++y)
                std::memcpy(image->GetScalarPointer(0, photo.image.height()-1-y, 0),
                    photo.image.constScanLine(y), size_t(photo.image.width())*3);
            vtkNew<vtkTexture> texture;
            texture->SetInputData(image);
            texture->InterpolateOn();
            texture->RepeatOff();
            auto overlay = actor(surface, white, imageOpacity_ / 100.0);
            overlay->SetTexture(texture);
            overlay->GetProperty()->LightingOff();
            imageOverlays_.append(overlay);
        }
        allImagesReady_ = true;
        imageProjectionStatus_ = QStringLiteral("영상 %1장 검사 · %2장 모델에 표시")
            .arg(job.photos.size()).arg(imageOverlays_.size());
        mosaicJob_.reset();
        if (imageProjectionChanged) imageProjectionChanged(imageProjectionStatus_);
        renderScene();
        return;
    }
    const vtkIdType endCell = std::min(cellCount, job.nextCell + 24);
    for (; job.nextCell < endCell; ++job.nextCell) {
        vtkCell *cell = job.surface->GetCell(job.nextCell);
        if (!cell || cell->GetNumberOfPoints() != 3) continue;
        std::array<QVector3D, 3> face;
        for (int i = 0; i < 3; ++i) {
            double point[3];
            job.surface->GetPoint(cell->GetPointId(i), point);
            face[i] = QVector3D(float(point[0]), float(point[1]), float(point[2]));
        }
        const QVector3D low(std::min({face[0].x(),face[1].x(),face[2].x()}),
                            std::min({face[0].y(),face[1].y(),face[2].y()}),
                            std::min({face[0].z(),face[1].z(),face[2].z()}));
        const QVector3D high(std::max({face[0].x(),face[1].x(),face[2].x()}),
                             std::max({face[0].y(),face[1].y(),face[2].y()}),
                             std::max({face[0].z(),face[1].z(),face[2].z()}));
        bool nearby = false;
        for (const auto &photo : job.photos) {
            const QVector3D position = photo.camera.pose.position;
            const QVector3D closest(std::clamp(position.x(), low.x(), high.x()),
                std::clamp(position.y(), low.y(), high.y()),
                std::clamp(position.z(), low.z(), high.z()));
            if ((position-closest).lengthSquared() <= 144) { nearby = true; break; }
        }
        if (!nearby) continue;
        const double maxEdge = std::max({double((face[1]-face[0]).length()),
            double((face[2]-face[1]).length()), double((face[0]-face[2]).length())});
        const int divisions = std::clamp(int(std::ceil(maxEdge/0.16)), 1, 100);
        const QVector3D normal = QVector3D::crossProduct(face[1]-face[0], face[2]-face[0]).normalized();
        auto vertex = [&](int i, int j) {
            return face[0] + (face[1]-face[0])*(float(i)/divisions) +
                             (face[2]-face[0])*(float(j)/divisions);
        };
        auto addTriangle = [&](const QVector3D &a, const QVector3D &b, const QVector3D &c) {
            const QVector3D center = (a+b+c)/3;
            struct Candidate { int index; double score; std::array<QPointF, 3> pixels; };
            QVector<Candidate> candidates;
            for (int index = 0; index < job.photos.size(); ++index) {
                const auto &photo = job.photos[index];
                QPointF middle;
                std::array<QPointF, 3> pixels;
                if (!photo.project(center, &middle) || !photo.project(a, &pixels[0]) ||
                    !photo.project(b, &pixels[1]) || !photo.project(c, &pixels[2])) continue;
                const double margin = std::min({middle.x()/photo.width,
                    middle.y()/photo.height, 1-middle.x()/photo.width, 1-middle.y()/photo.height});
                const QVector3D toCamera = photo.camera.pose.position-center;
                const double incidence = std::abs(QVector3D::dotProduct(normal, toCamera.normalized()));
                if (incidence < 0.1) continue;
                candidates.append({index, margin*4 + incidence + 0.2/(1+toCamera.length()), pixels});
            }
            std::sort(candidates.begin(), candidates.end(), [](const Candidate &a, const Candidate &b) {
                return a.score > b.score;
            });
            for (const auto &candidate : candidates) {
                auto &photo = job.photos[candidate.index];
                const QVector3D origin = photo.camera.pose.position;
                const QVector3D direction = (center-origin).normalized();
                const double start[3]{origin.x(), origin.y(), origin.z()};
                const QVector3D beyond = center+direction*0.05f;
                const double end[3]{beyond.x(), beyond.y(), beyond.z()};
                double t = 0, hit[3], pcoords[3];
                int subId = 0;
                vtkIdType hitCell = -1;
                if (!modelLocator_->IntersectWithLine(start, end, 1e-6, t, hit, pcoords, subId, hitCell) ||
                    (QVector3D(float(hit[0]), float(hit[1]), float(hit[2]))-center).length() > 0.06f)
                    continue;
                const std::array<QVector3D, 3> corners{a,b,c};
                std::array<vtkIdType, 3> ids;
                for (int i = 0; i < 3; ++i) {
                    const QVector3D raised = corners[i]+direction*0.004f;
                    ids[i] = photo.points->InsertNextPoint(raised.x(), raised.y(), raised.z());
                    photo.coordinates->InsertNextTuple2(candidate.pixels[i].x()/(photo.width-1),
                        1-candidate.pixels[i].y()/(photo.height-1));
                }
                photo.triangles->InsertNextCell(3);
                for (const auto id : ids) photo.triangles->InsertCellPoint(id);
                break;
            }
        };
        for (int i = 0; i < divisions; ++i) for (int j = 0; j < divisions-i; ++j) {
            const QVector3D a = vertex(i,j), b = vertex(i+1,j), c = vertex(i,j+1);
            addTriangle(a,b,c);
            if (i+j+1 < divisions) addTriangle(b,vertex(i+1,j+1),c);
        }
    }
    imageProjectionStatus_ = QStringLiteral("영상 %1장 · 모델 면 %2/%3 처리")
        .arg(job.photos.size()).arg(job.nextCell).arg(cellCount);
    if (imageProjectionChanged) imageProjectionChanged(imageProjectionStatus_);
    QTimer::singleShot(0, this, [this, generation] { buildNextMosaicChunk(generation); });
}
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
    const double selected[]{0.20, 0.78, 0.69};
    for (auto it = modelParts_.cbegin(); it != modelParts_.cend(); ++it) {
        if (!visibleModelParts_.contains(it.key())) continue;
        const bool highlighted = visibleParts_.contains(it.key());
        auto partActor = actor(it.value(), highlighted ? selected : base, modelOpacity_ / 100.0);
        if (wireframe_) partActor->GetProperty()->SetRepresentationToWireframe();
        renderer_->AddActor(partActor);
    }
    if (showImage_) {
        if (allImages_) for (const auto &overlay : imageOverlays_) renderer_->AddActor(overlay);
        else if (imageOverlay_) renderer_->AddActor(imageOverlay_);
    }
    if (showCloud_ && cloudActor_) renderer_->AddActor(cloudActor_);
    if (showExternalDamages_) for (const auto &damage : externalDamages_) {
        if (!damage.partId.isEmpty() && !visibleModelParts_.contains(damage.partId)) continue;
        auto overlay = damageActor(damage, true);
        if (overlay) renderer_->AddActor(overlay);
    }
    if (!showExternalDamages_ && !stale_) for (const auto &damage : batch_.items) {
        if (damage.status != QStringLiteral("PROJECTED") ||
            damage.reviewState == QStringLiteral("DEFERRED") ||
            (!damage.partId.isEmpty() && !visibleModelParts_.contains(damage.partId)) ||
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
