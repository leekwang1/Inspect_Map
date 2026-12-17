#include "damage_store.h"
#include "conversion_core.h"
#include "inspection_map_engine.h"
#include "inspection_map_workflow.h"
#include "map_damage_3d_view.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QFileDialog>
#include <QFile>
#include <QFileInfo>
#include <QGraphicsPathItem>
#include <QGraphicsPolygonItem>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QMainWindow>
#include <QMessageBox>
#include <QPageSize>
#include <QPainter>
#include <QPainterPathStroker>
#include <QPdfWriter>
#include <QBuffer>
#include <QImage>
#include <QImageReader>
#include <QJsonDocument>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QImageIOHandler>
#include <QTransform>
#include <QSaveFile>
#include <QScrollArea>
#include <QSlider>
#include <QPushButton>
#include <QResizeEvent>
#include <QSplitter>
#include <QStandardItemModel>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStatusBar>
#include <QTableWidget>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QMouseEvent>
#include <QRubberBand>
#include <utility>
#include <QSet>
#include <QSignalBlocker>
#include <functional>
#include <algorithm>
#include <array>
#include <cmath>

namespace {
class DrawingView : public QGraphicsView {
public:
    std::function<void(const QRect &)> areaPicked;
    std::function<void()> selectionCleared;
    explicit DrawingView(QWidget *parent = nullptr) : QGraphicsView(parent) {
        setRenderHint(QPainter::Antialiasing);
        setDragMode(QGraphicsView::ScrollHandDrag);
        setBackgroundBrush(QColor(248, 250, 250));
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        selectionBand_ = new QRubberBand(QRubberBand::Rectangle, viewport());
    }
    void fit() {
        if (scene() && !scene()->items().isEmpty())
            fitInView(scene()->itemsBoundingRect().adjusted(-0.5, -0.5, 0.5, 0.5), Qt::KeepAspectRatio);
    }
protected:
    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() == Qt::RightButton && selectionCleared) {
            selectionCleared(); event->accept(); return;
        }
        if (event->button() == Qt::LeftButton &&
            event->modifiers().testFlag(Qt::ControlModifier)) {
            areaSelecting_ = true;
            dragStart_ = event->pos();
            selectionBand_->setGeometry(QRect(dragStart_, QSize()));
            selectionBand_->show();
            event->accept(); return;
        }
        QGraphicsView::mousePressEvent(event);
    }
    void mouseMoveEvent(QMouseEvent *event) override {
        if (areaSelecting_) {
            selectionBand_->setGeometry(QRect(dragStart_, event->pos()).normalized());
            event->accept(); return;
        }
        QGraphicsView::mouseMoveEvent(event);
    }
    void mouseReleaseEvent(QMouseEvent *event) override {
        if (areaSelecting_ && event->button() == Qt::LeftButton) {
            const QRect area = QRect(dragStart_, event->pos()).normalized();
            areaSelecting_ = false;
            selectionBand_->hide();
            if (area.width() >= 4 && area.height() >= 4 && areaPicked) areaPicked(area);
            event->accept(); return;
        }
        QGraphicsView::mouseReleaseEvent(event);
    }
    void wheelEvent(QWheelEvent *event) override {
        const double factor = event->angleDelta().y() > 0 ? 1.15 : 1.0 / 1.15;
        setTransformationAnchor(QGraphicsView::AnchorUnderMouse);
        scale(factor, factor);
        event->accept();
    }
private:
    QRubberBand *selectionBand_ = nullptr;
    QPoint dragStart_;
    bool areaSelecting_ = false;
};

QSet<QString> damageIdsInArea(const QGraphicsScene *scene, const QGraphicsView *view, const QRect &area) {
    QSet<QString> hits;
    QPainterPath selection;
    selection.addRect(QRectF(area));
    QPainterPathStroker stroker;
    stroker.setWidth(8);
    for (const auto *item : scene->items()) {
        const auto *damagePath = dynamic_cast<const QGraphicsPathItem *>(item);
        if (!damagePath) continue;
        const QString id = item->data(1).toString();
        if (id.isEmpty()) continue;
        const QPainterPath visiblePath = view->viewportTransform().map(damagePath->mapToScene(damagePath->path()));
        if (stroker.createStroke(visiblePath).intersects(selection)) hits.insert(id);
    }
    return hits;
}

QString statusLabel(const QString &status) {
    if (status == QStringLiteral("PROJECTED")) return QStringLiteral("투영 완료");
    if (status == QStringLiteral("EXCLUDED")) return QStringLiteral("검토 제외");
    if (status == QStringLiteral("NEEDS_REVIEW")) return QStringLiteral("확인 필요");
    return QStringLiteral("투영 불가");
}

QString dimensionLabel(double value) {
    return value > 0 ? QString::number(value, 'f', 1) : QStringLiteral("—");
}

QString metreLabel(double millimetres) {
    if (millimetres <= 0) return QStringLiteral("—");
    QString value = QString::number(millimetres / 1000.0, 'f', 3);
    while (value.endsWith(QLatin1Char('0')) && !value.endsWith(QStringLiteral(".0"))) value.chop(1);
    return value;
}

QString typeLabel(const QString &type) {
    if (type == QStringLiteral("crack")) return QStringLiteral("균열");
    if (type == QStringLiteral("crack_region")) return QStringLiteral("균열");
    if (type == QStringLiteral("spalling")) return QStringLiteral("박리");
    if (type == QStringLiteral("exposed_rebar")) return QStringLiteral("철근 노출");
    if (type == QStringLiteral("leakage_wetspot")) return QStringLiteral("누수·습윤");
    return type;
}

QString quantityTypeLabel(const ProjectedDamage &damage) {
    if (damage.type != QStringLiteral("crack") && damage.type != QStringLiteral("crack_region"))
        return typeLabel(damage.type);
    if (damage.crackP90Mm <= 0) return QStringLiteral("균열");
    return damage.crackP90Mm >= 0.3 ? QStringLiteral("균열 (cw≥0.3mm)") :
        QStringLiteral("균열 (cw<0.3mm)");
}

QTransform previewOrientation(QImageIOHandler::Transformations flags, const QSize &size) {
    const double width = size.width(), height = size.height();
    switch (int(flags)) {
    case 1: return QTransform(-1, 0, 0, 1, width, 0);
    case 2: return QTransform(1, 0, 0, -1, 0, height);
    case 3: return QTransform(-1, 0, 0, -1, width, height);
    case 4: return QTransform(0, 1, -1, 0, height, 0);
    case 5: return QTransform(0, 1, 1, 0, 0, 0);
    case 6: return QTransform(0, -1, -1, 0, height, width);
    case 7: return QTransform(0, -1, 1, 0, 0, width);
    default: return {};
    }
}

QVector<const ProjectedDamage *> numberedDamages(const ProjectionBatch &batch, const QString &part,
                                                  const UnrollSheet *sheet = nullptr) {
    QVector<const ProjectedDamage *> result;
    for (const auto &item : batch.items) {
        if (item.status != QStringLiteral("PROJECTED") ||
            !(sheet ? sheet->parts.contains(item.partId) : item.partId == part) ||
            (sheet && sheet->side != QStringLiteral("GEN") &&
             item.faceId.section(QLatin1Char('-'), 4, 4) != sheet->side)) continue;
        if (sheet) {
            bool mapped = !item.paths.isEmpty();
            for (const auto &path : item.paths) for (const auto &point : path) {
                QPointF destination;
                if (!sheet->point(item.faceId, point, &destination)) mapped = false;
            }
            if (!mapped) continue;
        }
        result.append(&item);
    }
    std::sort(result.begin(), result.end(), [](const auto *a, const auto *b) {
        if (a->partId != b->partId) return a->partId < b->partId;
        if (a->imageName != b->imageName) return a->imageName < b->imageName;
        return a->objectId < b->objectId;
    });
    return result;
}

int damageNumber(const QVector<const ProjectedDamage *> &numbered, const ProjectedDamage &item) {
    for (int i = 0; i < numbered.size(); ++i) if (numbered[i] == &item) return i + 1;
    return 0;
}

void addNumber(QGraphicsScene *scene, const QPointF &anchor, int number) {
    if (number <= 0) return;
    QPointF label = anchor + QPointF(0.34, -0.34);
    for (int attempt = 0; attempt < 12; ++attempt) {
        bool overlap = false;
        for (const auto *item : scene->items()) {
            if (!item->data(0).toBool()) continue;
            if (QLineF(item->sceneBoundingRect().center(), label).length() < 0.48) {
                overlap = true; break;
            }
        }
        if (!overlap) break;
        label = anchor + QPointF(0.34 + 0.5 * (attempt / 3 + 1), -0.34 - 0.5 * (attempt % 3));
    }
    scene->addLine(QLineF(anchor, label), QPen(QColor(0, 125, 55), 0))->setZValue(3);
    auto *circle = scene->addEllipse(QRectF(label.x()-0.22, label.y()-0.22, 0.44, 0.44),
        QPen(QColor(0, 125, 55), 0), QBrush(Qt::white));
    circle->setZValue(4);
    circle->setData(0, true);
    auto *text = scene->addText(QString::number(number));
    text->setDefaultTextColor(QColor(0, 125, 55));
    text->setScale(0.019);
    text->setPos(label.x()-0.16, label.y()-0.18);
    text->setZValue(5);
}

void fillScene(QGraphicsScene *scene, const MapDrawing &drawing, const ProjectionBatch &batch,
               const QSet<QString> &selectedObjects = {}) {
    scene->clear();
    const auto numbered = numberedDamages(batch, drawing.partId);
    const QPen outline(QColor(86, 106, 116), 0);
    for (const auto &line : drawing.lines) {
        QPainterPath path;
        for (int i = 0; i < line.size(); ++i) {
            const auto point = InspectionMapEngine::drawingPoint(drawing, line[i]);
            if (i == 0) path.moveTo(point);
            else path.lineTo(point);
        }
        scene->addPath(path, outline);
    }
    for (const auto &item : batch.items) {
        if (item.drawingId != drawing.id || item.paths.isEmpty() ||
            item.status == QStringLiteral("EXCLUDED")) continue;
        bool numberedHere = false;
        const bool selected = selectedObjects.contains(item.objectId);
        const QColor color = item.status == QStringLiteral("PROJECTED") ? QColor(196, 52, 49) : QColor(179, 132, 21);
        QPen pen(selected ? QColor(0, 141, 112) : color, selected ? 3.5 : 2);
        pen.setCosmetic(true);
        if (item.status != QStringLiteral("PROJECTED")) pen.setStyle(Qt::DashLine);
        for (const auto &line : item.paths) {
            QPainterPath path;
            for (int i = 0; i < line.size(); ++i) {
                const auto point = InspectionMapEngine::drawingPoint(drawing, line[i]);
                if (i == 0) path.moveTo(point);
                else path.lineTo(point);
            }
            if (line.size() == 1) path.addEllipse(path.currentPosition(), 0.015, 0.015);
            auto *drawn = scene->addPath(path, pen);
            drawn->setData(1, item.objectId);
            drawn->setZValue(selected ? 2 : 1);
            drawn->setToolTip(item.imageName + QStringLiteral(" · ") + item.faceId +
                              QStringLiteral(" · ") + statusLabel(item.status));
            if (!numberedHere && !line.isEmpty() && item.status == QStringLiteral("PROJECTED")) {
                addNumber(scene, InspectionMapEngine::drawingPoint(drawing, line.first()), damageNumber(numbered, item));
                numberedHere = true;
            }
        }
    }
    scene->setSceneRect(scene->itemsBoundingRect().adjusted(-0.3, -0.3, 0.3, 0.3));
}

QRectF drawingBounds(const MapDrawing &drawing) {
    QRectF bounds;
    bool initialized = false;
    for (const auto &line : drawing.lines) for (const auto &world : line) {
        const QRectF vertex(InspectionMapEngine::drawingPoint(drawing, world), QSizeF());
        bounds = initialized ? bounds.united(vertex) : vertex;
        initialized = true;
    }
    return bounds;
}

void addDrawingAt(QGraphicsScene *scene, const MapDrawing &drawing, const ProjectionBatch &batch,
                  const QPointF &offset, const QVector<const ProjectedDamage *> &numbered,
                  bool showDamage = true, const QSet<QString> &selectedObjects = {}) {
    const QPen outline(QColor(86, 106, 116), 0);
    for (const auto &line : drawing.lines) {
        QPainterPath path;
        for (int i = 0; i < line.size(); ++i) {
            const auto point = InspectionMapEngine::drawingPoint(drawing, line[i]) + offset;
            if (i == 0) path.moveTo(point); else path.lineTo(point);
        }
        scene->addPath(path, outline);
    }
    if (!showDamage) return;
    for (const auto &damage : batch.items) {
        if (damage.drawingId != drawing.id || damage.status != QStringLiteral("PROJECTED")) continue;
        const bool selected = selectedObjects.contains(damage.objectId);
        QPen pen(selected ? QColor(0, 141, 112) : QColor(196, 52, 49), selected ? 3.5 : 2);
        pen.setCosmetic(true);
        bool numberedHere = false;
        for (const auto &line : damage.paths) {
            QPainterPath path;
            for (int i = 0; i < line.size(); ++i) {
                const auto point = InspectionMapEngine::drawingPoint(drawing, line[i]) + offset;
                if (i == 0) path.moveTo(point); else path.lineTo(point);
            }
            if (line.size() == 1) path.addEllipse(path.currentPosition(), 0.015, 0.015);
            auto *drawn = scene->addPath(path, pen);
            drawn->setData(1, damage.objectId);
            drawn->setZValue(selected ? 3 : 2);
            if (!numberedHere && !line.isEmpty()) {
                addNumber(scene, InspectionMapEngine::drawingPoint(drawing, line.first()) + offset,
                          damageNumber(numbered, damage));
                numberedHere = true;
            }
        }
    }
}

QString drawingSide(const MapDrawing &drawing) {
    const QString suffix = drawing.id.mid(drawing.partId.size() + 1);
    if (suffix.startsWith(QStringLiteral("EX-"))) return QStringLiteral("EX");
    if (suffix.startsWith(QStringLiteral("IN-"))) return QStringLiteral("IN");
    if (suffix == QStringLiteral("TP") || suffix == QStringLiteral("BT")) return QStringLiteral("CAP");
    return QStringLiteral("SINGLE");
}

int directionRank(const MapDrawing &drawing) {
    const QString name = drawing.id.mid(drawing.partId.size() + 1).section(QLatin1Char('-'), -1);
    const QStringList order{QStringLiteral("FR"), QStringLiteral("RG"), QStringLiteral("RR"),
                            QStringLiteral("LF"), QStringLiteral("TP"), QStringLiteral("BT")};
    const int rank = order.indexOf(name);
    return rank < 0 ? 100 : rank;
}

void fillMapSheetScene(QGraphicsScene *scene, const QString &part, const InspectionMapEngine &engine,
                       const ProjectionBatch &batch, const QSet<QString> &selectedObjects = {}) {
    scene->clear();
    const auto numbered = numberedDamages(batch, part);
    QHash<QString, QVector<const MapDrawing *>> groups;
    for (const auto &drawing : engine.drawings())
        if (drawing.partId == part) groups[drawingSide(drawing)].append(&drawing);
    const bool splitSides = !groups.value(QStringLiteral("EX")).isEmpty() ||
                            !groups.value(QStringLiteral("IN")).isEmpty();
    const QStringList rows = splitSides ? QStringList{QStringLiteral("EX"), QStringLiteral("IN"), QStringLiteral("SINGLE"), QStringLiteral("CAP")} :
                                        QStringList{QStringLiteral("SINGLE"), QStringLiteral("CAP")};
    double y = 0;
    for (const auto &group : rows) {
        auto views = groups.value(group);
        if (views.isEmpty()) continue;
        std::sort(views.begin(), views.end(), [](const auto *a, const auto *b) {
            const int ar = directionRank(*a), br = directionRank(*b);
            return ar == br ? a->id < b->id : ar < br;
        });
        auto *heading = scene->addText(group == QStringLiteral("EX") ? QStringLiteral("외측 EX") :
            group == QStringLiteral("IN") ? QStringLiteral("내측 IN") :
            group == QStringLiteral("CAP") ? QStringLiteral("상면 · 하면") : QStringLiteral("방향도"));
        heading->setDefaultTextColor(QColor(23, 58, 69)); heading->setScale(0.025); heading->setPos(0, y);
        y += 0.55;
        double x = 0, rowHeight = 0;
        for (const auto *drawing : views) {
            const QRectF bounds = drawingBounds(*drawing);
            if (bounds.isEmpty()) continue;
            auto *label = scene->addText(drawing->id.mid(part.size() + 1));
            label->setDefaultTextColor(QColor(43, 70, 80)); label->setScale(0.019);
            label->setPos(x, y);
            addDrawingAt(scene, *drawing, batch, QPointF(x-bounds.left(), y+0.36-bounds.top()),
                         numbered, true, selectedObjects);
            x += bounds.width()+0.6;
            rowHeight = std::max(rowHeight, bounds.height());
        }
        y += rowHeight+1.05;
    }
    if (!scene->items().isEmpty()) scene->setSceneRect(scene->itemsBoundingRect().adjusted(-0.4, -0.4, 0.4, 0.4));
}

MapDrawing unrollReferenceDrawing(const MapDrawing &drawing, const UnrollSheet &sheet) {
    MapDrawing reference = drawing;
    if (!sheet.modelOriented || drawing.verticalAxis != 2) return reference;
    for (const auto &face : sheet.faces) {
        if (face.partId != drawing.partId || face.direction != QStringLiteral("FR")) continue;
        for (const auto &triangle : face.triangles) {
            for (const auto &edge : {std::pair{triangle.source.b-triangle.source.a,
                                              triangle.b-triangle.a},
                                     std::pair{triangle.source.c-triangle.source.a,
                                              triangle.c-triangle.a}}) {
                const double world = drawing.horizontalAxis == 0 ? edge.first.x() : edge.first.y();
                if (std::abs(world) < 0.05 || std::abs(edge.second.x()) < 0.05) continue;
                reference.horizontalSign = world*edge.second.x() < 0 ? -1 : 1;
                return reference;
            }
        }
    }
    return reference;
}

QPointF verifiedUnrollOffset(const UnrollSheet &sheet, const InspectionMapEngine &engine) {
    QRectF referenceBounds;
    bool hasReference = false;
    for (const auto &drawing : engine.drawings()) {
        if (!sheet.parts.contains(drawing.partId) ||
            !(sheet.side == QStringLiteral("GEN") ? drawing.id.endsWith(QStringLiteral("-FR")) :
              drawing.id.endsWith(sheet.side + QStringLiteral("-FR")))) continue;
        const QRectF bounds = drawingBounds(unrollReferenceDrawing(drawing, sheet));
        referenceBounds = hasReference ? referenceBounds.united(bounds) : bounds;
        hasReference = true;
    }
    if (sheet.faces.isEmpty() || sheet.faces.first().triangles.isEmpty()) return {};
    double minX = 1e9;
    for (const auto &face : sheet.faces) for (const auto &point : face.outline)
        minX = std::min(minX, point.x());
    const auto &sample = sheet.faces.first().triangles.first();
    return QPointF((hasReference ? referenceBounds.right()+1.6 : 0)-minX,
                   -sample.source.a.z()-sample.a.y());
}

void fillVerifiedUnrollScene(QGraphicsScene *scene, const UnrollSheet &sheet,
                             const InspectionMapEngine &engine, const ProjectionBatch &batch,
                             const QSet<QString> &selectedObjects = {}) {
    scene->clear();
    const auto numbered = numberedDamages(batch, {}, &sheet);
    QRectF referenceBounds;
    bool hasReference = false;
    for (const auto &drawing : engine.drawings()) {
        if (!sheet.parts.contains(drawing.partId) ||
            !(sheet.side == QStringLiteral("GEN") ? drawing.id.endsWith(QStringLiteral("-FR")) :
              drawing.id.endsWith(sheet.side + QStringLiteral("-FR")))) continue;
        const MapDrawing reference = unrollReferenceDrawing(drawing, sheet);
        const QRectF bounds = drawingBounds(reference);
        referenceBounds = hasReference ? referenceBounds.united(bounds) : bounds;
        hasReference = true;
        addDrawingAt(scene, reference, batch, {}, {}, false);
    }
    if (sheet.faces.isEmpty()) return;
    const QPointF shift = verifiedUnrollOffset(sheet, engine);
    const double xShift = shift.x(), yShift = shift.y();
    for (const auto &face : sheet.faces) {
        QPolygonF polygon;
        for (const auto &point : face.outline) polygon.append(point+QPointF(xShift, yShift));
        scene->addPolygon(polygon, QPen(QColor(92, 113, 122), 0),
            QBrush(sheet.side == QStringLiteral("IN") ? QColor(238, 246, 248) : QColor(252, 253, 253)));
    }
    for (const auto &damage : batch.items) {
        if (damage.status != QStringLiteral("PROJECTED") || !sheet.parts.contains(damage.partId)) continue;
        const bool selected = selectedObjects.contains(damage.objectId);
        QPen pen(selected ? QColor(0, 141, 112) : QColor(197, 48, 45), selected ? 3.5 : 2);
        pen.setCosmetic(true);
        bool numberedHere = false;
        for (const auto &line : damage.paths) {
            QPainterPath path; bool valid = true;
            for (int i = 0; i < line.size(); ++i) {
                QPointF point;
                if (!sheet.point(damage.faceId, line[i], &point)) { valid = false; break; }
                point += QPointF(xShift, yShift);
                if (i == 0) path.moveTo(point); else path.lineTo(point);
            }
            if (valid && !line.isEmpty()) {
                if (line.size() == 1) path.addEllipse(path.currentPosition(), 0.015, 0.015);
                auto *drawn = scene->addPath(path, pen);
                drawn->setData(1, damage.objectId);
                drawn->setZValue(selected ? 3 : 2);
                if (!numberedHere) {
                    QPointF point;
                    if (sheet.point(damage.faceId, line.first(), &point))
                        addNumber(scene, point+QPointF(xShift, yShift), damageNumber(numbered, damage));
                    numberedHere = true;
                }
            }
        }
    }
    for (const auto &part : sheet.parts) {
        double low = 1e9, high = -1e9;
        for (const auto &face : sheet.faces) if (face.partId == part)
            for (const auto &point : face.outline) {
                low = std::min(low, point.y()+yShift); high = std::max(high, point.y()+yShift);
            }
        if (low > high) continue;
        auto *label = scene->addText(part.section(QLatin1Char('-'), -1));
        label->setDefaultTextColor(QColor(151, 50, 43)); label->setScale(0.03);
        label->setPos(xShift-0.8, (low+high)/2-0.25);
    }
    if (hasReference) {
        auto *reference = scene->addText(QStringLiteral("기준 입면"));
        reference->setScale(0.035);
        reference->setPos(referenceBounds.left(), scene->itemsBoundingRect().top()-0.8);
    }
    auto *unrolled = scene->addText(sheet.side == QStringLiteral("EX") ? QStringLiteral("외측 전개") :
        sheet.side == QStringLiteral("IN") ? QStringLiteral("내측 전개") : QStringLiteral("측면 전개"));
    unrolled->setScale(0.035);
    unrolled->setPos(xShift, scene->itemsBoundingRect().top()-0.8);
    scene->setSceneRect(scene->itemsBoundingRect().adjusted(-0.5, -0.5, 0.5, 0.5));
}

void drawQuantityTable(QPainter *painter, QPdfWriter *pdf, const QRect &area,
                       const QVector<const ProjectedDamage *> &damages) {
    const int left = area.left(), right = area.right(), rowHeight = 24;
    const int width = right-left;
    const QVector<int> edges{left, left+width*9/100, left+width*51/100,
        left+width*66/100, left+width*82/100, right};
    int y = area.top();
    auto header = [&] {
        painter->setPen(QColor(30, 53, 68));
        QFont font = painter->font(); font.setBold(true); font.setPixelSize(18); painter->setFont(font);
        painter->drawText(left, y-10, QStringLiteral("손상 물량표"));
        font.setBold(false); font.setPixelSize(13); painter->setFont(font);
        const QStringList names{QStringLiteral("번호"), QStringLiteral("유형"), QStringLiteral("폭"),
            QStringLiteral("길이"), QStringLiteral("단위")};
        for (int c = 0; c < names.size(); ++c)
            painter->drawText(QRect(edges[c]+4, y, edges[c+1]-edges[c]-8, rowHeight),
                              Qt::AlignVCenter | Qt::AlignLeft, names[c]);
        painter->drawLine(left, y+rowHeight, right, y+rowHeight);
        y += rowHeight;
    };
    header();
    for (int i = 0; i < damages.size(); ++i) {
        if (y+rowHeight > area.bottom()) {
            pdf->newPage(); y = area.top(); header();
        }
        const auto &d = *damages[i];
        const QStringList values{QString::number(i+1), quantityTypeLabel(d),
            metreLabel(d.boxWidthMm), metreLabel(d.boxLengthMm), QStringLiteral("m")};
        for (int c = 0; c < values.size(); ++c)
            painter->drawText(QRect(edges[c]+4, y, edges[c+1]-edges[c]-8, rowHeight),
                              Qt::AlignVCenter | Qt::AlignLeft, painter->fontMetrics().elidedText(
                                  values[c], Qt::ElideRight, edges[c+1]-edges[c]-8));
        painter->setPen(QColor(205, 215, 219)); painter->drawLine(left, y+rowHeight, right, y+rowHeight);
        painter->setPen(QColor(30, 53, 68)); y += rowHeight;
    }
    painter->setPen(QColor(82, 107, 120));
    painter->drawText(QRect(left, area.bottom()+8, right-left, 35), Qt::TextWordWrap,
        QStringLiteral("폭·길이는 모델 표면 투영값(m)입니다. 균열 유형의 cw는 영상 추정 두께 p90(mm)이며 실측값이 아닙니다."));
}

void append16(QByteArray *out, quint16 value) {
    out->append(char(value & 0xff)); out->append(char(value >> 8));
}
void append32(QByteArray *out, quint32 value) {
    append16(out, quint16(value)); append16(out, quint16(value >> 16));
}
quint32 crc32(const QByteArray &bytes) {
    quint32 crc = 0xffffffff;
    for (const unsigned char byte : bytes) {
        crc ^= byte;
        for (int i = 0; i < 8; ++i) crc = (crc >> 1) ^ (crc & 1 ? 0xedb88320u : 0u);
    }
    return ~crc;
}
bool writeXlsx(const QString &path, const QVector<const ProjectedDamage *> &damages) {
    QString xml = QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\"><sheetData>");
    const QStringList headings{QStringLiteral("번호"), QStringLiteral("유형"),
        QStringLiteral("폭"), QStringLiteral("길이"), QStringLiteral("단위")};
    auto textCell = [&xml](int row, int col, const QString &value) {
        xml += QStringLiteral("<c r=\"%1%2\" t=\"inlineStr\"><is><t>%3</t></is></c>")
            .arg(QChar('A'+col)).arg(row).arg(value.toHtmlEscaped());
    };
    auto numberCell = [&xml](int row, int col, double value) {
        xml += QStringLiteral("<c r=\"%1%2\"><v>%3</v></c>")
            .arg(QChar('A'+col)).arg(row).arg(QString::number(value, 'f', 3));
    };
    xml += QStringLiteral("<row r=\"1\">");
    for (int col = 0; col < headings.size(); ++col) textCell(1, col, headings[col]);
    xml += QStringLiteral("</row>");
    for (int i = 0; i < damages.size(); ++i) {
        const auto &d = *damages[i]; const int row = i+2;
        xml += QStringLiteral("<row r=\"%1\">").arg(row);
        numberCell(row, 0, i+1); textCell(row, 1, quantityTypeLabel(d));
        if (d.boxWidthMm > 0) numberCell(row, 2, d.boxWidthMm / 1000.0);
        if (d.boxLengthMm > 0) numberCell(row, 3, d.boxLengthMm / 1000.0);
        textCell(row, 4, QStringLiteral("m"));
        xml += QStringLiteral("</row>");
    }
    xml += QStringLiteral("<row r=\"%1\">").arg(damages.size()+3);
    textCell(damages.size()+3, 0, QStringLiteral("검토된 손상 기준 · 3D 투영 물량"));
    xml += QStringLiteral("</row>");
    xml += QStringLiteral("</sheetData></worksheet>");
    struct Entry { QByteArray name, data; quint32 crc = 0, offset = 0; };
    QVector<Entry> entries{
        {"[Content_Types].xml", "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
            "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
            "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
            "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
            "<Override PartName=\"/xl/workbook.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml\"/>"
            "<Override PartName=\"/xl/worksheets/sheet1.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/>"
            "</Types>"},
        {"_rels/.rels", "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
            "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
            "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"xl/workbook.xml\"/>"
            "</Relationships>"},
        {"xl/workbook.xml", "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
            "<workbook xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" "
            "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">"
            "<sheets><sheet name=\"Damage\" sheetId=\"1\" r:id=\"rId1\"/></sheets></workbook>"},
        {"xl/_rels/workbook.xml.rels", "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
            "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
            "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet\" Target=\"worksheets/sheet1.xml\"/>"
            "</Relationships>"},
        {"xl/worksheets/sheet1.xml", xml.toUtf8()}
    };
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    QByteArray archive, directory;
    for (auto &entry : entries) {
        entry.crc = crc32(entry.data); entry.offset = quint32(archive.size());
        append32(&archive, 0x04034b50); append16(&archive, 20); append16(&archive, 0);
        append16(&archive, 0); append16(&archive, 0); append16(&archive, 0);
        append32(&archive, entry.crc); append32(&archive, quint32(entry.data.size()));
        append32(&archive, quint32(entry.data.size())); append16(&archive, quint16(entry.name.size()));
        append16(&archive, 0); archive += entry.name; archive += entry.data;
        append32(&directory, 0x02014b50); append16(&directory, 20); append16(&directory, 20);
        append16(&directory, 0); append16(&directory, 0); append16(&directory, 0); append16(&directory, 0);
        append32(&directory, entry.crc); append32(&directory, quint32(entry.data.size()));
        append32(&directory, quint32(entry.data.size())); append16(&directory, quint16(entry.name.size()));
        append16(&directory, 0); append16(&directory, 0); append16(&directory, 0); append16(&directory, 0);
        append32(&directory, 0); append32(&directory, entry.offset); directory += entry.name;
    }
    const quint32 directoryOffset = quint32(archive.size()); archive += directory;
    append32(&archive, 0x06054b50); append16(&archive, 0); append16(&archive, 0);
    append16(&archive, quint16(entries.size())); append16(&archive, quint16(entries.size()));
    append32(&archive, quint32(directory.size())); append32(&archive, directoryOffset); append16(&archive, 0);
    return file.write(archive) == archive.size() && file.commit();
}

bool readModelDamageJson(const QString &path, QList<ProjectedDamage> *damages, QString *error) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) { if (error) *error = file.errorString(); return false; }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        if (error) *error = QStringLiteral("JSON 형식이 올바르지 않습니다: ") + parseError.errorString();
        return false;
    }
    const QJsonObject root = document.object();
    const QJsonObject coordinates = root.value(QStringLiteral("coordinate_system")).toObject();
    if (root.value(QStringLiteral("schema")).toString() != QStringLiteral("inspectmap.model_damage.v1") ||
        coordinates.value(QStringLiteral("frame")).toString() != QStringLiteral("MODEL") ||
        coordinates.value(QStringLiteral("unit")).toString() != QStringLiteral("m") ||
        !root.value(QStringLiteral("damages")).isArray()) {
        if (error) *error = QStringLiteral("InspectMap 모델 좌표계(m) 3D 손상 JSON이 아닙니다.");
        return false;
    }
    QList<ProjectedDamage> parsed;
    for (const auto &damageValue : root.value(QStringLiteral("damages")).toArray()) {
        const QJsonObject damage = damageValue.toObject();
        const QJsonObject geometry = damage.value(QStringLiteral("geometry")).toObject();
        if (!damageValue.isObject() || geometry.value(QStringLiteral("type")).toString() !=
            QStringLiteral("MultiPath3D") || !geometry.value(QStringLiteral("paths_xyz")).isArray()) {
            if (error) *error = QStringLiteral("손상 형상(MultiPath3D)이 올바르지 않습니다.");
            return false;
        }
        ProjectedDamage item;
        item.objectId = damage.value(QStringLiteral("damage_id")).toString();
        item.partId = damage.value(QStringLiteral("part_id")).toString();
        for (const auto &pathValue : geometry.value(QStringLiteral("paths_xyz")).toArray()) {
            if (!pathValue.isArray()) { if (error) *error = QStringLiteral("손상 경로가 배열이 아닙니다."); return false; }
            QVector<QVector3D> pathPoints;
            for (const auto &pointValue : pathValue.toArray()) {
                const QJsonArray xyz = pointValue.toArray();
                if (!pointValue.isArray() || xyz.size() != 3 ||
                    !xyz[0].isDouble() || !xyz[1].isDouble() || !xyz[2].isDouble()) {
                    if (error) *error = QStringLiteral("손상 좌표가 [x, y, z] 형식이 아닙니다.");
                    return false;
                }
                const QVector3D point(float(xyz[0].toDouble()), float(xyz[1].toDouble()),
                                      float(xyz[2].toDouble()));
                if (!std::isfinite(point.x()) || !std::isfinite(point.y()) || !std::isfinite(point.z())) {
                    if (error) *error = QStringLiteral("손상 좌표에 유효하지 않은 숫자가 있습니다.");
                    return false;
                }
                pathPoints.append(point);
            }
            if (!pathPoints.isEmpty()) item.paths.append(pathPoints);
        }
        if (item.paths.isEmpty()) {
            if (error) *error = QStringLiteral("좌표가 없는 손상이 있습니다.");
            return false;
        }
        parsed.append(item);
    }
    if (parsed.isEmpty()) { if (error) *error = QStringLiteral("표시할 손상이 없습니다."); return false; }
    *damages = parsed;
    return true;
}

class MapWindow : public QMainWindow {
public:
    MapWindow(const QString &projectDb, const QString &inspectionId) : projectDb_(projectDb), inspectionId_(inspectionId) {
        setWindowTitle(QStringLiteral("InspectMap | 외관망도 작성기"));
        resize(1600, 980);
        auto *root = new QWidget;
        auto *layout = new QVBoxLayout(root);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(0);
        auto *title = new QLabel(QStringLiteral("InspectMap · 외관망도 작성기"));
        title->setObjectName(QStringLiteral("title"));
        layout->addWidget(title);
        auto *bar = new QWidget;
        auto *barLayout = new QHBoxLayout(bar);
        barLayout->setContentsMargins(18, 12, 18, 12);
        projectLabel_ = new QLabel;
        projectLabel_->setMinimumWidth(180);
        barLayout->addWidget(projectLabel_, 1);
        auto *open = new QPushButton(QStringLiteral("프로젝트 열기"));
        connect(open, &QPushButton::clicked, this, [this] {
            const QString file = QFileDialog::getOpenFileName(this, QStringLiteral("프로젝트 열기"), {},
                                                               QStringLiteral("SQLite (*.sqlite)"));
            if (!file.isEmpty()) { projectDb_ = file; inspectionId_.clear(); openProject(); }
        });
        barLayout->addWidget(open);
        dataset_ = new QComboBox;
        dataset_->setMinimumWidth(200);
        connect(dataset_, &QComboBox::currentIndexChanged, this, [this] { loadBatch(); });
        barLayout->addWidget(dataset_);
        mode_ = new QComboBox;
        mode_->addItem(QStringLiteral("부재별 방향도 · 기본"), QStringLiteral("map"));
        mode_->addItem(QStringLiteral("구간 측면 전개"), QStringLiteral("unroll"));
        connect(mode_, &QComboBox::currentIndexChanged, this, [this] { refreshParts(); });
        barLayout->addWidget(mode_);
        auto *run = new QPushButton(QStringLiteral("손상 3D 투영 실행"));
        run->setObjectName(QStringLiteral("primary"));
        connect(run, &QPushButton::clicked, this, [this] { runProjection(); });
        barLayout->addWidget(run);
        layout->addWidget(bar);

        auto *split = new QSplitter;
        auto *left = new QWidget;
        auto *leftLayout = new QVBoxLayout(left);
        leftLayout->setContentsMargins(16, 10, 8, 16);
        leftLayout->addWidget(new QLabel(QStringLiteral("부재")));
        parts_ = new QListWidget;
        parts_->setObjectName(QStringLiteral("partList"));
        connect(parts_, &QListWidget::currentRowChanged, this, [this] {
            refreshDrawings();
            refresh3DParts();
        });
        leftLayout->addWidget(parts_, 1);
        leftLayout->addWidget(new QLabel(QStringLiteral("도면 방향")));
        drawings_ = new QListWidget;
        drawings_->setObjectName(QStringLiteral("drawingList"));
        connect(drawings_, &QListWidget::currentRowChanged, this, [this] { refreshView(); });
        leftLayout->addWidget(drawings_, 1);
        split->addWidget(left);

        views_ = new QTabWidget;
        auto *center = new QWidget;
        auto *centerLayout = new QVBoxLayout(center);
        centerLayout->setContentsMargins(8, 10, 8, 16);
        auto *viewBar = new QHBoxLayout;
        drawingTitle_ = new QLabel(QStringLiteral("도면을 선택하십시오"));
        viewBar->addWidget(drawingTitle_, 1);
        auto *fit = new QPushButton(QStringLiteral("맞춤"));
        connect(fit, &QPushButton::clicked, this, [this] { view_->fit(); });
        viewBar->addWidget(fit);
        centerLayout->addLayout(viewBar);
        scene_ = new QGraphicsScene(this);
        view_ = new DrawingView;
        view_->areaPicked = [this](const QRect &area) { selectDamageInArea(area); };
        view_->selectionCleared = [this] { clearDamageSelection(); };
        view_->setScene(scene_);
        centerLayout->addWidget(view_, 1);
        views_->addTab(center, QStringLiteral("2D 망도"));
        threePage_ = new QWidget;
        auto *threeLayout = new QVBoxLayout(threePage_);
        threeLayout->setContentsMargins(8, 10, 8, 16);
        auto *threeBar = new QHBoxLayout;
        show3DCloud_ = new QCheckBox(QStringLiteral("점군"));
        show3DCameras_ = new QCheckBox(QStringLiteral("촬영 위치"));
        show3DFrustum_ = new QCheckBox(QStringLiteral("프러스텀 · 근사"));
        show3DImage_ = new QCheckBox(QStringLiteral("영상 투영"));
        imageMode3D_ = new QComboBox;
        imageMode3D_->addItem(QStringLiteral("한 장"));
        imageMode3D_->addItem(QStringLiteral("전체 영상 · 원본 중첩"));
        imageMode3D_->addItem(QStringLiteral("전체 영상 · 표면별 선택"));
        imageMode3D_->setEnabled(false);
        wire3D_ = new QCheckBox(QStringLiteral("모델 와이어"));
        camera3D_ = new QComboBox;
        camera3D_->setMinimumWidth(150);
        imageOpacity3D_ = new QSlider(Qt::Horizontal);
        imageOpacity3D_->setRange(20, 100);
        imageOpacity3D_->setValue(75);
        imageOpacity3D_->setFixedWidth(120);
        imageOpacity3D_->setEnabled(false);
        imageOpacity3D_->setToolTip(QStringLiteral("모델에 투영한 영상의 불투명도"));
        modelOpacity3D_ = new QSlider(Qt::Horizontal);
        modelOpacity3D_->setRange(0, 100);
        modelOpacity3D_->setValue(20);
        modelOpacity3D_->setFixedWidth(120);
        modelOpacity3D_->setToolTip(QStringLiteral("표시된 모델 부재의 불투명도"));
        auto *fit3D = new QPushButton(QStringLiteral("맞춤"));
        openDamageJson3D_ = new QPushButton(QStringLiteral("3D JSON 열기"));
        clearDamageJson3D_ = new QPushButton(QStringLiteral("JSON 지우기"));
        showDamageJson3D_ = new QCheckBox(QStringLiteral("JSON 손상"));
        showDamageJson3D_->setEnabled(false);
        clearDamageJson3D_->setEnabled(false);
        for (auto *box : {show3DCloud_, show3DCameras_, show3DFrustum_, show3DImage_})
            threeBar->addWidget(box);
        threeBar->addWidget(imageMode3D_);
        threeBar->addWidget(openDamageJson3D_);
        threeBar->addWidget(showDamageJson3D_);
        threeBar->addWidget(clearDamageJson3D_);
        threeBar->addStretch();
        threeLayout->addLayout(threeBar);
        auto *threeOptions = new QHBoxLayout;
        threeOptions->addWidget(wire3D_);
        threeOptions->addWidget(camera3D_, 1);
        threeOptions->addWidget(new QLabel(QStringLiteral("영상 불투명도")));
        threeOptions->addWidget(imageOpacity3D_);
        threeOptions->addWidget(new QLabel(QStringLiteral("모델 불투명도")));
        threeOptions->addWidget(modelOpacity3D_);
        threeOptions->addWidget(fit3D);
        threeLayout->addLayout(threeOptions);
        threeStatus_ = new QLabel(QStringLiteral("확정 정합과 3D 투영 결과를 불러옵니다."));
        threeStatus_->setWordWrap(true);
        threeLayout->addWidget(threeStatus_);
        jsonStatus3D_ = new QLabel;
        jsonStatus3D_->setVisible(false);
        threeLayout->addWidget(jsonStatus3D_);
        threeView_ = new MapDamage3DView;
        auto *threeContent = new QHBoxLayout;
        auto *modelPanel = new QVBoxLayout;
        modelPanel->addWidget(new QLabel(QStringLiteral("모델 부재")));
        auto *modelCommands = new QHBoxLayout;
        auto *showAllModelParts = new QPushButton(QStringLiteral("전체"));
        auto *hideAllModelParts = new QPushButton(QStringLiteral("해제"));
        modelCommands->addWidget(showAllModelParts);
        modelCommands->addWidget(hideAllModelParts);
        modelPanel->addLayout(modelCommands);
        modelParts3D_ = new QListWidget;
        modelParts3D_->setSelectionMode(QAbstractItemView::NoSelection);
        modelParts3D_->setFixedWidth(210);
        modelPanel->addWidget(modelParts3D_, 1);
        threeContent->addLayout(modelPanel);
        threeContent->addWidget(threeView_, 1);
        threeLayout->addLayout(threeContent, 1);
        views_->addTab(threePage_, QStringLiteral("3D 손상 검토"));
        connect(views_, &QTabWidget::currentChanged, this, [this] { refresh3D(true); });
        connect(openDamageJson3D_, &QPushButton::clicked, this, [this] { openDamageJson3D(); });
        connect(showDamageJson3D_, &QCheckBox::toggled, threeView_, &MapDamage3DView::setShowExternalDamages);
        connect(clearDamageJson3D_, &QPushButton::clicked, this, [this] {
            showDamageJson3D_->setChecked(false);
            threeView_->setExternalDamages({});
            showDamageJson3D_->setEnabled(false);
            clearDamageJson3D_->setEnabled(false);
            jsonStatus3D_->setVisible(false);
        });
        connect(show3DCloud_, &QCheckBox::toggled, threeView_, &MapDamage3DView::setShowCloud);
        connect(show3DCameras_, &QCheckBox::toggled, threeView_, &MapDamage3DView::setShowCameras);
        connect(show3DFrustum_, &QCheckBox::toggled, threeView_, &MapDamage3DView::setShowFrustum);
        connect(show3DImage_, &QCheckBox::toggled, this, [this](bool show) {
            imageOpacity3D_->setEnabled(show);
            imageMode3D_->setEnabled(show);
            threeView_->setShowImage(show);
            if (show) statusBar()->showMessage(threeView_->imageProjectionStatus(), 6000);
        });
        connect(imageMode3D_, &QComboBox::currentIndexChanged, this, [this](int index) {
            const bool all = index != 0;
            camera3D_->setEnabled(!all && camera3D_->count() > 0);
            threeView_->setSurfaceImageSelection(index == 2);
            threeView_->setAllImages(all);
        });
        threeView_->imageProjectionChanged = [this](const QString &status) {
            statusBar()->showMessage(status);
        };
        connect(imageOpacity3D_, &QSlider::valueChanged, threeView_, &MapDamage3DView::setImageOpacity);
        connect(modelOpacity3D_, &QSlider::valueChanged, threeView_, &MapDamage3DView::setModelOpacity);
        connect(wire3D_, &QCheckBox::toggled, threeView_, &MapDamage3DView::setWireframe);
        connect(modelParts3D_, &QListWidget::itemChanged, this, [this] {
            QSet<QString> visible;
            for (int row = 0; row < modelParts3D_->count(); ++row) {
                const auto *item = modelParts3D_->item(row);
                if (item->checkState() == Qt::Checked) visible.insert(item->text());
            }
            threeView_->setVisibleModelParts(visible);
        });
        auto setAllModelParts = [this](Qt::CheckState state) {
            const QSignalBlocker blocker(modelParts3D_);
            QSet<QString> visible;
            for (int row = 0; row < modelParts3D_->count(); ++row)
                modelParts3D_->item(row)->setCheckState(state);
            if (state == Qt::Checked)
                for (int row = 0; row < modelParts3D_->count(); ++row)
                    visible.insert(modelParts3D_->item(row)->text());
            threeView_->setVisibleModelParts(visible);
        };
        connect(showAllModelParts, &QPushButton::clicked, this, [setAllModelParts] {
            setAllModelParts(Qt::Checked);
        });
        connect(hideAllModelParts, &QPushButton::clicked, this, [setAllModelParts] {
            setAllModelParts(Qt::Unchecked);
        });
        connect(camera3D_, &QComboBox::currentIndexChanged, this, [this] {
            threeView_->setSelectedCamera(camera3D_->currentData().toString());
            if (show3DImage_->isChecked()) statusBar()->showMessage(threeView_->imageProjectionStatus(), 6000);
        });
        connect(fit3D, &QPushButton::clicked, threeView_, &MapDamage3DView::fit);
        threeView_->damagePicked = [this](const QString &id) {
            auto findRow = [this, &id] {
                for (int row = 0; row < items_->rowCount(); ++row)
                    if (items_->item(row, 0) && items_->item(row, 0)->data(Qt::UserRole).toString() == id)
                        return row;
                return -1;
            };
            int row = findRow();
            if (row < 0 && !isUnroll() && drawings_->count() > 0) {
                drawings_->setCurrentRow(0);
                row = findRow();
            }
            if (row >= 0) {
                items_->selectRow(row);
                items_->scrollToItem(items_->item(row, 0));
            }
        };
        split->addWidget(views_);

        auto *right = new QWidget;
        auto *rightLayout = new QVBoxLayout(right);
        rightLayout->setContentsMargins(8, 10, 16, 16);
        summary_ = new QLabel(QStringLiteral("투영 결과 없음"));
        summary_->setWordWrap(true);
        rightLayout->addWidget(summary_);
        rightLayout->addWidget(new QLabel(QStringLiteral("손상 물량표 · 폭·길이 m / 두께 mm")));
        items_ = new QTableWidget(0, 7);
        items_->setHorizontalHeaderLabels({QStringLiteral("번호"), QStringLiteral("유형"), QStringLiteral("폭(m)"),
            QStringLiteral("길이(m)"), QStringLiteral("두께(mm)"), QStringLiteral("이미지명"), QStringLiteral("비고")});
        items_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        items_->horizontalHeader()->setStretchLastSection(true);
        items_->verticalHeader()->hide();
        items_->setSelectionBehavior(QAbstractItemView::SelectRows);
        items_->setSelectionMode(QAbstractItemView::ExtendedSelection);
        items_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        connect(items_, &QTableWidget::itemSelectionChanged, this, [this] {
            if (items_->currentRow() >= 0 && items_->item(items_->currentRow(), 0)) {
                reviewObjectId_ = items_->item(items_->currentRow(), 0)->data(Qt::UserRole).toString();
                updateReviewInfo();
            }
            if (drawings_->currentItem()) refreshView(false);
            refresh3DSelection();
        });
        connect(items_, &QTableWidget::cellDoubleClicked, this, [this](int row) {
            if (row < 0 || !drawings_->currentItem() || !items_->item(row, 0)) return;
            const QString objectId = items_->item(row, 0)->data(Qt::UserRole).toString();
            if (views_->currentWidget() == threePage_) {
                threeView_->focusDamage(objectId);
                return;
            }
            if (isUnroll()) {
                QRectF bounds; bool hasPoint = false;
                const auto *sheet = engine_.unrollSheet(currentPart());
                if (!sheet) return;
                const QPointF shift = verifiedUnrollOffset(*sheet, engine_);
                for (const auto &item : batch_.items) if (item.objectId == objectId)
                    for (const auto &path : item.paths) for (const auto &world : path) {
                        QPointF point;
                        if (!sheet->point(item.faceId, world, &point)) continue;
                        const QRectF vertex(point+shift, QSizeF());
                        bounds = hasPoint ? bounds.united(vertex) : vertex; hasPoint = true;
                    }
                if (hasPoint) view_->fitInView(bounds.adjusted(-0.2, -0.2, 0.2, 0.2), Qt::KeepAspectRatio);
                return;
            }
            if (drawings_->currentItem()->data(Qt::UserRole).toString() == QStringLiteral("__MAP_SHEET__")) {
                for (const auto &item : batch_.items) if (item.objectId == objectId) {
                    for (int i = 0; i < drawings_->count(); ++i)
                        if (drawings_->item(i)->data(Qt::UserRole).toString() == item.drawingId) {
                            drawings_->setCurrentRow(i);
                            break;
                        }
                    break;
                }
            }
            const auto *drawing = engine_.drawing(drawings_->currentItem()->data(Qt::UserRole).toString());
            if (!drawing) return;
            QRectF bounds;
            bool hasPoint = false;
            for (const auto &item : batch_.items) {
                if (item.objectId != objectId) continue;
                for (const auto &path : item.paths) for (const auto &point : path) {
                    const QRectF vertex(InspectionMapEngine::drawingPoint(*drawing, point), QSizeF());
                    bounds = hasPoint ? bounds.united(vertex) : vertex;
                    hasPoint = true;
                }
            }
            if (hasPoint) view_->fitInView(bounds.adjusted(-0.2, -0.2, 0.2, 0.2), Qt::KeepAspectRatio);
        });
        items_->setMinimumHeight(220);
        rightLayout->addWidget(items_, 2);
        auto *detailScroll = new QScrollArea;
        detailScroll->setWidgetResizable(true);
        detailScroll->setFrameShape(QFrame::NoFrame);
        auto *detailPanel = new QWidget;
        auto *detailLayout = new QVBoxLayout(detailPanel);
        detailLayout->setContentsMargins(0, 6, 0, 0);
        auto *quantityNote = new QLabel(QStringLiteral("* 두께는 영상 추정치이며 실측 개구폭이 아닙니다."));
        quantityNote->setWordWrap(true);
        detailLayout->addWidget(quantityNote);
        auto *groupBox = new QGroupBox(QStringLiteral("손상 묶기"));
        auto *groupLayout = new QHBoxLayout(groupBox);
        auto *duplicate = new QPushButton(QStringLiteral("동일 손상"));
        duplicate->setToolTip(QStringLiteral("여러 영상의 같은 손상을 대표 한 건으로 표시"));
        connect(duplicate, &QPushButton::clicked, this, [this] { groupSelected(QStringLiteral("DUPLICATE")); });
        groupLayout->addWidget(duplicate);
        auto *connected = new QPushButton(QStringLiteral("이어짐"));
        connected->setToolTip(QStringLiteral("선택한 균열 조각의 원래 선을 유지하고 한 건으로 묶기"));
        connect(connected, &QPushButton::clicked, this, [this] { groupSelected(QStringLiteral("CONNECTED")); });
        groupLayout->addWidget(connected);
        auto *ungroup = new QPushButton(QStringLiteral("묶음 해제"));
        connect(ungroup, &QPushButton::clicked, this, [this] { ungroupSelected(); });
        groupLayout->addWidget(ungroup);
        detailLayout->addWidget(groupBox);
        auto *reviewBox = new QGroupBox(QStringLiteral("투영 판정"));
        auto *reviewLayout = new QVBoxLayout(reviewBox);
        reviewInfo_ = new QLabel(QStringLiteral("손상을 선택하십시오."));
        reviewInfo_->setWordWrap(true); reviewInfo_->setMinimumHeight(76); reviewLayout->addWidget(reviewInfo_);
        auto *decisionRow = new QHBoxLayout;
        for (const auto &command : {QStringLiteral("제외"), QStringLiteral("보류"), QStringLiteral("되돌리기")}) {
            auto *button = new QPushButton(command);
            connect(button, &QPushButton::clicked, this, [this, command] {
                saveReviewDecision(command == QStringLiteral("제외") ? QStringLiteral("EXCLUDED") :
                    command == QStringLiteral("보류") ? QStringLiteral("DEFERRED") : QStringLiteral("RESET"));
            });
            decisionRow->addWidget(button);
        }
        reviewLayout->addLayout(decisionRow); detailLayout->addWidget(reviewBox);
        auto *exportBox = new QGroupBox(QStringLiteral("내보내기"));
        auto *exportLayout = new QVBoxLayout(exportBox);
        auto *exportButton = new QPushButton(QStringLiteral("부재 망도 PDF·물량표"));
        connect(exportButton, &QPushButton::clicked, this, [this] { exportPart(); });
        exportLayout->addWidget(exportButton);
        auto *htmlButton = new QPushButton(QStringLiteral("부재 망도 HTML"));
        connect(htmlButton, &QPushButton::clicked, this, [this] { exportPartHtml(); });
        exportLayout->addWidget(htmlButton);
        auto *excelButton = new QPushButton(QStringLiteral("손상 물량 Excel"));
        connect(excelButton, &QPushButton::clicked, this, [this] { exportPartXlsx(); });
        exportLayout->addWidget(excelButton);
        auto *jsonButton = new QPushButton(QStringLiteral("전체 3D 손상 JSON"));
        connect(jsonButton, &QPushButton::clicked, this, [this] { exportModelDamageJson(); });
        exportLayout->addWidget(jsonButton);
        auto *cameraButton = new QPushButton(QStringLiteral("카메라·보정 영상 내보내기"));
        connect(cameraButton, &QPushButton::clicked, this, [this] { exportCameraProjection(); });
        exportLayout->addWidget(cameraButton);
        detailLayout->addWidget(exportBox);
        detailLayout->addStretch();
        detailScroll->setWidget(detailPanel);
        rightLayout->addWidget(detailScroll, 1);
        split->addWidget(right);
        split->setStretchFactor(0, 0); split->setStretchFactor(1, 1); split->setStretchFactor(2, 0);
        split->setSizes({230, 760, 650});
        layout->addWidget(split, 1);
        setCentralWidget(root);
        setStyleSheet(QStringLiteral(
            "QMainWindow,QWidget { background:#f4f7f8; color:#173044; font-size:14px; }"
            "QLabel#title { background:#243b4e; color:white; font-size:22px; font-weight:700; padding:18px 22px; }"
            "QListWidget,QTableWidget,QGraphicsView { background:white; border:1px solid #cbd6db; }"
            "QTabBar::tab { background:#e7eef0; border:1px solid #cbd6db; padding:8px 15px; }"
            "QTabBar::tab:selected { background:white; color:#0f766e; border-bottom:3px solid #0f766e; font-weight:bold; }"
            "QListWidget::item:selected,QTableWidget::item:selected { background:#b8e9dc; color:#143b34; }"
            "QPushButton,QComboBox { background:white; border:1px solid #b9cbd0; padding:7px 12px; }"
            "QPushButton:hover { background:#e6f2ef; }"
            "QPushButton#primary { background:#137c70; color:white; border-color:#137c70; }"));
        if (!projectDb_.isEmpty()) openProject();
    }

    void runForBatch() { runProjection(false); }
    void show3DForCapture(bool overlays, bool allImages = false, bool singleImage = false,
                          bool surfaceImages = false) {
        views_->setCurrentWidget(threePage_);
        if (allImages || surfaceImages) {
            imageMode3D_->setCurrentIndex(surfaceImages ? 2 : 1);
            show3DImage_->setChecked(true);
        }
        if (singleImage) show3DImage_->setChecked(true);
        if (overlays) {
            show3DCloud_->setChecked(true);
            show3DCameras_->setChecked(true);
            show3DFrustum_->setChecked(true);
        }
    }
    bool all3DImagesReady() const { return threeView_->allImagesReady(); }
    void setMode(const QString &mode) { mode_->setCurrentIndex(mode == QStringLiteral("unroll") ? 1 : 0); }
    void exportForBatch(const QString &part, const QString &path) { writePartPdf(part, path); }
    bool exportHtmlForBatch(const QString &part, const QString &path) { return writePartHtml(part, path); }
    bool exportXlsxForBatch(const QString &part, const QString &path) {
        const auto *sheet = isUnroll() ? engine_.unrollSheet(part) : nullptr;
        return writeXlsx(path, numberedDamages(batch_, part, sheet));
    }

private:
    bool isUnroll() const { return mode_->currentData().toString() == QStringLiteral("unroll"); }
    QString currentPart() const { return parts_->currentItem() ? parts_->currentItem()->data(Qt::UserRole).toString() : QString(); }
    bool openProject() {
        QString poseSchemaError;
        if (!ConversionCore::ensureSchema(projectDb_, &poseSchemaError)) {
            QMessageBox::warning(this, QStringLiteral("프로젝트 열기 실패"), poseSchemaError);
            return false;
        }
        projectLabel_->setText(QFileInfo(projectDb_).absolutePath());
        const QString connection = QStringLiteral("map-editor-discovery");
        QString root;
        {
            auto db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
            db.setDatabaseName(projectDb_);
            if (!db.open()) { QMessageBox::warning(this, QStringLiteral("프로젝트 열기 실패"), db.lastError().text()); return false; }
            QSqlQuery query(db);
            query.prepare(QStringLiteral("SELECT inspection_id,model_root FROM registration_result "
                "WHERE active=1 AND review_status='CONFIRMED' AND (?='' OR inspection_id=?) "
                "ORDER BY confirmed_at DESC LIMIT 1"));
            const QString scope = inspectionId_.isEmpty() ? QStringLiteral("") : inspectionId_;
            query.addBindValue(scope); query.addBindValue(scope);
            if (query.exec() && query.next()) {
                inspectionId_ = query.value(0).toString(); root = query.value(1).toString();
            }
            db.close();
        }
        QSqlDatabase::removeDatabase(connection);
        if (root.isEmpty()) {
            QMessageBox::information(this, QStringLiteral("정합 결과 필요"),
                QStringLiteral("검토 확정된 모델 정합 결과가 있어야 망도 작업을 시작할 수 있습니다."));
            return false;
        }
        modelRoot_ = root;
        QString error;
        if (!engine_.load(root, &error)) {
            QMessageBox::warning(this, QStringLiteral("모델·도면 읽기 실패"), error); return false;
        }
        if (auto *model = qobject_cast<QStandardItemModel *>(mode_->model()))
            model->item(1)->setEnabled(!engine_.unrollSheets().isEmpty());
        if (engine_.unrollSheets().isEmpty() && isUnroll()) mode_->setCurrentIndex(0);
        QList<DamageDataset> datasets;
        if (!DamageStore::datasets(projectDb_, inspectionId_, &datasets, &error)) {
            QMessageBox::warning(this, QStringLiteral("데이터 세트 읽기 실패"), error); return false;
        }
        dataset_->blockSignals(true); dataset_->clear();
        for (const auto &dataset : datasets)
            dataset_->addItem(QStringLiteral("%1 · %2장").arg(dataset.name).arg(dataset.imageCount), dataset.id);
        dataset_->blockSignals(false);
        loadBatch();
        statusBar()->showMessage(QStringLiteral("모델 %1개 부재 · 방향도 %2개")
            .arg(engine_.parts().size()).arg(engine_.drawings().size()), 5000);
        return true;
    }

    void orientDrawings() {
        QHash<QString, QVector3D> cameraOrigins, drawingSums, faceSums;
        QHash<QString, int> drawingCounts, faceCounts;
        if (dataset_->currentIndex() >= 0 && !batch_.registrationId.isEmpty()) {
            const QString connection = QStringLiteral("map-editor-drawing-view");
            {
                auto db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
                db.setDatabaseName(projectDb_);
                if (db.open()) {
                    QSqlQuery poses(db);
                    poses.prepare(QStringLiteral("SELECT i.image_id,p.x_m,p.y_m,p.z_m,p.registration_id FROM image i "
                        "JOIN camera_pose p ON p.image_id=i.image_id WHERE i.dataset_id=? "
                        "AND p.pose_stage='MODEL_ALIGNED' AND p.status='VALID'"));
                    poses.addBindValue(dataset_->currentData().toString());
                    if (poses.exec()) while (poses.next()) {
                        if (poses.value(4).toString() != batch_.registrationId)
                            continue;
                        if (poses.value(1).isNull() || poses.value(2).isNull() || poses.value(3).isNull()) continue;
                        cameraOrigins.insert(poses.value(0).toString(),
                            QVector3D(float(poses.value(1).toDouble()), float(poses.value(2).toDouble()),
                                      float(poses.value(3).toDouble())));
                    }
                    db.close();
                }
            }
            QSqlDatabase::removeDatabase(connection);
        }
        for (const auto &item : batch_.items) {
            if (item.status != QStringLiteral("PROJECTED") || !cameraOrigins.contains(item.imageId))
                continue;
            const QVector3D camera = cameraOrigins.value(item.imageId);
            if (!item.drawingId.isEmpty()) {
                drawingSums[item.drawingId] += camera;
                ++drawingCounts[item.drawingId];
            }
            if (!item.faceId.isEmpty()) {
                faceSums[item.faceId] += camera;
                ++faceCounts[item.faceId];
            }
        }
        for (auto it = drawingSums.begin(); it != drawingSums.end(); ++it)
            it.value() /= float(drawingCounts.value(it.key()));
        for (auto it = faceSums.begin(); it != faceSums.end(); ++it)
            it.value() /= float(faceCounts.value(it.key()));
        engine_.orientToCameras(drawingSums, faceSums);
    }

    void loadBatch() {
        batch_ = {};
        if (!projectDb_.isEmpty() && !inspectionId_.isEmpty() && dataset_->currentIndex() >= 0) {
            QString error;
            if (!InspectionMapWorkflow::active(projectDb_, inspectionId_, dataset_->currentData().toString(),
                                               &batch_, &error)) statusBar()->showMessage(error);
        }
        orientDrawings();
        refreshParts();
        updateReviewInfo();
        refresh3D(true);
    }

    void refresh3D(bool reload) {
        if (!threeView_ || views_->currentWidget() != threePage_) return;
        if (projectDb_.isEmpty() || modelRoot_.isEmpty() || dataset_->currentIndex() < 0) {
            threeStatus_->setText(QStringLiteral("프로젝트와 데이터 세트를 선택하십시오."));
            return;
        }
        const QString datasetId = dataset_->currentData().toString();
        const bool first3DView = loaded3DProject_ != projectDb_ || loaded3DDataset_ != datasetId;
        if (reload || loaded3DRun_ != batch_.runId || loaded3DDataset_ != datasetId ||
            loaded3DProject_ != projectDb_) {
            QString error;
            QApplication::setOverrideCursor(Qt::WaitCursor);
            const bool ok = threeView_->load(projectDb_, inspectionId_, datasetId, modelRoot_, batch_, &error);
            QApplication::restoreOverrideCursor();
            if (!ok) { threeStatus_->setText(QStringLiteral("3D 모델 읽기 실패: ") + error); return; }
            if (first3DView) {
                showDamageJson3D_->setChecked(false);
                threeView_->setExternalDamages({});
                showDamageJson3D_->setEnabled(false);
                clearDamageJson3D_->setEnabled(false);
                jsonStatus3D_->setVisible(false);
            }
            const QStringList modelIds = threeView_->modelPartIds();
            QStringList listedIds;
            QSet<QString> checkedIds;
            for (int row = 0; row < modelParts3D_->count(); ++row) {
                const auto *item = modelParts3D_->item(row);
                listedIds.append(item->text());
                if (item->checkState() == Qt::Checked) checkedIds.insert(item->text());
            }
            if (first3DView || listedIds != modelIds) {
                const QSignalBlocker blocker(modelParts3D_);
                modelParts3D_->clear();
                for (const auto &id : modelIds) {
                    auto *item = new QListWidgetItem(id, modelParts3D_);
                    item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
                    item->setCheckState(first3DView || listedIds.isEmpty() || checkedIds.contains(id) ?
                        Qt::Checked : Qt::Unchecked);
                }
            }
            QSet<QString> visibleModelParts;
            for (int row = 0; row < modelParts3D_->count(); ++row)
                if (modelParts3D_->item(row)->checkState() == Qt::Checked)
                    visibleModelParts.insert(modelParts3D_->item(row)->text());
            threeView_->setVisibleModelParts(visibleModelParts);
            loaded3DRun_ = batch_.runId;
            loaded3DDataset_ = datasetId;
            loaded3DProject_ = projectDb_;
            const auto names = threeView_->cameraNames();
            const auto ids = threeView_->cameraIds();
            const QString previousCamera = first3DView ? QString() : camera3D_->currentData().toString();
            {
                const QSignalBlocker blocker(camera3D_);
                camera3D_->clear();
                for (int i = 0; i < names.size(); ++i) camera3D_->addItem(names[i], ids[i]);
                const int previousIndex = camera3D_->findData(previousCamera);
                if (previousIndex >= 0) camera3D_->setCurrentIndex(previousIndex);
            }
            threeView_->setSelectedCamera(camera3D_->currentData().toString());
            camera3D_->setEnabled(!names.isEmpty() && imageMode3D_->currentIndex() == 0);
            show3DCameras_->setEnabled(!names.isEmpty());
            show3DFrustum_->setEnabled(!names.isEmpty());
            show3DImage_->setEnabled(!names.isEmpty());
            if (show3DCloud_->isChecked()) threeView_->setShowCloud(true);
            if (show3DCameras_->isChecked()) threeView_->setShowCameras(true);
            if (show3DFrustum_->isChecked()) threeView_->setShowFrustum(true);
        }
        const int projected = std::count_if(batch_.items.cbegin(), batch_.items.cend(),
            [](const auto &item) { return item.status == QStringLiteral("PROJECTED") &&
                                            item.reviewState != QStringLiteral("DEFERRED"); });
        threeStatus_->setText(threeView_->stale() ?
            QStringLiteral("정합 결과가 변경되었습니다. 3D 손상을 표시하려면 손상 3D 투영을 다시 실행하십시오.") :
            batch_.runId.isEmpty() ? QStringLiteral("투영 결과가 없습니다. 손상 3D 투영을 실행하십시오.") :
            QStringLiteral("모델 좌표계 · 투영 손상 %1건 · 정합 %2")
                .arg(projected).arg(batch_.registrationId.left(8)));
        refresh3DParts();
        refresh3DSelection();
        if (first3DView) threeView_->fit();
    }

    void refresh3DParts() {
        if (!threeView_ || views_->currentWidget() != threePage_) return;
        QStringList parts;
        if (isUnroll()) {
            if (const auto *sheet = engine_.unrollSheet(currentPart())) parts = sheet->parts;
        } else if (!currentPart().startsWith(QStringLiteral("__")) && !currentPart().isEmpty()) {
            parts.append(currentPart());
        }
        threeView_->setParts(parts);
    }

    void refresh3DSelection() {
        if (!threeView_ || views_->currentWidget() != threePage_) return;
        threeView_->setSelectedDamages(selectedDamageIds());
        const ProjectedDamage *item = reviewItem();
        if (!item && items_->rowCount() > 0 && items_->item(0, 0)) {
            const QString id = items_->item(0, 0)->data(Qt::UserRole).toString();
            const auto found = std::find_if(batch_.items.cbegin(), batch_.items.cend(),
                [&](const auto &candidate) { return candidate.objectId == id; });
            if (found != batch_.items.cend()) item = &*found;
        }
        if (!item) return;
        const int camera = camera3D_->findData(item->imageId);
        if (camera >= 0) camera3D_->setCurrentIndex(camera);
    }

    void groupSelected(const QString &kind) {
        if (!items_->selectionModel()) return;
        QStringList ids, labels;
        for (const auto &index : items_->selectionModel()->selectedRows()) {
            const auto *cell = items_->item(index.row(), 0);
            if (!cell) continue;
            const QString id = cell->data(Qt::UserRole).toString();
            const auto found = std::find_if(batch_.items.cbegin(), batch_.items.cend(),
                [&](const auto &item) { return item.objectId == id; });
            if (found == batch_.items.cend()) continue;
            ids.append(id);
            labels.append(QStringLiteral("%1 · %2").arg(found->imageName, id.left(8)));
        }
        if (ids.size() < 2) {
            QMessageBox::information(this, QStringLiteral("손상 선택"),
                QStringLiteral("Ctrl 또는 Shift로 손상을 두 건 이상 선택하십시오.")); return;
        }
        bool chosen = false;
        const QString label = QInputDialog::getItem(this, QStringLiteral("대표 손상 선택"),
            kind == QStringLiteral("CONNECTED") ?
                QStringLiteral("묶음의 대표 번호로 사용할 균열을 선택하십시오. 원래 선은 모두 유지됩니다.") :
                QStringLiteral("망도에 표시할 대표 영상의 손상을 선택하십시오."),
            labels, 0, false, &chosen);
        if (!chosen) return;
        const QString representative = ids[labels.indexOf(label)];
        QString error;
        if (!InspectionMapWorkflow::group(projectDb_, batch_.runId, ids, representative, kind, &error)) {
            QMessageBox::warning(this, QStringLiteral("손상 묶기 실패"), error); return;
        }
        reviewObjectId_ = representative;
        loadBatch();
        statusBar()->showMessage(QStringLiteral("원본 %1건을 최종 손상 한 건으로 묶었습니다.").arg(ids.size()), 6000);
    }

    void ungroupSelected() {
        const auto *item = reviewItem();
        if (!item || item->groupId.isEmpty()) {
            QMessageBox::information(this, QStringLiteral("묶음 선택"),
                QStringLiteral("묶인 대표 손상을 선택하십시오.")); return;
        }
        QString error;
        if (!InspectionMapWorkflow::ungroup(projectDb_, batch_.runId, item->groupId, &error)) {
            QMessageBox::warning(this, QStringLiteral("묶음 해제 실패"), error); return;
        }
        loadBatch();
        statusBar()->showMessage(QStringLiteral("묶음을 해제했습니다. 수동으로 그린 최종 선은 되돌리기로 초기화할 수 있습니다."), 6000);
    }

    const ProjectedDamage *reviewItem() const {
        for (const auto &item : batch_.items) if (item.objectId == reviewObjectId_) return &item;
        return nullptr;
    }

    void updateReviewInfo() {
        const auto *item = reviewItem();
        if (!item) { reviewInfo_->setText(QStringLiteral("손상을 선택하십시오.")); return; }
        reviewInfo_->setText(QStringLiteral("%1 · %2\n%3\n판정: %4")
            .arg(item->imageName, typeLabel(item->type), item->reason,
                 item->reviewState.isEmpty() ? QStringLiteral("미검토") :
                 item->reviewState == QStringLiteral("EXCLUDED") ? QStringLiteral("제외") :
                 item->reviewState == QStringLiteral("DEFERRED") ? QStringLiteral("보류") : QStringLiteral("알 수 없음")));
        if (!item->groupId.isEmpty()) {
            QStringList images;
            for (const auto &name : item->sourceImageNames)
                if (!images.contains(name)) images.append(name);
            reviewInfo_->setText(reviewInfo_->text() + QStringLiteral("\n%1 · 원본 객체 %2건 · 영상 %3")
                .arg(item->groupKind == QStringLiteral("CONNECTED") ? QStringLiteral("이어진 손상") :
                     QStringLiteral("중복 관측"))
                .arg(item->sourceObjectIds.size()).arg(images.join(QStringLiteral(", "))));
        }
        showReviewImage(*item);
    }

    void showReviewImage(const ProjectedDamage &item) {
        if (currentPart() != QStringLiteral("__REVIEW__") &&
            currentPart() != QStringLiteral("__EXCLUDED__")) return;
        QList<DamageImage> images;
        QString error;
        if (!DamageStore::images(projectDb_, dataset_->currentData().toString(), &images, &error)) return;
        const auto imageIt = std::find_if(images.cbegin(), images.cend(), [&](const auto &image) {
            return image.id == item.imageId;
        });
        if (imageIt == images.cend()) return;
        QImageReader reader(imageIt->path);
        reader.setAutoTransform(true);
        const QTransform orientation = previewOrientation(reader.transformation(),
            QSize(imageIt->width, imageIt->height));
        const QImage pixels = reader.read();
        if (pixels.isNull()) { statusBar()->showMessage(QStringLiteral("검토 영상 없음: ") + imageIt->path); return; }
        scene_->clear();
        scene_->addPixmap(QPixmap::fromImage(pixels))->setZValue(-1);
        QRectF focus;
        QList<DamageObject> objects;
        if (DamageStore::objects(projectDb_, imageIt->resultId, &objects, &error))
            for (const auto &object : objects) if (object.id == item.objectId) {
                auto addPixels = [this, &orientation](const QJsonArray &pixels, bool closed) {
                    QPainterPath path;
                    for (int i = 0; i < pixels.size(); ++i) {
                        const auto point = pixels[i].toArray();
                        if (point.size() < 2) continue;
                        const QPointF xy(point[0].toDouble(), point[1].toDouble());
                        if (path.isEmpty()) path.moveTo(xy); else path.lineTo(xy);
                    }
                    if (closed) path.closeSubpath();
                    scene_->addPath(orientation.map(path), QPen(QColor(235, 65, 52), 3))->setZValue(2);
                };
                for (const auto &line : object.geometry.value(QStringLiteral("lines")).toArray())
                    addPixels(line.toArray(), false);
                for (const auto &ring : object.geometry.value(QStringLiteral("polygon")).toArray())
                    addPixels(ring.toArray(), true);
                for (const auto &region : object.geometry.value(QStringLiteral("regions")).toArray())
                    for (const auto &ring : region.toObject().value(QStringLiteral("polygon")).toArray())
                        addPixels(ring.toArray(), true);
                if (object.bbox.size() == 4) {
                    const QRectF box(QPointF(object.bbox[0].toDouble(), object.bbox[1].toDouble()),
                                     QPointF(object.bbox[2].toDouble(), object.bbox[3].toDouble()));
                    QPainterPath outline; outline.addRect(box.normalized());
                    const QPainterPath mapped = orientation.map(outline);
                    focus = mapped.boundingRect();
                    scene_->addPath(mapped,
                                    QPen(QColor(0, 210, 110), 2, Qt::DashLine))->setZValue(3);
                }
                break;
            }
        scene_->setSceneRect(QRectF(QPointF(0, 0), pixels.size()));
        drawingTitle_->setText(item.imageName + QStringLiteral(" · 투영 검토"));
        if (focus.isValid() && !focus.isEmpty())
            view_->fitInView(focus.adjusted(-300, -300, 300, 300).intersected(scene_->sceneRect()),
                             Qt::KeepAspectRatio);
        else view_->fit();
    }

    void saveReviewDecision(const QString &decision) {
        if (!reviewItem()) {
            QMessageBox::information(this, QStringLiteral("손상 선택"), QStringLiteral("검토할 손상을 먼저 선택하십시오.")); return;
        }
        QString error;
        if (!InspectionMapWorkflow::review(projectDb_, batch_.runId, reviewObjectId_, decision, &error)) {
            QMessageBox::warning(this, QStringLiteral("검토 저장 실패"), error); return;
        }
        loadBatch();
        statusBar()->showMessage(QStringLiteral("검토 판정을 저장했습니다."), 5000);
    }

    void runProjection(bool notify = true) {
        if (dataset_->currentIndex() < 0) {
            QMessageBox::information(this, QStringLiteral("데이터 세트 필요"),
                QStringLiteral("손상 결과가 등록된 데이터 세트를 선택하십시오.")); return;
        }
        if (std::any_of(batch_.items.cbegin(), batch_.items.cend(),
                        [](const auto &item) { return !item.groupId.isEmpty(); }) &&
            QMessageBox::question(this, QStringLiteral("수동 묶음 재검토"),
                QStringLiteral("3D 투영을 다시 실행하면 현재 손상 묶음은 새 결과에 적용되지 않습니다. 계속하시겠습니까?"))
                != QMessageBox::Yes) return;
        QString error;
        QApplication::setOverrideCursor(Qt::WaitCursor);
        ProjectionBatch next;
        const bool ok = InspectionMapWorkflow::run(projectDb_, inspectionId_, dataset_->currentData().toString(),
                                                   engine_, &next, &error);
        QApplication::restoreOverrideCursor();
        if (!ok) { QMessageBox::warning(this, QStringLiteral("투영 실패"), error); return; }
        batch_ = std::move(next);
        refreshParts();
        for (int row = 0; row < parts_->count(); ++row) {
            const QString part = parts_->item(row)->data(Qt::UserRole).toString();
            const auto *sheet = isUnroll() ? engine_.unrollSheet(part) : nullptr;
            if (std::any_of(batch_.items.cbegin(), batch_.items.cend(), [&](const auto &item) {
                return (sheet ? sheet->parts.contains(item.partId) &&
                    (sheet->side == QStringLiteral("GEN") ||
                     item.faceId.section(QLatin1Char('-'), 4, 4) == sheet->side) : item.partId == part) &&
                    item.status == QStringLiteral("PROJECTED");
            })) { parts_->setCurrentRow(row); break; }
        }
        for (int row = 0; row < drawings_->count(); ++row) {
            const QString drawing = drawings_->item(row)->data(Qt::UserRole).toString();
            if (std::any_of(batch_.items.cbegin(), batch_.items.cend(), [&](const auto &item) {
                return item.drawingId == drawing && item.status == QStringLiteral("PROJECTED");
            })) { drawings_->setCurrentRow(row); break; }
        }
        int done = 0, review = 0;
        for (const auto &item : batch_.items)
            item.status == QStringLiteral("PROJECTED") ? ++done : ++review;
        if (notify) QMessageBox::information(this, QStringLiteral("투영 완료"),
            QStringLiteral("도면 투영 %1건 · 확인 필요/불가 %2건\n검토 확정된 채택 손상만 처리했습니다.")
                .arg(done).arg(review));
    }

    void refreshParts() {
        const QString previous = parts_->currentItem() ? parts_->currentItem()->data(Qt::UserRole).toString() : QString();
        parts_->blockSignals(true); parts_->clear();
        if (isUnroll()) for (const auto &sheet : engine_.unrollSheets()) {
            const int count = std::count_if(batch_.items.cbegin(), batch_.items.cend(), [&](const auto &item) {
                return sheet.parts.contains(item.partId) &&
                    (sheet.side == QStringLiteral("GEN") ||
                     item.faceId.section(QLatin1Char('-'), 4, 4) == sheet.side) &&
                    item.status == QStringLiteral("PROJECTED");
            });
            auto *entry = new QListWidgetItem(QStringLiteral("%1 · %2 · %3구간 · %4건")
                .arg(sheet.series).arg(sheet.side == QStringLiteral("EX") ? QStringLiteral("외측") :
                    sheet.side == QStringLiteral("IN") ? QStringLiteral("내측") : QStringLiteral("무구분"))
                .arg(sheet.parts.size()).arg(count));
            entry->setData(Qt::UserRole, sheet.id);
            parts_->addItem(entry);
        }
        else for (const auto &part : engine_.parts()) {
            const int count = std::count_if(batch_.items.cbegin(), batch_.items.cend(),
                [&](const auto &item) { return item.partId == part; });
            auto *item = new QListWidgetItem(QStringLiteral("%1  ·  %2건").arg(part).arg(count));
            item->setData(Qt::UserRole, part);
            parts_->addItem(item);
        }
        const int unresolved = std::count_if(batch_.items.cbegin(), batch_.items.cend(),
            [](const auto &item) { return item.status != QStringLiteral("PROJECTED") &&
                item.status != QStringLiteral("EXCLUDED"); });
        if (unresolved > 0 && !isUnroll()) {
            auto *item = new QListWidgetItem(QStringLiteral("확인 필요  ·  %1건").arg(unresolved));
            item->setData(Qt::UserRole, QStringLiteral("__REVIEW__"));
            item->setForeground(QColor(145, 91, 15));
            parts_->addItem(item);
        }
        const int excluded = std::count_if(batch_.items.cbegin(), batch_.items.cend(),
            [](const auto &item) { return item.status == QStringLiteral("EXCLUDED"); });
        if (excluded > 0 && !isUnroll()) {
            auto *item = new QListWidgetItem(QStringLiteral("검토 제외  ·  %1건").arg(excluded));
            item->setData(Qt::UserRole, QStringLiteral("__EXCLUDED__")); parts_->addItem(item);
        }
        parts_->blockSignals(false);
        int row = 0;
        for (int i = 0; i < parts_->count(); ++i)
            if (parts_->item(i)->data(Qt::UserRole).toString() == previous) { row = i; break; }
        if (previous.isEmpty() && !batch_.items.isEmpty()) {
            for (int i = 0; i < parts_->count(); ++i) {
                const QString part = parts_->item(i)->data(Qt::UserRole).toString();
                if (std::any_of(batch_.items.cbegin(), batch_.items.cend(), [&](const auto &item) {
                    if (item.status != QStringLiteral("PROJECTED")) return false;
                    if (isUnroll()) {
                        const auto *sheet = engine_.unrollSheet(part);
                        return sheet && sheet->parts.contains(item.partId);
                    }
                    return item.partId == part;
                })) { row = i; break; }
            }
        }
        if (parts_->count() > 0) parts_->setCurrentRow(row);
        const int done = std::count_if(batch_.items.cbegin(), batch_.items.cend(),
            [](const auto &item) { return item.status == QStringLiteral("PROJECTED"); });
        summary_->setText(QStringLiteral("채택 손상 %1건 · 투영 %2건 · 확인 필요/불가 %3건 · 제외 %4건")
            .arg(batch_.items.size()).arg(done).arg(unresolved).arg(excluded));
    }

    void refreshDrawings() {
        const QString part = currentPart();
        drawings_->blockSignals(true); drawings_->clear();
        if (part == QStringLiteral("__REVIEW__") || part == QStringLiteral("__EXCLUDED__")) {
            drawings_->blockSignals(false);
            scene_->clear(); drawingTitle_->setText(part == QStringLiteral("__REVIEW__") ?
                QStringLiteral("확인 필요") : QStringLiteral("검토 제외"));
            fillItems(part, true);
            return;
        }
        if (isUnroll() && !part.isEmpty()) {
            auto *item = new QListWidgetItem(QStringLiteral("구간 전체 전개"));
            item->setData(Qt::UserRole, QStringLiteral("__UNROLL__"));
            drawings_->addItem(item);
            drawings_->blockSignals(false);
            drawings_->setCurrentRow(0);
            return;
        }
        if (!part.isEmpty()) {
            auto *item = new QListWidgetItem(QStringLiteral("전체 배치"));
            item->setData(Qt::UserRole, QStringLiteral("__MAP_SHEET__"));
            drawings_->addItem(item);
        }
        for (const auto &drawing : engine_.drawings()) {
            if (drawing.partId != part) continue;
            auto *item = new QListWidgetItem(drawing.id.mid(part.size() + 1));
            item->setData(Qt::UserRole, drawing.id);
            drawings_->addItem(item);
        }
        drawings_->blockSignals(false);
        if (drawings_->count() > 0) drawings_->setCurrentRow(0);
        else { scene_->clear(); items_->setRowCount(0); }
    }

    void fillItems(const QString &drawingId, bool unresolvedOnly = false) {
        items_->blockSignals(true); items_->setRowCount(0);
        const auto *sheet = drawingId == QStringLiteral("__UNROLL__") ? engine_.unrollSheet(currentPart()) : nullptr;
        const auto *drawing = engine_.drawing(drawingId);
        const auto numbered = numberedDamages(batch_, drawing ? drawing->partId : currentPart(), sheet);
        QVector<const ProjectedDamage *> visible;
        for (const auto &item : batch_.items) {
            if (unresolvedOnly ? (drawingId == QStringLiteral("__EXCLUDED__") ?
                    item.status != QStringLiteral("EXCLUDED") :
                    item.status == QStringLiteral("PROJECTED") || item.status == QStringLiteral("EXCLUDED")) :
                sheet ? (!sheet->parts.contains(item.partId) ||
                         (sheet->side != QStringLiteral("GEN") &&
                          item.faceId.section(QLatin1Char('-'), 4, 4) != sheet->side)) :
                drawingId == QStringLiteral("__MAP_SHEET__") ? item.partId != currentPart() : item.drawingId != drawingId)
                continue;
            visible.append(&item);
        }
        std::sort(visible.begin(), visible.end(), [&](const auto *a, const auto *b) {
            const int aNumber = damageNumber(numbered, *a);
            const int bNumber = damageNumber(numbered, *b);
            if (aNumber && bNumber) return aNumber < bNumber;
            if (aNumber != bNumber) return aNumber > 0;
            if (a->imageName != b->imageName) return a->imageName < b->imageName;
            return a->objectId < b->objectId;
        });
        for (const auto *visibleItem : visible) {
            const auto &item = *visibleItem;
            const int row = items_->rowCount(); items_->insertRow(row);
            const int number = damageNumber(numbered, item);
            items_->setItem(row, 0, new QTableWidgetItem(number > 0 ? QString::number(number) : QStringLiteral("—")));
            items_->setItem(row, 1, new QTableWidgetItem(typeLabel(item.type)));
            const bool excluded = sheet && item.status == QStringLiteral("PROJECTED") &&
                std::none_of(sheet->faces.cbegin(), sheet->faces.cend(),
                    [&](const auto &face) { return face.faceId == item.faceId; });
            const bool measured = item.status == QStringLiteral("PROJECTED");
            items_->setItem(row, 2, new QTableWidgetItem(metreLabel(measured ? item.boxWidthMm : 0)));
            items_->setItem(row, 3, new QTableWidgetItem(metreLabel(measured ? item.boxLengthMm : 0)));
            items_->setItem(row, 4, new QTableWidgetItem(dimensionLabel(measured ? item.crackP90Mm : 0)));
            items_->setItem(row, 5, new QTableWidgetItem(item.imageName));
            const QString note = !item.groupId.isEmpty() ?
                QStringLiteral("%1 · 원본 %2건").arg(item.groupKind == QStringLiteral("CONNECTED") ?
                    QStringLiteral("이어짐") : QStringLiteral("동일 손상")).arg(item.sourceObjectIds.size()) :
                excluded ? QStringLiteral("전개 제외") :
                item.reviewState == QStringLiteral("DEFERRED") ? QStringLiteral("보류") : statusLabel(item.status);
            items_->setItem(row, 6, new QTableWidgetItem(note));
            for (int col = 0; col < 7; ++col) {
                items_->item(row, col)->setData(Qt::UserRole, item.objectId);
                items_->item(row, col)->setToolTip(item.imageName + QStringLiteral("\n") +
                    item.faceId + QStringLiteral("\n") + item.reason +
                    (item.sourceImageNames.isEmpty() ? QString() :
                     QStringLiteral("\n근거 영상: ") + item.sourceImageNames.join(QStringLiteral(", "))));
            }
        }
        items_->blockSignals(false);
    }

    QSet<QString> selectedDamageIds() const {
        QSet<QString> ids;
        for (const auto &index : items_->selectionModel()->selectedRows())
            if (auto *cell = items_->item(index.row(), 0))
                ids.insert(cell->data(Qt::UserRole).toString());
        return ids;
    }

    void clearDamageSelection() {
        reviewObjectId_.clear();
        items_->clearSelection();
        updateReviewInfo();
        refreshView(false);
    }

    void selectDamageInArea(const QRect &area) {
        const QSet<QString> hits = damageIdsInArea(scene_, view_, area);
        if (hits.isEmpty()) { clearDamageSelection(); return; }
        int matched = 0;
        {
            const QSignalBlocker blocker(items_);
            for (int row = 0; row < items_->rowCount(); ++row) {
                auto *cell = items_->item(row, 0);
                if (!cell || !hits.contains(cell->data(Qt::UserRole).toString())) continue;
                items_->selectionModel()->select(items_->model()->index(row, 0),
                    QItemSelectionModel::Select | QItemSelectionModel::Rows);
                reviewObjectId_ = cell->data(Qt::UserRole).toString();
                ++matched;
            }
        }
        if (matched > 0) {
            updateReviewInfo();
            refreshView(false);
            statusBar()->showMessage(QStringLiteral("손상 %1건 선택 · 총 %2건 선택")
                .arg(matched).arg(selectedDamageIds().size()), 4000);
        }
    }

    void refreshView(bool fit = true) {
        const QString id = drawings_->currentItem() ? drawings_->currentItem()->data(Qt::UserRole).toString() : QString();
        if (id == QStringLiteral("__UNROLL__")) {
            const auto *sheet = engine_.unrollSheet(currentPart());
            if (!sheet) { scene_->clear(); items_->setRowCount(0); return; }
            const int excludedDamage = std::count_if(batch_.items.cbegin(), batch_.items.cend(), [&](const auto &item) {
                return sheet->parts.contains(item.partId) &&
                    (sheet->side == QStringLiteral("GEN") ||
                     item.faceId.section(QLatin1Char('-'), 4, 4) == sheet->side) &&
                    item.status == QStringLiteral("PROJECTED") &&
                    std::none_of(sheet->faces.cbegin(), sheet->faces.cend(),
                        [&](const auto &face) { return face.faceId == item.faceId; });
            });
            const QString sideName = sheet->side == QStringLiteral("EX") ? QStringLiteral("외측") :
                sheet->side == QStringLiteral("IN") ? QStringLiteral("내측") : QStringLiteral("무구분");
            drawingTitle_->setText(QStringLiteral("%1 · %2 전개 · %3구간 · 면 %4 · 전개 제외 손상 %5 · %6")
                .arg(sheet->series, sideName).arg(sheet->parts.size()).arg(sheet->faces.size())
                .arg(excludedDamage).arg(QStringLiteral("모델 자동 생성")));
            if (fit) fillItems(id);
            fillVerifiedUnrollScene(scene_, *sheet, engine_, batch_, selectedDamageIds());
            if (fit) view_->fit();
            return;
        }
        if (id == QStringLiteral("__MAP_SHEET__")) {
            drawingTitle_->setText(currentPart() + QStringLiteral(" · 방향도 전체 배치"));
            if (fit) fillItems(id);
            fillMapSheetScene(scene_, currentPart(), engine_, batch_, selectedDamageIds());
            if (fit) view_->fit();
            return;
        }
        const auto *drawing = engine_.drawing(id);
        if (!drawing) { scene_->clear(); items_->setRowCount(0); return; }
        drawingTitle_->setText(drawing->id);
        if (fit) fillItems(drawing->id);
        fillScene(scene_, *drawing, batch_, selectedDamageIds());
        if (fit) view_->fit();
    }

    void exportPart() {
        const QString part = parts_->currentItem() ? parts_->currentItem()->data(Qt::UserRole).toString() : QString();
        if (part.isEmpty() || part == QStringLiteral("__REVIEW__")) return;
        const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("부재 망도 PDF 초안"),
            QDir(QFileInfo(projectDb_).absolutePath()).filePath(QString(part).replace(QLatin1Char('|'), QLatin1Char('_')) + QStringLiteral("_망도초안.pdf")),
            QStringLiteral("PDF (*.pdf)"));
        if (path.isEmpty()) return;
        writePartPdf(part, path);
    }

    void exportPartHtml() {
        const QString part = currentPart(); if (part.isEmpty()) return;
        const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("부재 망도 HTML"),
            QDir(QFileInfo(projectDb_).absolutePath()).filePath(QString(part).replace(QLatin1Char('|'), QLatin1Char('_')) + QStringLiteral("_망도.html")),
            QStringLiteral("HTML (*.html)"));
        if (path.isEmpty()) return;
        if (!writePartHtml(part, path)) QMessageBox::warning(this, QStringLiteral("HTML 출력 실패"), path);
        else statusBar()->showMessage(QStringLiteral("HTML 출력: ") + path, 6000);
    }

    void exportPartXlsx() {
        const QString part = currentPart(); if (part.isEmpty()) return;
        const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("손상 물량 Excel"),
            QDir(QFileInfo(projectDb_).absolutePath()).filePath(QString(part).replace(QLatin1Char('|'), QLatin1Char('_')) + QStringLiteral("_물량.xlsx")),
            QStringLiteral("Excel (*.xlsx)"));
        if (path.isEmpty()) return;
        if (!exportXlsxForBatch(part, path)) QMessageBox::warning(this, QStringLiteral("Excel 출력 실패"), path);
        else statusBar()->showMessage(QStringLiteral("Excel 출력: ") + path, 6000);
    }

    void openDamageJson3D() {
        const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("3D 손상 JSON 열기"),
            QDir(QFileInfo(projectDb_).absolutePath()).filePath(QStringLiteral("model_damage_3d.json")),
            QStringLiteral("JSON (*.json)"));
        if (path.isEmpty()) return;
        QList<ProjectedDamage> damages;
        QString error;
        if (!readModelDamageJson(path, &damages, &error)) {
            QMessageBox::warning(this, QStringLiteral("3D JSON 읽기 실패"), error);
            return;
        }
        threeView_->setExternalDamages(damages);
        showDamageJson3D_->setEnabled(true);
        clearDamageJson3D_->setEnabled(true);
        showDamageJson3D_->setChecked(true);
        jsonStatus3D_->setText(QStringLiteral("JSON 손상 %1건 · %2")
            .arg(damages.size()).arg(QFileInfo(path).fileName()));
        jsonStatus3D_->setVisible(true);
    }

    void exportModelDamageJson() {
        if (batch_.runId.isEmpty() || dataset_->currentData().toString().isEmpty()) {
            QMessageBox::information(this, QStringLiteral("투영 결과 없음"),
                QStringLiteral("데이터 세트를 선택하고 손상 3D 투영을 먼저 실행하십시오."));
            return;
        }
        const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("모델 좌표계 3D 손상 JSON"),
            QDir(QFileInfo(projectDb_).absolutePath()).filePath(QStringLiteral("model_damage_3d.json")),
            QStringLiteral("JSON (*.json)"));
        if (path.isEmpty()) return;
        QString error;
        int count = 0;
        if (!InspectionMapWorkflow::exportModelDamageJson(batch_, inspectionId_,
                dataset_->currentData().toString(), path, &count, &error)) {
            QMessageBox::warning(this, QStringLiteral("JSON 출력 실패"), error);
            return;
        }
        QMessageBox::information(this, QStringLiteral("JSON 출력 완료"),
            QStringLiteral("모델 좌표계 손상 %1건을 저장했습니다.\n%2").arg(count).arg(path));
    }

    void exportCameraProjection() {
        if (projectDb_.isEmpty() || inspectionId_.isEmpty() || dataset_->currentIndex() < 0) {
            QMessageBox::information(this, QStringLiteral("프로젝트 없음"),
                QStringLiteral("프로젝트와 데이터 세트를 먼저 선택하십시오."));
            return;
        }
        const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("카메라·보정 영상 내보내기"),
            QDir(QFileInfo(projectDb_).absolutePath()).filePath(QStringLiteral("camera_projection.json")),
            QStringLiteral("JSON (*.json)"));
        if (path.isEmpty()) return;
        QApplication::setOverrideCursor(Qt::WaitCursor);
        int count = 0;
        QString error;
        const bool ok = InspectionMapWorkflow::exportCameraProjectionPackage(projectDb_, inspectionId_,
            dataset_->currentData().toString(), path, &count, &error);
        QApplication::restoreOverrideCursor();
        if (!ok) {
            QMessageBox::warning(this, QStringLiteral("카메라 정보 내보내기 실패"), error);
            return;
        }
        QMessageBox::information(this, QStringLiteral("내보내기 완료"),
            QStringLiteral("보정 영상 %1장과 카메라 XYZ·OPK, P 정보를 저장했습니다.\n%2").arg(count).arg(path));
    }

    bool writePartHtml(const QString &part, const QString &path) {
        if (part.isEmpty() || path.isEmpty()) return false;
        const auto *sheet = isUnroll() ? engine_.unrollSheet(part) : nullptr;
        if (isUnroll() && !sheet) return false;
        QGraphicsScene drawingScene;
        if (sheet) fillVerifiedUnrollScene(&drawingScene, *sheet, engine_, batch_);
        else fillMapSheetScene(&drawingScene, part, engine_, batch_);
        QImage image(2600, 1700, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::white);
        { QPainter painter(&image); painter.setRenderHint(QPainter::Antialiasing);
          drawingScene.render(&painter, QRectF(30, 30, 2540, 1640), drawingScene.sceneRect(), Qt::KeepAspectRatio); }
        QByteArray png; QBuffer buffer(&png);
        if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG")) return false;
        const auto damages = numberedDamages(batch_, part, sheet);
        QString html = QStringLiteral("<!doctype html><html lang=\"ko\"><head><meta charset=\"utf-8\">"
            "<title>%1 외관조사망도</title><style>body{font:14px sans-serif;color:#193144;margin:28px}"
            "h1{font-size:24px}.sheet{display:grid;grid-template-columns:minmax(0,1fr) minmax(420px,32%);gap:20px;align-items:start}"
            "img{display:block;width:100%;border:1px solid #ccd5d9}table{border-collapse:collapse;width:100%;font-size:12px}"
            "th,td{border:1px solid #cdd6d9;padding:6px 8px;text-align:left}th{background:#e8eff0}"
            ".note{color:#526b78;font-size:12px}@media(max-width:1100px){.sheet{grid-template-columns:1fr}}"
            "@media print{@page{size:A1 landscape}body{margin:12mm}.sheet{grid-template-columns:minmax(0,1fr) 32%}tr{break-inside:avoid}}"
            "</style></head><body><h1>%1 외관조사망도</h1><p>검토된 손상 기준 · 3D 투영 물량</p>")
            .arg(part.toHtmlEscaped());
        html += QStringLiteral("<div class=\"sheet\"><img alt=\"부재 망도\" src=\"data:image/png;base64,%1\">")
            .arg(QString::fromLatin1(png.toBase64()));
        html += QStringLiteral("<aside><h2>손상 물량표</h2><table><thead><tr><th>번호</th><th>유형</th>"
            "<th>폭</th><th>길이</th><th>단위</th>"
            "</tr></thead><tbody>");
        for (int i = 0; i < damages.size(); ++i) {
            const auto &d = *damages[i];
            html += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td><td>%4</td><td>m</td></tr>")
                .arg(i+1).arg(quantityTypeLabel(d).toHtmlEscaped(), metreLabel(d.boxWidthMm),
                    metreLabel(d.boxLengthMm));
        }
        html += QStringLiteral("</tbody></table><p class=\"note\">폭·길이는 모델 표면 투영값(m)입니다. 균열 유형의 cw는 영상 추정 두께 p90(mm)이며 실측값이 아닙니다.</p></aside></div></body></html>");
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly)) return false;
        const QByteArray bytes = html.toUtf8();
        return file.write(bytes) == bytes.size() && file.commit();
    }

    void writePartPdf(const QString &part, const QString &path) {
        if (part.isEmpty() || path.isEmpty()) return;
        const UnrollSheet *sheet = isUnroll() ? engine_.unrollSheet(part) : nullptr;
        if (isUnroll() && !sheet) {
            QMessageBox::warning(this, QStringLiteral("전개도 없음"), QStringLiteral("검증 가능한 전개 면이 없습니다."));
            return;
        }
        QPdfWriter pdf(path);
        pdf.setPageSize(QPageSize(QPageSize::A1));
        pdf.setPageOrientation(QPageLayout::Landscape);
        pdf.setResolution(72);
        QPainter painter(&pdf);
        if (!painter.isActive()) {
            QMessageBox::warning(this, QStringLiteral("PDF 출력 실패"), path); return;
        }
        const QRect page = painter.viewport();
        painter.fillRect(page, Qt::white);
        QFont titleFont = painter.font(); titleFont.setPixelSize(30); titleFont.setBold(true);
        painter.setFont(titleFont); painter.setPen(QColor(30, 53, 68));
        painter.drawText(QRectF(40, 25, page.width() - 80, 45), part + QStringLiteral("  외관조사망도 초안"));
        QFont detailFont = painter.font(); detailFont.setPixelSize(15); detailFont.setBold(false);
        painter.setFont(detailFont);
        const int unresolved = std::count_if(batch_.items.cbegin(), batch_.items.cend(),
            [&](const auto &item) { return (sheet ? sheet->parts.contains(item.partId) &&
                (sheet->side == QStringLiteral("GEN") ||
                 item.faceId.section(QLatin1Char('-'), 4, 4) == sheet->side) : item.partId == part) &&
                item.status != QStringLiteral("PROJECTED") && item.status != QStringLiteral("EXCLUDED"); });
        painter.drawText(QRectF(40, 70, page.width() - 80, 25),
            QStringLiteral("정합 %1 · 확인 필요 %2건 · 외접 치수는 3D 투영값, 두께는 영상 추정값")
                .arg(batch_.registrationId.left(8)).arg(unresolved));
        const int tableLeft = int(page.width() * 0.70);
        const QRect tableArea(tableLeft, 135, page.width()-tableLeft-40, page.height()-195);
        if (sheet) {
            painter.drawText(QRectF(40, 95, page.width() - 80, 25),
                QStringLiteral("측면 전개 · %1구간 · 면 %2 · %3")
                    .arg(sheet->parts.size()).arg(sheet->faces.size())
                    .arg(QStringLiteral("모델 자동 생성")));
            QGraphicsScene drawingScene;
            fillVerifiedUnrollScene(&drawingScene, *sheet, engine_, batch_);
            if (!drawingScene.items().isEmpty())
                drawingScene.render(&painter, QRectF(40, 135, tableLeft-70, page.height()-180),
                                    drawingScene.sceneRect(), Qt::KeepAspectRatio);
            drawQuantityTable(&painter, &pdf, tableArea, numberedDamages(batch_, part, sheet));
            painter.end();
            statusBar()->showMessage(QStringLiteral("전개 PDF 초안 출력: ") + path, 6000);
            return;
        }
        QGraphicsScene drawingScene;
        fillMapSheetScene(&drawingScene, part, engine_, batch_);
        if (!drawingScene.items().isEmpty())
            drawingScene.render(&painter, QRectF(40, 110, tableLeft-70, page.height()-155),
                                drawingScene.sceneRect(), Qt::KeepAspectRatio);
        drawQuantityTable(&painter, &pdf, tableArea, numberedDamages(batch_, part));
        painter.end();
        statusBar()->showMessage(QStringLiteral("PDF 초안 출력: ") + path, 6000);
    }

    QString projectDb_, inspectionId_, modelRoot_;
    QString loaded3DRun_, loaded3DDataset_, loaded3DProject_;
    QString reviewObjectId_;
    InspectionMapEngine engine_;
    ProjectionBatch batch_;
    QLabel *projectLabel_ = nullptr, *drawingTitle_ = nullptr, *summary_ = nullptr;
    QComboBox *dataset_ = nullptr, *mode_ = nullptr;
    QLabel *reviewInfo_ = nullptr;
    QListWidget *parts_ = nullptr, *drawings_ = nullptr;
    QTableWidget *items_ = nullptr;
    QTabWidget *views_ = nullptr;
    QWidget *threePage_ = nullptr;
    MapDamage3DView *threeView_ = nullptr;
    QListWidget *modelParts3D_ = nullptr;
    QLabel *threeStatus_ = nullptr;
    QLabel *jsonStatus3D_ = nullptr;
    QCheckBox *show3DCloud_ = nullptr, *show3DCameras_ = nullptr;
    QCheckBox *show3DFrustum_ = nullptr, *show3DImage_ = nullptr, *wire3D_ = nullptr;
    QSlider *imageOpacity3D_ = nullptr, *modelOpacity3D_ = nullptr;
    QComboBox *camera3D_ = nullptr, *imageMode3D_ = nullptr;
    QPushButton *openDamageJson3D_ = nullptr, *clearDamageJson3D_ = nullptr;
    QCheckBox *showDamageJson3D_ = nullptr;
    QGraphicsScene *scene_ = nullptr;
    DrawingView *view_ = nullptr;
};
}

int main(int argc, char *argv[]) {
    QApplication app(argc, argv);
    const QStringList args = app.arguments();
    const int projectIndex = args.indexOf(QStringLiteral("--project"));
    const int inspectionIndex = args.indexOf(QStringLiteral("--inspection"));
    const int captureIndex = args.indexOf(QStringLiteral("--capture-ui"));
    const int exportIndex = args.indexOf(QStringLiteral("--export-part"));
    const int outputIndex = args.indexOf(QStringLiteral("--output"));
    const bool captureAllImages = args.contains(QStringLiteral("--capture-3d-all"));
    const bool captureSurfaceImages = args.contains(QStringLiteral("--capture-3d-surface"));
    const bool captureSingleImage = args.contains(QStringLiteral("--capture-3d-image"));
    const bool capture3D = args.contains(QStringLiteral("--capture-3d")) ||
                           captureAllImages || captureSurfaceImages || captureSingleImage;
    const bool capture3DOverlays = args.contains(QStringLiteral("--capture-3d-overlays"));
    MapWindow window(projectIndex >= 0 && projectIndex + 1 < args.size() ? args[projectIndex + 1] : QString(),
                     inspectionIndex >= 0 && inspectionIndex + 1 < args.size() ? args[inspectionIndex + 1] : QString());
    const int modeIndex = args.indexOf(QStringLiteral("--mode"));
    if (modeIndex >= 0 && modeIndex + 1 < args.size()) window.setMode(args[modeIndex + 1]);
    window.show();
    if (capture3D) QTimer::singleShot(0, &window, [&window, capture3DOverlays, captureAllImages,
                                                   captureSingleImage, captureSurfaceImages] {
        window.show3DForCapture(capture3DOverlays, captureAllImages, captureSingleImage,
                                captureSurfaceImages);
    });
    if (args.contains(QStringLiteral("--run-projection"))) {
        QTimer::singleShot(0, &window, [&window, args, captureIndex, exportIndex, outputIndex] {
            window.runForBatch();
            if (exportIndex >= 0 && exportIndex + 1 < args.size() &&
                outputIndex >= 0 && outputIndex + 1 < args.size())
                window.exportForBatch(args[exportIndex + 1], args[outputIndex + 1]);
            if (captureIndex >= 0 && captureIndex + 1 < args.size()) {
                window.grab().save(args[captureIndex + 1]);
                QApplication::quit();
            } else if (exportIndex >= 0) {
                QApplication::quit();
            }
        });
    }
    else if (captureIndex >= 0 && captureIndex + 1 < args.size()) {
        const QString path = args[captureIndex + 1];
        if (captureAllImages || captureSurfaceImages) {
            auto *timer = new QTimer(&window);
            timer->setInterval(500);
            QObject::connect(timer, &QTimer::timeout, &window, [&window, timer, path] {
                if (!window.all3DImagesReady()) return;
                timer->stop();
                window.grab().save(path);
                QApplication::quit();
            });
            timer->start();
            QTimer::singleShot(180000, &window, [] { QApplication::quit(); });
        } else QTimer::singleShot(capture3D ? 4500 : 800, &window, [&window, path] {
                window.grab().save(path);
                QApplication::quit();
            });
    }
    return app.exec();
}
