#pragma once
#include <QFile>
#include <QImage>
#include <QDataStream>

namespace manduo::media {
// Seek by the same source slot used by the original decoder, including VFR.
inline QImage proxyFrame(const QString& path,int slot) {
    if (path.isEmpty() || slot<0) return {};
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly) || f.read(4)!="MDP1") return {};
    QDataStream stream(&f);
    qint32 frames=0;
    stream>>frames;
    if (slot>=frames || !f.seek(8+8LL*slot)) return {};
    qint64 start{},end{};
    stream>>start>>end;
    if (start<8+8LL*(frames+1LL) || end<=start || end>f.size() || end-start>8388608 || !f.seek(start)) return {};
    return QImage::fromData(f.read(end-start),"JPEG");
}

}
