#pragma once
#include "application/WorkspaceEndpoint.h"
#include "application/Session.h"
#include <QDeadlineTimer>
#include <QLockFile>
#include <nlohmann/json.hpp>

namespace manduo::workspace {
using Json = nlohmann::json;

inline QStringList windows() {
    QStringList ids;
    for (const auto& file : directory().entryList({"*.live"}, QDir::Files | QDir::NoSymLinks)) {
        const auto id = file.chopped(5);
        if (endpoint(id).isEmpty()) continue;
        QLockFile marker(directory().filePath(file));
        marker.setStaleLockTime(0);
        if (!marker.tryLock(0)) ids << id;
    }
    return ids;
}

inline bool send(QLocalSocket& peer, const Json& message) {
    const auto line = QByteArray::fromStdString(message.dump()) + '\n';
    if (line.size() > maxLine || peer.write(line) != line.size()) return false;
    return !peer.bytesToWrite() || peer.waitForBytesWritten(1000);
}

inline Json call(const QString& id, const Json& request, int timeoutMs) {
    const auto address = endpoint(id);
    if (address.isEmpty()) return {{"ok",false},{"code","invalid_workspace_id"}};
    QLocalSocket socket;
    socket.setReadBufferSize(maxLine);
    socket.connectToServer(address);
    if (!socket.waitForConnected(500) || !send(socket, request))
        return {{"ok",false},{"code","workspace_unavailable"}};
    QDeadlineTimer limit(timeoutMs);
    while (!socket.canReadLine() && !limit.hasExpired() && socket.waitForReadyRead(int(limit.remainingTime()))) {}
    if (socket.canReadLine()) {
        auto reply = Json::parse(socket.readLine().toStdString(), nullptr, false);
        if (reply.is_object()) return reply;
    }
    return {{"ok",false},{"code","workspace_reply_missing"},
            {"nextAction","Check the workspace and managed projects before retrying. Do not repeat a pending import."}};
}

inline Json list() {
    auto rows = Json::array();
    for (const auto& id : windows()) {
        auto row = call(id, {{"action","status"}}, 750);
        if (row.value("ok",false)) rows.push_back(std::move(row));
    }
    return {{"ok",true},{"workspaces",std::move(rows)}};
}

// A connection is a single activity lease. A tool error or killed MCP process
// ends it too. Application work never depends on a display accepting a lease.
class Activity {
    std::vector<std::unique_ptr<QLocalSocket>> peers_;
public:
    Activity(const application::Session* session, const std::string& name, const Json& args, void (*startQt)()) {
        if (!session) return;
        std::string action;
        if (name == "manduo_shot_analysis_start" || name == "manduo_detect_cuts" ||
            name == "manduo_analyze_source_audio" || name == "manduo_transcribe_source")
            action = "analysis";
        else if (name == "manduo_import_asset" || name == "manduo_import_assets" ||
                 name == "manduo_import_canvas") action = "assets";
        else return;
        const auto total = args.contains("items") ? args.at("items").size() : 1u;
        const auto targets=windows();
        if (!targets.isEmpty()) startQt();
        for (const auto& id : targets) {
            auto peer = std::make_unique<QLocalSocket>();
            peer->connectToServer(endpoint(id));
            if (peer->waitForConnected(150) &&
                send(*peer, {{"action",action},{"path",pathToUtf8(session->root())},
                             {"projectId",session->projectId()},{"total",total}}))
                peers_.push_back(std::move(peer));
        }
    }
    void report(const Json& message) {
        for (auto& peer : peers_)
            if (peer->state() == QLocalSocket::ConnectedState) send(*peer, message);
    }
    void imported(const std::string& id) {
        if (!peers_.empty()) report({{"asset",id}});
    }
    void canvas(const Json& snapshot) {
        if (peers_.empty() || !snapshot.contains("versions")) return;
        for (const auto& v : snapshot.at("versions")) {
            if (v.is_object()) imported(v.value("assetVersionId",v.value("id","")));
        }
    }
};
}
