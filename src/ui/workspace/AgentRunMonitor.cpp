#include "AgentRunMonitor.h"
#include "application/RoughCutRun.h"
#include "application/Session.h"
#include <QSettings>
#include <QUuid>

AgentRunMonitor::AgentRunMonitor(QObject* parent) : QObject(parent), windowId_(QUuid::createUuid().toString(QUuid::WithoutBraces)) {
    QSettings s("BGXiong", "Manduo");
    followLive_ = s.value("agent/followLive", true).toBool();
}

void AgentRunMonitor::setFollowLive(bool on) {
    if (followLive_ == on) return;
    followLive_ = on;
    QSettings s("BGXiong", "Manduo");
    s.setValue("agent/followLive", followLive_);
    emit followLiveChanged();
}

void AgentRunMonitor::setSession(const std::shared_ptr<manduo::application::Session>& session) {
    if (session_) {
        try {
            manduo::application::RoughCutRun run(session_->store());
            run.clearSubscription(windowId_.toStdString());
        } catch (...) {
        }
    }
    session_ = session;
    displayedRevision_ = session_ ? session_->store().currentRevision() : -1;
    runId_.clear();
    status_.clear();
    phase_.clear();
    stepSummary_.clear();
    revision_ = 0;
    eventCursor_ = 0;
    active_ = false;
    emit changed();
    poll();
}

void AgentRunMonitor::poll() {
    if (!session_) {
        if (active_) { active_ = false; emit changed(); }
        return;
    }
    try {
        // The persisted revision also covers standalone edits and runs that
        // both started and finished between two polling intervals.
        const auto current = session_->store().currentRevision();
        if (current != displayedRevision_) {
            emit committedRevision(current);
            displayedRevision_ = current;
        }
        manduo::application::RoughCutRun run(session_->store());
        const auto seqIds = session_->store().sequenceIds();
        if (seqIds.empty()) {
            if (active_) { active_ = false; emit changed(); }
            return;
        }
        auto active = run.activeForSequence(seqIds.front());
        if (!active) {
            run.clearSubscription(windowId_.toStdString());
            // Keep last terminal snapshot briefly readable via latest stopped/completed if any.
            if (active_) {
                active_ = false;
                status_ = status_.isEmpty() ? "idle" : status_;
                phase_ = "idle";
                stepSummary_.clear();
                emit changed();
            }
            return;
        }
        const auto incomingRun = QString::fromStdString(active->runId);
        if (incomingRun != runId_) eventCursor_ = 0;
        const auto beforeRev = revision_;
        const bool wasActive = active_;
        active_ = true;
        runId_ = incomingRun;
        status_ = QString::fromStdString(active->status);
        revision_ = active->revision;
        auto st = run.status(active->runId, eventCursor_);
        if (st.value("ok", false)) {
            const auto events = st.at("events");
            for (const auto& ev : events) {
                eventCursor_ = ev.value("eventSeq", eventCursor_);
                phase_ = QString::fromStdString(ev.value("phase", ""));
                if (ev.contains("target") && !ev.at("target").is_null()) {
                    stepSummary_ = QString::fromStdString(ev.at("target").dump());
                    if (stepSummary_.size() > 120) stepSummary_ = stepSummary_.left(117) + "...";
                } else if (phase_ == "ready") {
                    stepSummary_ = QStringLiteral("已绑定工程，等待选片");
                } else if (phase_ == "committed") {
                    stepSummary_ = QStringLiteral("已落剪 revision %1").arg(ev.value("revision", revision_));
                } else if (phase_ == "observe") {
                    stepSummary_ = QStringLiteral("观察中");
                } else if (phase_ == "stopping" || phase_ == "stopped") {
                    stepSummary_ = QStringLiteral("已终止（保留已落剪步骤）");
                }
            }
            auto snap = st.at("run");
            status_ = QString::fromStdString(snap.value("status", active->status));
            revision_ = snap.value("revision", revision_);
        }
        run.touchSubscription(windowId_.toStdString(), active->runId);
        if (!wasActive || beforeRev != revision_ || !stepSummary_.isEmpty()) emit changed();
        else emit changed();
    } catch (...) {
        // Keep UI alive if DB briefly locked.
    }
}

bool AgentRunMonitor::stopRun() {
    if (!session_ || runId_.isEmpty()) return false;
    try {
        manduo::application::RoughCutRun run(session_->store());
        auto out = run.stop(runId_.toStdString());
        poll();
        return out.value("ok", false);
    } catch (...) {
        return false;
    }
}
