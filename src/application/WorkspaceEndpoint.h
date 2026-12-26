#pragma once

#include <QDir>
#include <QLocalSocket>
#include <QStandardPaths>
#include <QUuid>

namespace manduo::workspace {
// Names, not project paths, are advertised. Only a live pipe can answer discovery.
inline QDir directory() {
    return QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
                + QStringLiteral("/BGXiong/Manduo/workspaces"));
}
inline QString endpoint(const QString& id) {
    const QUuid uuid(id);
    if (uuid.isNull() || uuid.toString(QUuid::WithoutBraces) != id) return {};
    return QStringLiteral("bgxiong-manduo-") + id;
}
constexpr int maxLine = 1024 * 1024;
}
