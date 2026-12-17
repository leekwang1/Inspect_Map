#pragma once

#include <QJsonObject>
#include <QMatrix3x3>
#include <QQuaternion>
#include <QtMath>
#include <algorithm>
#include <cmath>

// Camera +X forward, +Y left, +Z up; camera-to-model R = Rz(k) Ry(p) Rx(o).
struct CameraPoseOpk {
    double x = 0, y = 0, z = 0;
    double omega = 0, phi = 0, kappa = 0; // degrees
    bool valid = false;
};

inline QMatrix3x3 opkRotationMatrix(double omega, double phi, double kappa) {
    const double o = qDegreesToRadians(omega), p = qDegreesToRadians(phi), k = qDegreesToRadians(kappa);
    const double co = std::cos(o), so = std::sin(o), cp = std::cos(p), sp = std::sin(p);
    const double ck = std::cos(k), sk = std::sin(k);
    QMatrix3x3 r;
    r(0,0) = float(ck*cp); r(0,1) = float(ck*sp*so-sk*co); r(0,2) = float(ck*sp*co+sk*so);
    r(1,0) = float(sk*cp); r(1,1) = float(sk*sp*so+ck*co); r(1,2) = float(sk*sp*co-ck*so);
    r(2,0) = float(-sp);   r(2,1) = float(cp*so);          r(2,2) = float(cp*co);
    return r;
}

inline QQuaternion opkQuaternion(const CameraPoseOpk &pose) {
    return QQuaternion::fromRotationMatrix(opkRotationMatrix(pose.omega, pose.phi, pose.kappa)).normalized();
}

inline CameraPoseOpk cameraPoseFromQuaternion(double x, double y, double z, const QQuaternion &q) {
    CameraPoseOpk pose;
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || q.isNull()) return pose;
    const auto r = q.normalized().toRotationMatrix();
    const double phi = std::asin(std::clamp(-double(r(2,0)), -1.0, 1.0));
    const double cp = std::cos(phi);
    pose = {x, y, z,
        cp > 1e-6 ? qRadiansToDegrees(std::atan2(double(r(2,1)), double(r(2,2)))) : 0.0,
        qRadiansToDegrees(phi),
        qRadiansToDegrees(cp > 1e-6 ? std::atan2(double(r(1,0)), double(r(0,0))) :
            std::atan2(-double(r(0,1)), double(r(1,1)))), true};
    return pose;
}

inline CameraPoseOpk cameraPoseFromJson(const QJsonObject &object) {
    CameraPoseOpk pose;
    const auto position = object.value(QStringLiteral("position")).toObject();
    if (position.isEmpty()) return pose;
    const double x = position.value(QStringLiteral("x")).toDouble(qQNaN());
    const double y = position.value(QStringLiteral("y")).toDouble(qQNaN());
    const double z = position.value(QStringLiteral("z")).toDouble(qQNaN());
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return pose;
    const auto angles = object.value(QStringLiteral("opk_deg")).toObject();
    if (!angles.isEmpty()) {
        pose = {x, y, z,
            angles.value(QStringLiteral("omega")).toDouble(qQNaN()),
            angles.value(QStringLiteral("phi")).toDouble(qQNaN()),
            angles.value(QStringLiteral("kappa")).toDouble(qQNaN()), true};
        pose.valid = std::isfinite(pose.omega) && std::isfinite(pose.phi) && std::isfinite(pose.kappa);
        return pose;
    }
    const auto rotation = object.value(QStringLiteral("orientation")).toObject();
    if (rotation.isEmpty()) return pose;
    const double w = rotation.value(QStringLiteral("w")).toDouble(qQNaN());
    const double qx = rotation.value(QStringLiteral("x")).toDouble(qQNaN());
    const double qy = rotation.value(QStringLiteral("y")).toDouble(qQNaN());
    const double qz = rotation.value(QStringLiteral("z")).toDouble(qQNaN());
    if (!std::isfinite(w) || !std::isfinite(qx) || !std::isfinite(qy) || !std::isfinite(qz)) return pose;
    return cameraPoseFromQuaternion(x, y, z, QQuaternion(float(w), float(qx), float(qy), float(qz)));
}

inline QJsonObject cameraOpkJson(const CameraPoseOpk &pose) {
    return {{QStringLiteral("omega"), pose.omega}, {QStringLiteral("phi"), pose.phi},
            {QStringLiteral("kappa"), pose.kappa}};
}
