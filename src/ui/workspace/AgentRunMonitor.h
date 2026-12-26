#pragma once
#include <QObject>
#include <QString>
#include <QVariantMap>
#include <memory>

namespace manduo::application { class Session; }

class AgentRunMonitor : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool active READ active NOTIFY changed)
    Q_PROPERTY(QString runId READ runId NOTIFY changed)
    Q_PROPERTY(QString status READ status NOTIFY changed)
    Q_PROPERTY(QString phase READ phase NOTIFY changed)
    Q_PROPERTY(QString stepSummary READ stepSummary NOTIFY changed)
    Q_PROPERTY(bool followLive READ followLive WRITE setFollowLive NOTIFY followLiveChanged)
    Q_PROPERTY(qint64 revision READ revision NOTIFY changed)
public:
    explicit AgentRunMonitor(QObject* parent = nullptr);
    void setSession(const std::shared_ptr<manduo::application::Session>& session);
    void poll();
    void markDisplayed(qint64 revision) { displayedRevision_=revision; }
    qint64 displayedRevision() const { return displayedRevision_; }

    bool active() const { return active_; }
    QString runId() const { return runId_; }
    QString status() const { return status_; }
    QString phase() const { return phase_; }
    QString stepSummary() const { return stepSummary_; }
    bool followLive() const { return followLive_; }
    void setFollowLive(bool on);
    qint64 revision() const { return revision_; }

    Q_INVOKABLE bool stopRun();

signals:
    void changed();
    void followLiveChanged();
    void committedRevision(qint64 revision);

private:
    std::shared_ptr<manduo::application::Session> session_;
    bool active_{false};
    bool followLive_{true};
    QString runId_;
    QString status_;
    QString phase_;
    QString stepSummary_;
    qint64 revision_{0};
    qint64 eventCursor_{0};
    qint64 displayedRevision_{-1};
    QString windowId_;
};
