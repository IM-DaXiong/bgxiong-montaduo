#include "ProjectLibrary.h"
#include "Backend.h"
#include "CanvasSyncCache.h"
#include "project/Sqlite.h"
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonDocument>
#include <QLockFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUuid>
#include <QtConcurrentRun>

namespace manduo::library {
namespace {
bool plain(const QFileInfo& file) {
    return !file.isSymLink() && !file.isJunction();
}

bool validKey(const QString& key) {
    static const QRegularExpression valid("^(?:[a-f0-9]{64}|[a-f0-9]{32})$");
    return valid.match(key).hasMatch();
}

QJsonObject record(const QString& key) {
    const QString path = projectPath(key);
    if (path.isEmpty() || !plain(QFileInfo(path)) || !plain(QFileInfo(path + "/project.manduo"))
        || !QFileInfo(path + "/project.manduo").isFile()) return {};
    QFile info(path + "/library.json");
    if (!plain(QFileInfo(info)) || !info.open(QIODevice::ReadOnly)) return {};
    const auto obj = QJsonDocument::fromJson(info.readAll()).object();
    return obj["key"].toString() == key ? obj : QJsonObject{};
}

void atomicWrite(const QString& path, const QByteArray& bytes) {
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes)!=bytes.size() || !file.commit())
        throw std::runtime_error("无法写入项目目录，请检查磁盘空间与写入权限");
}
}

QString root() {
    const auto storage = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (storage.isEmpty()) return {};
    const auto projects = QDir(storage).filePath("projects");
    const auto managed = projects + "/managed";
    if (!plain(QFileInfo(projects)) || !plain(QFileInfo(managed))) return {};
    return managed;
}

QString projectPath(const QString& key) {
    const auto base = root();
    if (base.isEmpty() || !validKey(key)) return {};
    return base + "/" + key;
}

QString managedKey(const QString& path) {
    const auto info = QFileInfo(path);
    const auto expected = projectPath(info.fileName());
    if (expected.isEmpty() || QDir(info.absoluteFilePath()) != QDir(expected)) return {};
    return info.fileName();
}

std::shared_ptr<QLockFile> acquire(const QString& key) {
    const auto path = projectPath(key);
    if (path.isEmpty() || !plain(QFileInfo(path)) || !QDir().mkpath(root()))
        throw std::runtime_error("无法访问项目目录");
    auto lock = std::make_shared<QLockFile>(path + ".lock");
    lock->setStaleLockTime(0);
    if (!lock->tryLock()) throw std::runtime_error("项目正在使用中，请先关闭该项目再重试");
    return lock;
}

void registerProject(const QString& key, const QString& name, const QString& source) {
    const auto path = projectPath(key);
    if (path.isEmpty()) throw std::runtime_error("无效的项目目录");
    const QJsonObject obj{{"key",key},{"name",name},{"source",source}};
    atomicWrite(path+"/library.json", QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

// A database-only snapshot preserves the existing explicit "discard edits"
// action. Media stay in the same content-addressed project across launches.
void captureBaseline(const QString& path, const std::shared_ptr<application::Session>& session) {
    QTemporaryDir stage(path + "/baseline-XXXXXX");
    if (!stage.isValid()) throw std::runtime_error("无法保存导入基线");
    session->store().saveRecovery(pathFromUtf8(stage.path().toStdString()));
    QFile input(stage.filePath("project.manduo"));
    QSaveFile output(path + "/baseline.db");
    if (!input.open(QIODevice::ReadOnly) || !output.open(QIODevice::WriteOnly))
        throw std::runtime_error("无法创建剪辑恢复点");
    while (!input.atEnd()) {
        const auto data = input.read(1024*1024);
        if (data.isEmpty() || output.write(data)!=data.size()) throw std::runtime_error("写入剪辑恢复点失败");
    }
    if (!output.commit()) throw std::runtime_error("无法保存剪辑恢复点");
}

void discardChanges(const std::shared_ptr<application::Session>& session) {
    const auto source=session->root() / "baseline.db";
    if (!std::filesystem::is_regular_file(source) || std::filesystem::is_symlink(source))
        throw std::runtime_error("缺少剪辑恢复点，请保存副本");
    sqlite3* db = nullptr;
    auto rc = sqlite3_open_v2(pathToUtf8(source).c_str(),&db,SQLITE_OPEN_READONLY,nullptr);
    project::DbPtr input(db);
    project::check(rc,db,"open edit baseline");
    auto* target=session->store().raw();
    auto* backup=sqlite3_backup_init(target,"main",db,"main");
    if (!backup) throw std::runtime_error("当前项目正忙，请稍后重试");
    rc=sqlite3_backup_step(backup,-1);
    const auto finished=sqlite3_backup_finish(backup);
    project::check(rc,target,"restore edit baseline");
    project::check(finished,target,"finish edit baseline");
}

static void checkMediaReferences(const QString& folder, const QString& project, bool ownProject) {
    const auto dbPath=QDir(project).filePath("project.manduo");
    if (!QFileInfo(dbPath).isFile()) return;
    const auto prefix=QFileInfo(folder).canonicalFilePath()+"/";
    auto inside=[&](const QString& path) {
        return !path.isEmpty() && QFileInfo(path).canonicalFilePath().startsWith(prefix,Qt::CaseInsensitive);
    };
    if (!ownProject && inside(dbPath)) throw std::runtime_error("目录包含其他项目，已停止清理");
    sqlite3* raw=nullptr;
    const auto rc=sqlite3_open_v2(dbPath.toStdString().c_str(),&raw,SQLITE_OPEN_READONLY,nullptr);
    project::DbPtr db(raw);
    project::check(rc,raw,"check project media");
    auto media=project::prepare(raw,"SELECT original_path,relative_path FROM media_object");
    int state;
    while ((state=sqlite3_step(media.get()))==SQLITE_ROW) {
        const auto original=QString::fromStdString(project::columnText(media.get(),0));
        const auto relative=QString::fromStdString(project::columnText(media.get(),1));
        // Match ProjectStore::readBinAsset: an existing local replica wins.
        // Managed live media records also point original_path at that replica.
        const auto retained=QDir(project).filePath(relative);
        if (!relative.isEmpty() && QFileInfo(retained).isFile()) {
            if (!ownProject && inside(retained))
                throw std::runtime_error("目录内有其他项目引用的文件，已停止清理");
            if (!ownProject || QFileInfo(original)==QFileInfo(retained)) continue;
        }
        if (inside(original))
            throw std::runtime_error("目录内有原素材或其他项目引用的文件，已停止清理");
    }
    project::check(state,raw,"check media paths");
}

static void clean(const QString& key, bool removeProject, QStringList projects) {
    auto lease=acquire(key);
    if (record(key).isEmpty()) throw std::runtime_error("项目目录已变化，请刷新列表");
    const auto path=projectPath(key);
    const auto folder=removeProject?path:path+"/cache/thumbs";
    const auto info=QFileInfo(folder);
    if (!plain(info) || !plain(QFileInfo(info.absolutePath())))
        throw std::runtime_error("项目目录包含链接，已停止清理");
    if (!info.exists()) return;
    QDirIterator files(folder,QDir::AllEntries|QDir::Hidden|QDir::System|QDir::NoDotAndDotDot,
                       QDirIterator::Subdirectories);
    while(files.hasNext()) {
        files.next();
        if (!plain(files.fileInfo()))
            throw std::runtime_error("项目目录包含链接，已停止清理");
    }
    // Only the managed project belongs to this operation. Older explicit
    // saves, standalone snapshots and other registered projects are readers.
    const auto storage=QFileInfo(root()).absolutePath();
    const auto dirs=QDir::Dirs|QDir::NoDotAndDotDot|QDir::NoSymLinks;
    for (const auto& base : {root(),storage}) {
        for (const auto& candidate:QDir(base).entryList(dirs))
            if (validKey(candidate)) projects.append(base+"/"+candidate);
    }
    const auto saved=storage+"/canvas-saves";
    for (const auto& id:QDir(saved).entryList(dirs)) {
        const auto base=saved+"/"+id;
        for (const auto& gen:QDir(base).entryList(dirs)) projects.append(base+"/"+gen);
    }
    projects.removeDuplicates();
    for (const auto& other:projects) {
        if (!other.isEmpty()) checkMediaReferences(folder,other,QDir(other)==QDir(path));
    }
    if (!QDir(folder).removeRecursively())
        throw std::runtime_error("清理未完成，请关闭占用项目的程序后重试");
}
} // namespace manduo::library

bool Backend::createMediaProject(const QString& source) {
    try {
        const auto key=QUuid::createUuid().toString(QUuid::Id128);
        const auto path=manduo::library::projectPath(key);
        auto lease=manduo::library::acquire(key);
        const auto stem=QDir(source).dirName();
        const auto name=(stem.isEmpty()?QStringLiteral("本地素材"):stem) + QStringLiteral(" · ")
                        + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss-zzz");
        auto next=manduo::application::SessionRegistry::instance().create(
            manduo::pathFromUtf8(path.toStdString()),key.toStdString(),name.toStdString(),{25,1});
        manduo::library::registerProject(key,name,QStringLiteral("本地目录"));
        activateProject(next,std::move(lease));
        return true;
    } catch (const std::exception& ex) {
        refresh(mapProjectError(QString::fromUtf8(ex.what())));
        return false;
    }
}

QVariantList Backend::projectLibrary() const {
    QVariantList rows;
    const auto base=manduo::library::root();
    if (!base.isEmpty()) {
        auto settings=appSettings();
        for (const auto& item:canvasProjects()) {
            const auto snapshot=item.toMap();
            const auto id=snapshot["id"].toString();
            if (settings.value("hiddenSnapshots/"+id).toBool()) continue;
            const auto path=QFileInfo(base).absolutePath()+"/"+id;
            rows.append(QVariantMap{{"name",snapshot["name"]},{"key",path},{"source",QStringLiteral("画布快照")},
                {"current",sameProjectDir(path,projectPath())},{"managed",false}});
        }
        for (const auto& key : QDir(base).entryList(QDir::Dirs|QDir::NoDotAndDotDot|QDir::NoSymLinks,QDir::Time)) {
            auto info=manduo::library::record(key);
            if (info.isEmpty()) continue;
            info["current"]=sameProjectDir(manduo::library::projectPath(key),projectPath());
            info["managed"]=true;
            rows.append(info.toVariantMap());
        }
    }
    auto known=appSettings().value("libraryProjects").toStringList();
    for (const auto& item:recentProjects_) {
        const auto path=item.toMap()["path"].toString();
        if (!known.contains(path)) known.append(path);
    }
    for (const auto& path:known) {
        if (path.isEmpty() || isInternalManagedPath(path)) continue;
        rows.append(QVariantMap{{"name",QFileInfo(path).fileName()},{"key",path},{"source",path},
            {"current",sameProjectDir(path,projectPath())},{"managed",false}});
    }
    return rows;
}

bool Backend::openLibraryProject(const QString& key) {
    if (isCanvasSnapshotPath(key)) return beginUserDirectoryAction(SwitchPurpose::OpenDir,key,false);
    if (manduo::library::projectPath(key).isEmpty()) return openRecentProject(key);
    if (manduo::library::record(key).isEmpty()) {
        refresh(QStringLiteral("找不到该项目，请刷新列表"));
        return false;
    }
    return beginUserDirectoryAction(SwitchPurpose::OpenDir,manduo::library::projectPath(key),false);
}

bool Backend::cleanLibraryProject(const QString& key,bool removeProject) {
    if (libraryCleaning_ || (isManagedCanvas() && liveCanvasId_==key) ||
        sameProjectDir(projectPath(),manduo::library::projectPath(key)) || canvasBusy() || importing()) return false;
    if (manduo::library::projectPath(key).isEmpty()) {
        if (!removeProject || sameProjectDir(key,projectPath())) return false;
        if (isCanvasSnapshotPath(key)) {
            appSettings().setValue("hiddenSnapshots/"+QFileInfo(key).fileName(),true);
            emit libraryCleaned(QStringLiteral("已移除记录"));
            return true;
        }
        if (isInternalManagedPath(key)) return false;
        removeRecentProject(key);
        auto settings=appSettings();
        auto known=settings.value("libraryProjects").toStringList();
        known.removeAll(key);
        settings.setValue("libraryProjects",known);
        settings.sync();
        emit libraryCleaned(QStringLiteral("已移除记录"));
        return true;
    }
    libraryCleaning_=true;
    auto* task=new QFutureWatcher<QString>(this);
    connect(task,&QFutureWatcher<QString>::finished,this,[this,task,key,removeProject] {
        const auto error=task->result();
        task->deleteLater();
        libraryCleaning_=false;
        if (error.isEmpty() && removeProject) appSettings().remove("syncedCanvas/"+key);
        emit libraryCleaned(!error.isEmpty()?error:removeProject?QStringLiteral("已删除项目"):QStringLiteral("已清理缩略图缓存"));
    });
    auto projects=appSettings().value("libraryProjects").toStringList();
    projects.append(projectPath());
    for (const auto& item:recentProjects_) projects.append(item.toMap()["path"].toString());
    task->setFuture(QtConcurrent::run([key,removeProject,projects] {
        try {manduo::library::clean(key,removeProject,projects);return QString{};}
        catch(const std::exception& e){return QString::fromUtf8(e.what());}
    }));
    return true;
}
