#pragma once
#include "application/AsrBatch.h"
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QThread>
#include <atomic>

namespace manduo::captions {
// Synchronous only on the worker thread. Only one extracted sound file is
// visible to the batch tool. Neither source folders nor export folders qualify.
inline QString run(const QString& service,const QStringList& arguments,const QString& ffmpeg,
                   const QString& path,double start,double duration,const QString& language,
                   const QTemporaryDir& stage,const std::atomic_bool& cancel) {
    const auto in=stage.filePath("input"),out=stage.filePath("output");
    if (!stage.isValid() || !QDir().mkdir(in) || !QDir().mkdir(out)) return "请检查临时目录剩余空间";
    QElapsedTimer clock;clock.start();
    QProcess extract;
    extract.setStandardErrorFile(QProcess::nullDevice());
    extract.start(ffmpeg,{"-nostdin","-v","error","-ss",QString::number(start,'f',9),"-i",path,
        "-t",QString::number(duration,'f',9),"-map","0:a:0","-vn","-ac","1","-ar","16000","-c:a","pcm_s16le",in+"/clip.wav"});
    while (!extract.waitForFinished(100)) {
        if (cancel || clock.elapsed()>300000 || extract.state()==QProcess::NotRunning) {
            extract.kill();extract.waitForFinished(1000);return "无法准备音频，请检查原件或缩短片段";
        }
    }
    if (cancel || extract.exitStatus()!=QProcess::NormalExit || extract.exitCode()!=0 ||
        QFileInfo(in+"/clip.wav").size()<=80) return "所选片段没有可读取的声音";
    QProcess child;
    auto env=QProcessEnvironment::systemEnvironment();
    env.insert("ANY2TEXT_INPUT_ROOT",in);
    env.insert("ANY2TEXT_OUTPUT_ROOT",out);
    child.setProcessEnvironment(env);
    child.setWorkingDirectory(stage.path());
    child.setStandardErrorFile(QProcess::nullDevice());
    child.start(service,arguments);
    if (!child.waitForStarted(5000)) return "请检查 Any2Text 组件是否可用";
    struct Shutdown {
        QProcess& p;
        ~Shutdown() {
            p.closeWriteChannel();
            if (p.state()!=QProcess::NotRunning && !p.waitForFinished(1000)) {p.kill();p.waitForFinished(2000);}
        }
    } shutdown{child};
    int request=0;
    auto rpc=[&](QString method,QJsonObject args) -> QJsonObject {
        if (cancel || child.state()!=QProcess::Running) return {};
        QJsonObject req{{"jsonrpc","2.0"},{"id",++request},{"method",method},{"params",args}};
        if (child.write(QJsonDocument(req).toJson(QJsonDocument::Compact)+'\n')<0) return {};
        QElapsedTimer elapsed;elapsed.start();
        while (!cancel && elapsed.elapsed()<45000 && child.state()==QProcess::Running) {
            if (child.bytesAvailable()>8*1024*1024) return {};
            if (!child.canReadLine()) {child.waitForReadyRead(100);continue;}
            auto reply=QJsonDocument::fromJson(child.readLine()).object();
            if (reply["id"].toInt()==request) return reply["result"].toObject();
        }
        return {};
    };
    if (!rpc("initialize",{{"protocolVersion","2025-11-25"},{"capabilities",QJsonObject{}},
            {"clientInfo",QJsonObject{{"name","Manduo"},{"version","1"}}}}).contains("capabilities"))
        return "请检查 Any2Text 是否支持字幕接口";
    child.write("{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}\n");
    auto call=[&](QString name,QJsonObject args) {
        auto reply=rpc("tools/call",{{"name","any2text_"+name},{"arguments",args}});
        auto rows=reply["content"].toArray();
        if (rows.isEmpty()) return QJsonObject{};
        if (reply["isError"].toBool(true)) return QJsonObject{{"error", rows.first().toObject()["text"]}};
        return QJsonDocument::fromJson(rows.first().toObject()["text"].toString().toUtf8()).object();
    };
    auto result=call("start",{{"inputDir","."},{"outputDir","."},{"language",language}});
    auto identity=[](const QJsonObject& row) {
        return application::AsrBatch{row["batchId"].toString().toStdString(),row["modelId"].toString().toStdString(),
            row["modelName"].toString().toStdString(),row["modelSelection"].toString().toStdString(),
            row["timing"].toString().toStdString()};
    };
    const auto batch=identity(result);
    if (!result["error"].toString().isEmpty()) return result["error"].toString();
    if (!batch.validFor({}) || result["total"].toInt()!=1 || !result["running"].isBool())
        return "请启动比格熊并检查该语言的本地默认识别模型";
    clock.restart();
    while (!cancel && result["running"].toBool() && clock.elapsed()<3600000) {
        for (int i=0;i<10 && !cancel;++i) QThread::msleep(100);
        result=call("status",{{"batchId",QString::fromStdString(batch.batchId)}});
        if (!result["running"].isBool() || identity(result)!=batch) return "转写连接中断，请检查比格熊后重试";
    }
    auto files=result["files"].toArray();
    const QFileInfo srt(out+"/clip.wav.srt");
    if (cancel || result["running"].toBool(true) || files.size()!=1 ||
        files.first().toObject()["status"].toString()!="saved" || !srt.isFile() || srt.isSymLink())
        return "未取得字幕，请检查素材和本地转写模型";
    return {};
}
}
