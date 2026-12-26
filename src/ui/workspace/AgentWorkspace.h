#pragma once

#include "Backend.h"
#include "application/WorkspaceEndpoint.h"
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLockFile>
#include <QPointer>
#include <QTimer>
#include <algorithm>

// One user-only local pipe per editor. A socket represents one request.
// No remote filesystem API: directory import always goes through Backend.
class AgentWorkspace final : public QObject {
    Backend& editor_;
    QLocalServer server_;
    const QString id_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
    QLockFile marker_{manduo::workspace::directory().filePath(id_ + ".live")};
    QPointer<QLocalSocket> analysis_, assets_;
    bool directoryPending_ = false;

    QJsonObject snapshot() const {
        return {{"ok",true},{"workspaceId",id_},{"pid",QCoreApplication::applicationPid()},
                {"projectId",editor_.projectId()},{"name",editor_.projectName()},
                {"path",editor_.projectPath()},{"revision",editor_.revision()},
                {"displayedRevision",editor_.agentMonitor_.displayedRevision()},
                {"busy",directoryPending_ || editor_.importing() || editor_.canvasBusy()},
                {"analyzing",editor_.shotAnalysisBusy_}};
    }
    static void reply(QLocalSocket* socket,const QJsonObject& data) {
        socket->write(QJsonDocument(data).toJson(QJsonDocument::Compact) + '\n');
        socket->disconnectFromServer();
    }
    void startDirectory(QLocalSocket* socket,const QString& path) {
        if (directoryPending_ || editor_.importing() || editor_.canvasBusy() ||
            editor_.agentRunActive() || assets_ || editor_.shotAnalysisBusy_)
            return reply(socket,{{"ok",false},{"code","workspace_busy"}});
        if (!QDir::isAbsolutePath(path) || !QFileInfo(path).isDir() || path.contains(QChar::Null))
            return reply(socket,{{"ok",false},{"code","invalid_directory"}});
        directoryPending_ = true;
        if (!editor_.importDirectory(path)) {
            directoryPending_ = false;
            return reply(socket,{{"ok",false},{"code","directory_rejected"},{"message",editor_.statusText()}});
        }
        connect(&editor_, &Backend::directoryImportFinished, this,
                [this,guard=QPointer<QLocalSocket>(socket)](bool success,const QString& error){
            directoryPending_ = false;
            if (!guard || guard->state()!=QLocalSocket::ConnectedState) return;
            if (!success) return reply(guard,{{"ok",false},{"code","directory_failed"},{"message",error}});
            try {
                auto result=snapshot();
                result["message"]=editor_.statusText();
                reply(guard,result);
            }
            catch (const std::exception& ex) {
                reply(guard,{{"ok",false},{"code","workspace_error"},{"message",QString::fromUtf8(ex.what())}});
            }
        },Qt::SingleShotConnection);
    }
    void activity(QLocalSocket* socket,const QJsonObject& request,bool analysis) {
        const auto path=editor_.projectPath(), project=editor_.projectId();
        if (path.isEmpty() || project!=request.value("projectId").toString() ||
            QDir(path)!=QDir(request.value("path").toString()) || (analysis?editor_.shotAnalysisBusy_:!assets_.isNull())) {
            socket->disconnectFromServer();
            return;
        }
        auto current=[this,path,project]{return editor_.projectPath()==path && editor_.projectId()==project;};
        auto total=std::max(1,request.value("total").toInt());
        auto ids=std::make_shared<QStringList>();
        if (analysis) {
            analysis_=socket;
            editor_.shotAnalysisBusy_=true;
            emit editor_.agentAnalysisProgress(QStringLiteral("正在分析素材"),0,total);
        } else {
            assets_=socket;
            emit editor_.importFlowStarted(QStringLiteral("正在导入素材"));
        }
        auto receive=[this,socket,analysis,current,total,ids]{
            while (socket->canReadLine()) {
                const auto row=QJsonDocument::fromJson(socket->readLine()).object();
                if (!current()) continue;
                if (analysis && socket==analysis_ && row.contains("done"))
                    emit editor_.agentAnalysisProgress(QStringLiteral("正在分析素材"),std::clamp(row.value("done").toInt(),0,total),total);
                else if (!analysis && socket==assets_) {
                    const auto id=row.value("asset").toString();
                    if (!id.isEmpty()) ids->append(id);
                }
            }
        };
        connect(socket,&QLocalSocket::readyRead,this,receive);
        connect(socket,&QLocalSocket::disconnected,this,[this,socket,current,analysis,receive,ids]{
            receive();
            if (analysis && socket==analysis_) {
                analysis_.clear();
                editor_.shotAnalysisBusy_=false;
                if (current()) emit editor_.agentAnalysisProgress({},0,0);
            } else if (!analysis && socket==assets_) {
                assets_.clear();
                if (current()) {
                    editor_.invalidateNames();
                    emit editor_.projectChanged();
                    editor_.prepareImportThumbs(*ids);
                }
            }
        });
        receive();
    }
    void accept(QLocalSocket* socket) {
        socket->setReadBufferSize(manduo::workspace::maxLine);
        connect(socket,&QLocalSocket::disconnected,socket,&QObject::deleteLater);
        const auto parse=[this,socket]{
            if (!socket->canReadLine() || socket->property("accepted").toBool()) return;
            socket->setProperty("accepted",true);
            const auto request=QJsonDocument::fromJson(socket->readLine()).object();
            const auto op=request.value("action").toString();
            try {
                if (op=="status") reply(socket,snapshot());
                else if (op=="directory") startDirectory(socket,request.value("directory").toString());
                else if (op=="analysis" || op=="assets") activity(socket,request,op=="analysis");
                else reply(socket,{{"ok",false},{"code","invalid_operation"}});
            } catch (const std::exception& ex) {
                if (op=="directory") directoryPending_=false;
                reply(socket,{{"ok",false},{"code","workspace_error"},{"message",QString::fromUtf8(ex.what())}});
            }
        };
        connect(socket,&QLocalSocket::readyRead,this,parse);
        QTimer::singleShot(5000,socket,[socket]{if (!socket->property("accepted").toBool()) socket->abort();});
        parse();
    }
public:
    explicit AgentWorkspace(Backend& editor):QObject(&editor),editor_(editor){
        server_.setSocketOptions(QLocalServer::UserAccessOption);
        connect(&server_,&QLocalServer::newConnection,this,[this]{
            while (auto* socket=server_.nextPendingConnection()) accept(socket);
        });
        if (!manduo::workspace::directory().mkpath(".") ||
            !server_.listen(manduo::workspace::endpoint(id_)) || !marker_.tryLock(0)) {
            qWarning()<<"[MANDUO_WORKSPACE] Local editor discovery unavailable"<<server_.errorString();
            server_.close();
        }
    }
};
