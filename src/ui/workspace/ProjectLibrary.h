#pragma once

#include "application/Session.h"
#include <QJsonObject>
#include <QString>
#include <memory>

class QLockFile;

namespace manduo::library {
QString root();
QString projectPath(const QString& key);
QString managedKey(const QString& path);
std::shared_ptr<QLockFile> acquire(const QString& key);
void registerProject(const QString& key, const QString& name, const QString& source);
void captureBaseline(const QString& projectPath, const std::shared_ptr<manduo::application::Session>& session);
void discardChanges(const std::shared_ptr<manduo::application::Session>& session);
} // namespace manduo::library
