#include "inspection_map_engine.h"
#include "../core/camera_pose_opk.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QLineF>
#include <QMap>
#include <QTextStream>
#include <QXmlStreamReader>
#include <algorithm>
#include <cmath>
#include <limits>

namespace {
struct DxfPair { int code; QString value; };

bool quadCorners(const QVector<MapTriangle> &triangles, QVector<QVector3D> *corners) {
    QVector<QVector3D> vertices;
    for (const auto &triangle : triangles) for (const auto &point : {triangle.a, triangle.b, triangle.c}) {
        if (std::none_of(vertices.cbegin(), vertices.cend(), [&](const auto &v) { return (v-point).length() < 0.0001f; }))
            vertices.append(point);
    }
    if (vertices.size() != 4) return false;
    double minZ = std::numeric_limits<double>::infinity(), maxZ = -minZ;
    for (const auto &v : vertices) { minZ = std::min(minZ, double(v.z())); maxZ = std::max(maxZ, double(v.z())); }
    if (maxZ-minZ < 0.1) return false;
    QVector<QVector3D> bottom, top;
    for (const auto &v : vertices) (std::abs(v.z()-minZ) < std::abs(v.z()-maxZ) ? bottom : top).append(v);
    if (bottom.size() != 2 || top.size() != 2) return false;
    const auto &first = triangles.first();
    const int bottomFirst = (std::abs(first.a.z()-minZ) < std::abs(first.a.z()-maxZ)) +
                            (std::abs(first.b.z()-minZ) < std::abs(first.b.z()-maxZ)) +
                            (std::abs(first.c.z()-minZ) < std::abs(first.c.z()-maxZ));
    QVector3D bottomLeft, bottomRight, topLeft, topRight;
    if (bottomFirst == 2) {
        const auto topCandidate = std::abs(first.a.z()-maxZ) < std::abs(first.a.z()-minZ) ? first.a :
                                  std::abs(first.b.z()-maxZ) < std::abs(first.b.z()-minZ) ? first.b : first.c;
        topLeft = topCandidate;
        bottomLeft = (bottom[0]-topLeft).lengthSquared() < (bottom[1]-topLeft).lengthSquared() ? bottom[0] : bottom[1];
        bottomRight = (bottom[0]-bottomLeft).lengthSquared() < 1e-8 ? bottom[1] : bottom[0];
        topRight = (top[0]-topLeft).lengthSquared() < 1e-8 ? top[1] : top[0];
    } else if (bottomFirst == 1) {
        bottomLeft = std::abs(first.a.z()-minZ) < std::abs(first.a.z()-maxZ) ? first.a :
                     std::abs(first.b.z()-minZ) < std::abs(first.b.z()-maxZ) ? first.b : first.c;
        topLeft = (top[0]-bottomLeft).lengthSquared() < (top[1]-bottomLeft).lengthSquared() ? top[0] : top[1];
        topRight = (top[0]-topLeft).lengthSquared() < 1e-8 ? top[1] : top[0];
        bottomRight = (bottom[0]-bottomLeft).lengthSquared() < 1e-8 ? bottom[1] : bottom[0];
    } else return false;
    *corners = {topLeft, bottomLeft, bottomRight, topRight};
    return true;
}

bool populateTriangleMaps(const QVector<QVector3D> &corners, const QVector<QPointF> &destination,
                          const QVector<MapTriangle> &triangles, UnrollFace *face) {
    for (const auto &triangle : triangles) {
        QPointF mapped[3];
        const QVector3D source[3]{triangle.a, triangle.b, triangle.c};
        for (int i = 0; i < 3; ++i) {
            int corner = 0;
            for (int j = 1; j < 4; ++j)
                if ((source[i]-corners[j]).lengthSquared() < (source[i]-corners[corner]).lengthSquared()) corner = j;
            if ((source[i]-corners[corner]).length() > 0.001f) return false;
            mapped[i] = destination[corner];
        }
        face->triangles.append({triangle, mapped[0], mapped[1], mapped[2]});
    }
    return true;
}

UnrollSheet generatedUnrollSheet(const QString &part, const QString &side,
                                 const QHash<QString, QVector<MapTriangle>> &faceTriangles) {
    struct Segment { QString id; QVector<QVector3D> corners; QVector<MapTriangle> triangles; int a = -1, b = -1; };
    QVector<Segment> segments;
    QVector<QPointF> nodes;
    auto nodeFor = [&nodes](const QVector3D &point) -> int {
        const QPointF xy(point.x(), point.y());
        for (int i = 0; i < nodes.size(); ++i)
            if (QLineF(xy, nodes[i]).length() < 0.005) return i;
        nodes.append(xy);
        return nodes.size()-1;
    };
    for (auto it = faceTriangles.cbegin(); it != faceTriangles.cend(); ++it) {
        if (it.value().isEmpty() || it.value().first().partId != part) continue;
        const QString faceSide = it.key().contains(QStringLiteral("-EX-")) ? QStringLiteral("EX") :
                                 it.key().contains(QStringLiteral("-IN-")) ? QStringLiteral("IN") : QStringLiteral("GEN");
        if (faceSide != side || it.key().contains(QStringLiteral("-CAP-"))) continue;
        QVector<QVector3D> corners;
        if (!quadCorners(it.value(), &corners)) {
            float minZ = std::numeric_limits<float>::max(), maxZ = -minZ;
            for (const auto &triangle : it.value()) for (const auto &point : {triangle.a, triangle.b, triangle.c}) {
                minZ = std::min(minZ, point.z()); maxZ = std::max(maxZ, point.z());
            }
            if (maxZ-minZ < 0.005f) continue;
            return {};
        }
        const auto sameXY = [](const QVector3D &a, const QVector3D &b) {
            return QLineF(QPointF(a.x(),a.y()), QPointF(b.x(),b.y())).length() < 0.005;
        };
        if (!sameXY(corners[0], corners[1]) || !sameXY(corners[2], corners[3]) ||
            std::abs(corners[0].z()-corners[3].z()) > 0.005 ||
            std::abs(corners[1].z()-corners[2].z()) > 0.005) return {};
        Segment segment;
        segment.id = it.key(); segment.corners = corners; segment.triangles = it.value();
        segment.a = nodeFor(corners[1]); segment.b = nodeFor(corners[2]);
        if (segment.a == segment.b) return {};
        segments.append(std::move(segment));
    }
    if (segments.isEmpty()) return {};
    QVector<int> degree(nodes.size(), 0);
    for (const auto &segment : segments) { ++degree[segment.a]; ++degree[segment.b]; }
    if (std::any_of(degree.cbegin(), degree.cend(), [](int value) { return value > 2; })) return {};
    QVector<int> ends;
    for (int i = 0; i < degree.size(); ++i) if (degree[i] == 1) ends.append(i);
    if (ends.size() != 0 && ends.size() != 2) return {};
    int current = ends.isEmpty() ? 0 : ends.first();
    const auto smaller = [&nodes](int a, int b) {
        return nodes[a].x() == nodes[b].x() ? nodes[a].y() < nodes[b].y() : nodes[a].x() < nodes[b].x();
    };
    if (ends.size() == 2 && smaller(ends[1], current)) current = ends[1];
    if (ends.isEmpty()) for (int i = 1; i < nodes.size(); ++i)
        if (smaller(i, current)) current = i;
    QVector<bool> used(segments.size(), false);
    UnrollSheet sheet;
    sheet.id = part + QLatin1Char('|') + side;
    sheet.series = part;
    sheet.side = side;
    sheet.parts.append(part);
    double offset = 0;
    for (int count = 0; count < segments.size(); ++count) {
        int chosen = -1;
        for (int i = 0; i < segments.size(); ++i) {
            if (used[i] || (segments[i].a != current && segments[i].b != current)) continue;
            if (chosen < 0 || segments[i].id < segments[chosen].id) chosen = i;
        }
        if (chosen < 0) return {};
        auto &segment = segments[chosen];
        const bool forward = segment.a == current;
        const double width = QLineF(nodes[segment.a], nodes[segment.b]).length();
        const QVector<QPointF> destination{
            QPointF(offset, -segment.corners[0].z()),
            QPointF(forward ? offset : offset+width, -segment.corners[1].z()),
            QPointF(forward ? offset+width : offset, -segment.corners[2].z()),
            QPointF(offset+width, -segment.corners[3].z())};
        QVector<QPointF> mapped = destination;
        if (!forward) {
            mapped[0].setX(offset+width);
            mapped[3].setX(offset);
        }
        UnrollFace face;
        face.faceId = segment.id; face.partId = part;
        face.direction = segment.id.section(QLatin1Char('-'), -2, -2);
        face.outline = mapped;
        if (!populateTriangleMaps(segment.corners, mapped, segment.triangles, &face)) return {};
        sheet.faces.append(std::move(face));
        used[chosen] = true;
        current = forward ? segment.b : segment.a;
        offset += width;
    }
    return sheet;
}

UnrollSheet generatedSeriesSheet(const QString &series, const QString &side,
                                 const QStringList &parts,
                                 const QHash<QString, QVector<MapTriangle>> &faceTriangles) {
    struct FaceData { QString id, part, direction; QVector<MapTriangle> triangles; };
    const QStringList directions{QStringLiteral("FR"), QStringLiteral("RG"),
                                 QStringLiteral("RR"), QStringLiteral("LF")};
    QSet<QString> partSet(parts.cbegin(), parts.cend());
    QMap<QString, QVector<FaceData>> facesByDirection;
    for (auto it = faceTriangles.cbegin(); it != faceTriangles.cend(); ++it) {
        if (it.value().isEmpty() || !partSet.contains(it.value().first().partId) ||
            it.key().contains(QStringLiteral("-CAP-"))) continue;
        const QString faceSide = it.key().contains(QStringLiteral("-EX-")) ? QStringLiteral("EX") :
                                 it.key().contains(QStringLiteral("-IN-")) ? QStringLiteral("IN") : QStringLiteral("GEN");
        const QString direction = it.key().section(QLatin1Char('-'), -2, -2);
        if (faceSide != side || !directions.contains(direction)) continue;
        facesByDirection[direction].append({it.key(), it.value().first().partId,
                                            direction, it.value()});
    }
    UnrollSheet sheet;
    sheet.id = series + QLatin1Char('|') + side;
    sheet.series = series;
    sheet.side = side;
    sheet.modelOriented = true;
    double offset = 0;
    for (const auto &direction : directions) {
        auto &faces = facesByDirection[direction];
        if (faces.isEmpty()) continue;
        std::sort(faces.begin(), faces.end(), [](const auto &a, const auto &b) { return a.id < b.id; });
        QPointF axis;
        for (const auto &face : faces) {
            QVector<QVector3D> corners;
            if (quadCorners(face.triangles, &corners)) {
                const auto edge = corners[2] - corners[1];
                const QPointF candidate(edge.x(), edge.y());
                const double length = std::hypot(candidate.x(), candidate.y());
                if (length > 0.001) { axis = candidate / length; break; }
            }
        }
        if (std::hypot(axis.x(), axis.y()) < 0.5) continue;
        auto horizontal = [&axis](const QVector3D &point) {
            return double(point.x())*axis.x() + double(point.y())*axis.y();
        };
        double low = std::numeric_limits<double>::infinity(), high = -low;
        for (const auto &face : faces) for (const auto &triangle : face.triangles)
            for (const auto &point : {triangle.a, triangle.b, triangle.c}) {
                low = std::min(low, horizontal(point)); high = std::max(high, horizontal(point));
        }
        if (!(high-low > 0.001)) continue;
        for (const auto &face : faces) {
            UnrollFace mapped;
            mapped.faceId = face.id; mapped.partId = face.part; mapped.direction = direction;
            auto flatten = [&](const QVector3D &point) {
                return QPointF(offset + horizontal(point)-low, -double(point.z()));
            };
            QVector<QVector3D> vertices;
            QMap<QPair<int, int>, int> edgeCounts;
            auto vertexIndex = [&vertices](const QVector3D &point) -> int {
                for (int i = 0; i < vertices.size(); ++i)
                    if ((vertices[i]-point).length() < 0.0001f) return i;
                vertices.append(point); return vertices.size()-1;
            };
            for (const auto &triangle : face.triangles) {
                const int indices[3]{vertexIndex(triangle.a), vertexIndex(triangle.b), vertexIndex(triangle.c)};
                for (int j = 0; j < 3; ++j) {
                    const int a = indices[j], b = indices[(j+1)%3];
                    ++edgeCounts[{std::min(a,b), std::max(a,b)}];
                }
                mapped.triangles.append({triangle, flatten(triangle.a), flatten(triangle.b),
                                         flatten(triangle.c)});
            }
            QHash<int, QVector<int>> boundary;
            int boundaryEdges = 0;
            for (auto it = edgeCounts.cbegin(); it != edgeCounts.cend(); ++it)
                if (it.value() == 1) {
                    boundary[it.key().first].append(it.key().second);
                    boundary[it.key().second].append(it.key().first);
                    ++boundaryEdges;
                }
            if (boundaryEdges < 3) continue;
            int start = boundary.cbegin().key();
            for (auto it = boundary.cbegin(); it != boundary.cend(); ++it)
                if (flatten(vertices[it.key()]).x() < flatten(vertices[start]).x()) start = it.key();
            int previous = -1, current = start;
            for (int j = 0; j < boundaryEdges; ++j) {
                mapped.outline.append(flatten(vertices[current]));
                const auto &neighbors = boundary[current];
                if (neighbors.size() != 2) { mapped.outline.clear(); break; }
                const int next = neighbors[0] == previous ? neighbors[1] : neighbors[0];
                previous = current; current = next;
                if (current == start && j+1 != boundaryEdges) { mapped.outline.clear(); break; }
            }
            if (mapped.outline.size() != boundaryEdges || current != start) continue;
            if (!sheet.parts.contains(face.part)) sheet.parts.append(face.part);
            sheet.faces.append(std::move(mapped));
        }
        offset += high-low;
    }
    sheet.parts.sort();
    for (const auto &direction : directions) {
        double facing = 0;
        for (const auto &face : sheet.faces) {
            if (face.direction != direction) continue;
            for (const auto &triangle : face.triangles) {
                const QVector3D sourceEdges[]{triangle.source.b-triangle.source.a,
                                              triangle.source.c-triangle.source.a};
                const QPointF mappedEdges[]{triangle.b-triangle.a, triangle.c-triangle.a};
                const double determinant = mappedEdges[0].x()*mappedEdges[1].y() -
                                           mappedEdges[1].x()*mappedEdges[0].y();
                if (std::abs(determinant) < 1e-8) continue;
                const QVector3D tangent = (sourceEdges[0]*float(mappedEdges[1].y()) -
                                           sourceEdges[1]*float(mappedEdges[0].y())) / float(determinant);
                const QVector3D normal = QVector3D::crossProduct(sourceEdges[0], sourceEdges[1]);
                const QVector3D right = QVector3D::crossProduct(-normal, QVector3D(0, 0, 1));
                if (right.lengthSquared() > 1e-8f && tangent.lengthSquared() > 1e-8f)
                    facing += QVector3D::dotProduct(right.normalized(), tangent.normalized());
                break;
            }
        }
        if (facing >= -0.01) continue;
        double low = std::numeric_limits<double>::infinity(), high = -low;
        for (const auto &face : sheet.faces) if (face.direction == direction)
            for (const auto &point : face.outline) {
                low = std::min(low, point.x()); high = std::max(high, point.x());
            }
        if (!(low < high)) continue;
        auto flip = [low, high](QPointF &point) { point.setX(low+high-point.x()); };
        for (auto &face : sheet.faces) if (face.direction == direction) {
            for (auto &point : face.outline) flip(point);
            for (auto &triangle : face.triangles) {
                flip(triangle.a); flip(triangle.b); flip(triangle.c);
            }
        }
    }
    return sheet;
}

double coordinate(const QVector3D &point, int axis) {
    return axis == 0 ? point.x() : axis == 1 ? point.y() : point.z();
}

bool modelMatrix(const QString &path, QMatrix4x4 *matrix, QString *error) {
    matrix->setToIdentity();
    if (!QFileInfo::exists(path)) {
        if (error) *error = QStringLiteral("Model metadata is required: ") + path;
        return false;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = file.errorString();
        return false;
    }
    QXmlStreamReader xml(&file);
    while (xml.readNextStartElement()) {
        if (xml.name() != QStringLiteral("Transform")) continue;
        const auto attrs = xml.attributes();
        auto number = [&attrs](const char *name, double fallback) {
            const auto value = attrs.value(QLatin1StringView(name));
            return value.isEmpty() ? fallback : value.toDouble();
        };
        const double sx = number("sx", 1), sy = number("sy", 1), sz = number("sz", 1);
        if (!(sx > 0 && sy > 0 && sz > 0)) break;
        matrix->translate(number("tx", 0), number("ty", 0), number("tz", 0));
        matrix->rotate(number("rz", 0), 0, 0, 1);
        matrix->rotate(number("ry", 0), 0, 1, 0);
        matrix->rotate(number("rx", 0), 1, 0, 0);
        matrix->scale(sx, sy, sz);
        return true;
    }
    if (error) *error = QStringLiteral("Invalid model metadata: ") + path;
    return false;
}

bool readObj(const QString &path, const QMatrix4x4 &matrix, QVector<MapTriangle> *triangles,
             QString *error) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (error) *error = file.errorString();
        return false;
    }
    const QString partId = QFileInfo(path).baseName();
    QVector<QVector3D> vertices;
    QString faceId;
    QTextStream stream(&file);
    while (!stream.atEnd()) {
        const QString line = stream.readLine().trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) continue;
        const QStringList tokens = line.simplified().split(QLatin1Char(' '));
        if (tokens[0] == QStringLiteral("v") && tokens.size() >= 4) {
            bool xOk = false, yOk = false, zOk = false;
            const float x = tokens[1].toFloat(&xOk), y = tokens[2].toFloat(&yOk);
            const float z = tokens[3].toFloat(&zOk);
            if (!xOk || !yOk || !zOk) {
                if (error) *error = QStringLiteral("Invalid OBJ vertex: ") + path;
                return false;
            }
            vertices.append(matrix.map(QVector3D(x, y, z)));
        } else if (tokens[0] == QStringLiteral("g")) {
            faceId = tokens.size() > 1 ? tokens[1] : QString();
        } else if (tokens[0] == QStringLiteral("f") && tokens.size() >= 4) {
            if (faceId.isEmpty()) continue;
            QVector<int> indices;
            for (const auto &token : tokens.mid(1)) {
                if (token.startsWith(QLatin1Char('#'))) break;
                bool valid = false;
                int index = token.section(QLatin1Char('/'), 0, 0).toInt(&valid);
                index = index < 0 ? vertices.size() + index : index - 1;
                if (!valid || index < 0 || index >= vertices.size()) {
                    if (error) *error = QStringLiteral("Invalid OBJ face index: ") + path;
                    return false;
                }
                indices.append(index);
            }
            for (int i = 1; i + 1 < indices.size(); ++i)
                triangles->append({vertices[indices[0]], vertices[indices[i]], vertices[indices[i + 1]],
                                   partId, faceId});
        }
    }
    return true;
}

bool readDxf(const QString &path, const QMatrix4x4 &matrix, MapDrawing *drawing, QString *error) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (error) *error = file.errorString();
        return false;
    }
    QVector<DxfPair> pairs;
    QTextStream stream(&file);
    while (!stream.atEnd()) {
        const QString codeLine = stream.readLine().trimmed();
        if (stream.atEnd()) break;
        bool valid = false;
        const int code = codeLine.toInt(&valid);
        const QString value = stream.readLine().trimmed();
        if (!valid) {
            if (error) *error = QStringLiteral("Invalid DXF group code: ") + path;
            return false;
        }
        pairs.append({code, value});
    }
    drawing->id = QFileInfo(path).baseName();
    drawing->partId = QFileInfo(path).dir().dirName();
    drawing->path = path;
    bool entities = false;
    QVector<QVector3D> line;
    QString faceId;
    auto finishLine = [&] {
        if (line.size() > 1) drawing->lines.append(line);
        line.clear();
        faceId.clear();
    };
    for (int i = 0; i < pairs.size(); ++i) {
        if (pairs[i].code == 0 && pairs[i].value == QStringLiteral("SECTION") &&
            i + 1 < pairs.size() && pairs[i + 1].code == 2) {
            entities = pairs[i + 1].value == QStringLiteral("ENTITIES");
            continue;
        }
        if (!entities) continue;
        if (pairs[i].code == 0 && pairs[i].value == QStringLiteral("ENDSEC")) {
            finishLine(); entities = false; continue;
        }
        if (pairs[i].code != 0) continue;
        const QString type = pairs[i].value;
        if (type == QStringLiteral("POLYLINE")) {
            finishLine();
            for (int j = i + 1; j < pairs.size() && pairs[j].code != 0; ++j)
                if (pairs[j].code == 1000 && pairs[j].value.startsWith(QStringLiteral("FACE_ID="))) {
                    faceId = pairs[j].value.mid(8);
                    for (const auto &id : faceId.split(QLatin1Char(','), Qt::SkipEmptyParts))
                        drawing->faceIds.insert(id.trimmed());
                }
        } else if (type == QStringLiteral("VERTEX")) {
            double xyz[3]{0, 0, 0};
            for (int j = i + 1; j < pairs.size() && pairs[j].code != 0; ++j)
                if (pairs[j].code == 10 || pairs[j].code == 20 || pairs[j].code == 30)
                    xyz[pairs[j].code / 10 - 1] = pairs[j].value.toDouble();
            line.append(matrix.map(QVector3D(float(xyz[0]), float(xyz[1]), float(xyz[2]))));
        } else if (type == QStringLiteral("SEQEND")) finishLine();
    }
    finishLine();
    if (drawing->lines.isEmpty()) {
        if (error) *error = QStringLiteral("No supported drawing polylines: ") + path;
        return false;
    }
    double low[3]{std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(),
                  std::numeric_limits<double>::infinity()};
    double high[3]{-low[0], -low[1], -low[2]};
    for (const auto &pathLine : drawing->lines)
        for (const auto &point : pathLine)
            for (int axis = 0; axis < 3; ++axis) {
                low[axis] = std::min(low[axis], coordinate(point, axis));
                high[axis] = std::max(high[axis], coordinate(point, axis));
            }
    const double spans[3]{high[0] - low[0], high[1] - low[1], high[2] - low[2]};
    const int flat = std::min_element(std::begin(spans), std::end(spans)) - std::begin(spans);
    if (flat == 2) { drawing->horizontalAxis = 0; drawing->verticalAxis = 1; }
    else { drawing->horizontalAxis = flat == 0 ? 1 : 0; drawing->verticalAxis = 2; }
    return true;
}
}

bool InspectionMapEngine::load(const QString &root, QString *error) {
    triangles_.clear(); drawings_.clear(); faceDrawing_.clear(); unrollSheets_.clear();
    baseUnrollSheets_.clear();
    const QDir source(root);
    const QString modelRoot = source.exists(QStringLiteral("model")) ? source.filePath(QStringLiteral("model")) : root;
    QDirIterator objects(modelRoot, {QStringLiteral("*.obj")}, QDir::Files, QDirIterator::Subdirectories);
    QHash<QString, QMatrix4x4> matrices;
    while (objects.hasNext()) {
        const QString path = objects.next();
        QMatrix4x4 matrix;
        if (!modelMatrix(QFileInfo(path).dir().filePath(QStringLiteral("meta.gxxml")), &matrix, error) ||
            !readObj(path, matrix, &triangles_, error)) return false;
        matrices.insert(QFileInfo(path).baseName(), matrix);
    }
    if (triangles_.isEmpty()) {
        if (error) *error = QStringLiteral("No model faces found: ") + modelRoot;
        return false;
    }
    const QString drawingRoot = source.exists(QStringLiteral("map")) ? source.filePath(QStringLiteral("map")) :
        QDir(modelRoot).filePath(QStringLiteral("../map"));
    QDirIterator files(drawingRoot, {QStringLiteral("*.dxf")}, QDir::Files, QDirIterator::Subdirectories);
    while (files.hasNext()) {
        const QString path = files.next();
        const QString partId = QFileInfo(path).dir().dirName();
        if (!matrices.contains(partId)) continue;
        MapDrawing drawing;
        if (!readDxf(path, matrices.value(partId), &drawing, error)) return false;
        drawings_.append(std::move(drawing));
    }
    std::sort(drawings_.begin(), drawings_.end(), [](const auto &a, const auto &b) {
        return a.id < b.id;
    });
    QSet<QString> explicitFaces;
    for (const auto &drawing : drawings_) explicitFaces.unite(drawing.faceIds);
    QHash<QString, QSet<QString>> modelFaces;
    for (const auto &triangle : triangles_) modelFaces[triangle.partId].insert(triangle.faceId);
    QHash<QString, int> inferredOwners;
    for (int i = 0; i < drawings_.size(); ++i) {
        const auto &drawing = drawings_[i];
        if (!drawing.faceIds.isEmpty() ||
            !drawing.id.startsWith(drawing.partId + QLatin1Char('-'))) continue;
        QString prefix = drawing.id + QLatin1Char('-');
        if (drawing.id == drawing.partId + QStringLiteral("-TP") ||
            drawing.id == drawing.partId + QStringLiteral("-BT"))
            prefix = drawing.partId + QStringLiteral("-CAP-") + drawing.id.section(QLatin1Char('-'), -1) + QLatin1Char('-');
        for (const auto &faceId : modelFaces.value(drawing.partId)) {
            if (explicitFaces.contains(faceId) || !faceId.startsWith(prefix)) continue;
            const auto owner = inferredOwners.constFind(faceId);
            if (owner == inferredOwners.cend()) inferredOwners.insert(faceId, i);
            else if (owner.value() != i) inferredOwners[faceId] = -1;
        }
    }
    for (auto it = inferredOwners.cbegin(); it != inferredOwners.cend(); ++it)
        if (it.value() >= 0) drawings_[it.value()].faceIds.insert(it.key());
    faceDrawing_.clear();
    for (int i = 0; i < drawings_.size(); ++i)
        for (const auto &faceId : drawings_[i].faceIds)
            if (!faceDrawing_.contains(faceId)) faceDrawing_.insert(faceId, i);
    QHash<QString, QVector<MapTriangle>> faceTriangles;
    for (const auto &triangle : triangles_) faceTriangles[triangle.faceId].append(triangle);
    QMap<QString, QStringList> seriesParts;
    for (const auto &part : parts()) {
        const QString suffix = part.section(QLatin1Char('-'), -1);
        bool isRange = suffix.startsWith(QLatin1Char('R')) && suffix.size() > 1;
        for (const auto digit : suffix.mid(1)) isRange = isRange && digit.isDigit();
        if (isRange)
            seriesParts[part.left(part.size()-suffix.size()-1)].append(part);
    }
    for (auto it = seriesParts.cbegin(); it != seriesParts.cend(); ++it)
        for (const auto &side : {QStringLiteral("EX"), QStringLiteral("IN")}) {
            auto sheet = generatedSeriesSheet(it.key(), side, it.value(), faceTriangles);
            if (!sheet.faces.isEmpty()) unrollSheets_.append(std::move(sheet));
        }
    const QStringList sides{QStringLiteral("EX"), QStringLiteral("IN"), QStringLiteral("GEN")};
    for (const auto &part : parts()) for (const auto &side : sides) {
        const bool covered = std::any_of(unrollSheets_.cbegin(), unrollSheets_.cend(), [&](const auto &sheet) {
            return sheet.side == side && sheet.parts.contains(part);
        });
        if (covered) continue;
        auto generated = generatedUnrollSheet(part, side, faceTriangles);
        if (!generated.faces.isEmpty()) unrollSheets_.append(std::move(generated));
    }
    std::sort(unrollSheets_.begin(), unrollSheets_.end(), [](const auto &a, const auto &b) { return a.id < b.id; });
    baseUnrollSheets_ = unrollSheets_;
    return true;
}

void InspectionMapEngine::orientToCameras(const QHash<QString, QVector3D> &drawingCameras,
                                           const QHash<QString, QVector3D> &faceCameras) {
    for (auto &drawing : drawings_) {
        drawing.horizontalSign = 1;
        if (drawing.verticalAxis != 2 || !drawingCameras.contains(drawing.id)) continue;
        QVector3D center;
        int count = 0;
        for (const auto &line : drawing.lines) for (const auto &point : line) {
            center += point;
            ++count;
        }
        if (!count) continue;
        center /= float(count);
        const QVector3D right = QVector3D::crossProduct(
            center - drawingCameras.value(drawing.id), QVector3D(0, 0, 1));
        const double component = drawing.horizontalAxis == 0 ? right.x() : right.y();
        if (std::abs(component) > 0.01) drawing.horizontalSign = component < 0 ? -1 : 1;
    }

    unrollSheets_ = baseUnrollSheets_;
    for (auto &sheet : unrollSheets_) {
        if (sheet.modelOriented) continue;
        QHash<QString, double> facing;
        for (const auto &face : sheet.faces) {
            if (!faceCameras.contains(face.faceId)) continue;
            const QString group = sheet.parts.size() > 1 ? face.direction : QStringLiteral("all");
            for (const auto &triangle : face.triangles) {
                const QVector3D sourceEdges[]{triangle.source.b-triangle.source.a,
                                              triangle.source.c-triangle.source.a};
                const QPointF mappedEdges[]{triangle.b-triangle.a, triangle.c-triangle.a};
                const double determinant = mappedEdges[0].x()*mappedEdges[1].y() -
                                           mappedEdges[1].x()*mappedEdges[0].y();
                if (std::abs(determinant) < 1e-8) continue;
                const QVector3D tangent = (sourceEdges[0]*float(mappedEdges[1].y()) -
                                           sourceEdges[1]*float(mappedEdges[0].y())) / float(determinant);
                const QVector3D center = (triangle.source.a+triangle.source.b+triangle.source.c)/3;
                const QVector3D right = QVector3D::crossProduct(
                    center-faceCameras.value(face.faceId), QVector3D(0, 0, 1));
                const double alignment = QVector3D::dotProduct(right.normalized(), tangent.normalized());
                if (std::isfinite(alignment)) facing[group] += alignment;
                break;
            }
        }
        for (auto &face : sheet.faces) {
            const QString group = sheet.parts.size() > 1 ? face.direction : QStringLiteral("all");
            if (facing.value(group) >= -0.01) continue;
            double low = std::numeric_limits<double>::infinity(), high = -low;
            for (const auto &other : sheet.faces)
                if ((sheet.parts.size() > 1 ? other.direction : QStringLiteral("all")) == group)
                    for (const auto &point : other.outline) {
                        low = std::min(low, point.x()); high = std::max(high, point.x());
                    }
            if (!(low < high)) continue;
            auto flip = [low, high](QPointF &point) { point.setX(low+high-point.x()); };
            for (auto &point : face.outline) flip(point);
            for (auto &triangle : face.triangles) {
                flip(triangle.a); flip(triangle.b); flip(triangle.c);
            }
        }
    }
}

MapHit InspectionMapEngine::cast(const QVector3D &origin, const QVector3D &direction) const {
    MapHit result;
    double nearest = std::numeric_limits<double>::infinity();
    for (const auto &triangle : triangles_) {
        const QVector3D edge1 = triangle.b - triangle.a, edge2 = triangle.c - triangle.a;
        const QVector3D cross = QVector3D::crossProduct(direction, edge2);
        const double determinant = QVector3D::dotProduct(edge1, cross);
        if (std::abs(determinant) < 1e-9) continue;
        const QVector3D offset = origin - triangle.a;
        const double u = QVector3D::dotProduct(offset, cross) / determinant;
        if (u < -1e-5 || u > 1.00001) continue;
        const QVector3D q = QVector3D::crossProduct(offset, edge1);
        const double v = QVector3D::dotProduct(direction, q) / determinant;
        if (v < -1e-5 || u + v > 1.00001) continue;
        const double t = QVector3D::dotProduct(edge2, q) / determinant;
        if (t <= 1e-4 || t >= nearest) continue;
        nearest = t;
        result = {true, origin + direction * float(t), triangle.partId, triangle.faceId, t};
    }
    return result;
}

QStringList InspectionMapEngine::parts() const {
    QSet<QString> names;
    for (const auto &triangle : triangles_) names.insert(triangle.partId);
    QStringList result = names.values();
    result.sort();
    return result;
}

const MapDrawing *InspectionMapEngine::drawing(const QString &id) const {
    for (const auto &drawing : drawings_) if (drawing.id == id) return &drawing;
    return nullptr;
}

const MapDrawing *InspectionMapEngine::drawingForFace(const QString &faceId) const {
    const auto found = faceDrawing_.constFind(faceId);
    return found == faceDrawing_.cend() ? nullptr : &drawings_[found.value()];
}

const UnrollSheet *InspectionMapEngine::unrollSheet(const QString &id) const {
    for (const auto &sheet : unrollSheets_) if (sheet.id == id) return &sheet;
    return nullptr;
}

bool UnrollSheet::point(const QString &faceId, const QVector3D &world, QPointF *unrolled) const {
    for (const auto &face : faces) if (face.faceId == faceId) {
        for (const auto &triangle : face.triangles) {
            const QVector3D u = triangle.source.b - triangle.source.a;
            const QVector3D v = triangle.source.c - triangle.source.a;
            const QVector3D w = world - triangle.source.a;
            const double uu = QVector3D::dotProduct(u, u), uv = QVector3D::dotProduct(u, v);
            const double vv = QVector3D::dotProduct(v, v), wu = QVector3D::dotProduct(w, u);
            const double wv = QVector3D::dotProduct(w, v), determinant = uu*vv-uv*uv;
            if (std::abs(determinant) < 1e-12) continue;
            const double b = (wu*vv-wv*uv)/determinant, c = (wv*uu-wu*uv)/determinant;
            const double a = 1-b-c;
            if (a < -0.001 || b < -0.001 || c < -0.001) continue;
            const QVector3D projected = triangle.source.a*float(a) + triangle.source.b*float(b) +
                                        triangle.source.c*float(c);
            if ((projected-world).length() > 0.01f) continue;
            if (unrolled) *unrolled = triangle.a*a + triangle.b*b + triangle.c*c;
            return true;
        }
    }
    return false;
}

QPointF InspectionMapEngine::drawingPoint(const MapDrawing &drawing, const QVector3D &point) {
    return {drawing.horizontalSign * coordinate(point, drawing.horizontalAxis),
            -coordinate(point, drawing.verticalAxis)};
}

QVector3D InspectionMapEngine::cameraRay(const QVector3D &pixel, double fx, double fy, double cx, double cy,
                                         const QQuaternion &orientation, int imageTransformation) {
    const auto pose = cameraPoseFromQuaternion(0, 0, 0, orientation);
    return cameraRayOpk(pixel, fx, fy, cx, cy, pose.omega, pose.phi, pose.kappa, imageTransformation);
}

QVector3D InspectionMapEngine::cameraRayOpk(const QVector3D &pixel, double fx, double fy, double cx, double cy,
                                             double omega, double phi, double kappa, int imageTransformation) {
    const float right = float((pixel.x() - cx) / fx);
    const float down = float((pixel.y() - cy) / fy);
    float orientedRight = right, orientedDown = down;
    // Snapshot poses use the displayed camera frame; P and detections use sensor pixels.
    switch (imageTransformation) {
    case 1: orientedRight = -right; break;
    case 2: orientedDown = -down; break;
    case 3: orientedRight = -right; orientedDown = -down; break;
    case 4: orientedRight = -down; orientedDown = right; break;
    case 5: orientedRight = down; orientedDown = right; break;
    case 6: orientedRight = -down; orientedDown = -right; break;
    case 7: orientedRight = down; orientedDown = -right; break;
    default: break;
    }
    // Camera poses use forward-left-up axes: image right points toward local -Y.
    const QVector3D local(1, -orientedRight, -orientedDown);
    const auto r = opkRotationMatrix(omega, phi, kappa);
    return QVector3D(r(0,0)*local.x() + r(0,1)*local.y() + r(0,2)*local.z(),
                     r(1,0)*local.x() + r(1,1)*local.y() + r(1,2)*local.z(),
                     r(2,0)*local.x() + r(2,1)*local.y() + r(2,2)*local.z()).normalized();
}
