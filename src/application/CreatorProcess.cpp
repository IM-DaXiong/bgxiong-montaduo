#include "CreatorProcess.h"
#include <QFileInfo>
#include <QProcess>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace manduo::application {
using Json=nlohmann::json;
static Json failure(const std::string& code) {
    return {{"ok",false},{"code",code},{"timelineChanged",false}};
}

// The host supplies both absolute paths. Never infer a data domain from PATH, the
// open project, agent arguments, or another running user session.
Json creatorProcess(QStringList cmd, const std::string& input,bool raw) {
    const QFileInfo exe(qEnvironmentVariable("BGXIONG_CREATOR_CLI"));
    const QFileInfo root(qEnvironmentVariable("BGXIONG_CREATOR_DATA_ROOT"));
    if (!exe.isAbsolute() || !exe.isFile() || !root.isAbsolute() || !root.isDir())
        return failure("motion_host_unbound");
    QProcess process;
#ifdef Q_OS_WIN
    process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) {
        args->flags |= CREATE_NO_WINDOW;
    });
#endif
    process.setWorkingDirectory(exe.absolutePath());
    process.start(exe.absoluteFilePath(), QStringList{"--data-root", root.absoluteFilePath(), "--json"} + cmd);
    if (!process.waitForStarted(4000)) return failure("motion_host_unavailable");
    if (!input.empty()) process.write(input.data(), qint64(input.size()));
    process.closeWriteChannel();
    if (!process.waitForFinished(30000)) {
        process.kill();
        process.waitForFinished(2000);
        return failure("motion_outcome_unknown");
    }
    auto response = Json::parse(process.readAllStandardOutput().toStdString(), nullptr, false);
    if (!raw && response.is_object() && response.contains("structuredContent"))
        response = response.at("structuredContent").get<Json>();
    if (!response.is_object()) return failure("motion_host_invalid_reply");
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        response["ok"] = false;
        if (!response.contains("code")) response["code"] = "motion_host_call_failed";
    }
    return response;
}

}
