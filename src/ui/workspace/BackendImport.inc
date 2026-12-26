// Included by Backend.cpp after its platform file pickers and thumbnail helpers.
static QString canvasProjectName(const QJsonObject& snapshot, const QString& fallback) {
    const auto context=snapshot["episodeContext"].toObject();
    const auto story=context["storyName"].toString().trimmed();
    const auto episode=context["episodeTitle"].toString().trimmed();
    if (!episode.isEmpty()) return story.isEmpty()?episode:story+QStringLiteral(" · ")+episode;
    if (!story.isEmpty()) return story;
    for (const auto* key:{"name","episodeName","storyName"}) {
        const auto value=snapshot[key].toString().trimmed();
        if (!value.isEmpty()) return value;
    }
    return fallback;
}

static QStringList canvasIds(const manduo::project::CanvasImportResult& report) {
    QStringList ids;
    for (const auto& id:report.acceptedVersionIds) ids.append(QString::fromStdString(id));
    return ids;
}

bool Backend::importDirectoryPrompt() {
    const auto path=nativePickFolder(L"导入素材目录");
    return !path.isEmpty() && importDirectory(path);
}

bool Backend::importDirectory(const QString& directory) {
    QString reason;
    if (switchBlockedByBusy(&reason) || pendingSwitch_.purpose!=SwitchPurpose::None || canvasDirty()) {
        refresh(reason.isEmpty()?QStringLiteral("请先保存当前画布剪辑，再导入目录"):reason);
        return false;
    }
    const QFileInfo folder(directory);
    const auto root=folder.canonicalFilePath();
    if (!folder.isDir() || root.isEmpty() || !folder.isReadable() || isInternalManagedPath(root)) {
        refresh(QStringLiteral("请选择可读取的外部素材目录"));
        return false;
    }
    endThumbBatch();
    const auto cancel=importCancel_=std::make_shared<std::atomic_bool>(false);
    pendingDirectory_=true;
    emit importingChanged();
    emit importFlowStarted(QStringLiteral("正在扫描目录"));
    refresh(QStringLiteral("正在扫描素材目录"));
    auto* scan=new QFutureWatcher<QStringList>(this);
    connect(scan,&QFutureWatcher<QStringList>::finished,this,[this,scan,root,cancel]{
        scan->deleteLater();
        if (*cancel || importCancel_!=cancel) return;
        const auto paths=scan->result();
        importCancel_.reset();
        if (paths.isEmpty()) refresh(QStringLiteral("目录中没有可导入的素材"));
        else if (createMediaProject(root) && queuePaths(paths,-1,{},true)) return;
        pendingDirectory_=false;
        emit importingChanged();
        emit importThumbsPrepared({});
        emit directoryImportFinished(false,statusText());
    });
    scan->setFuture(QtConcurrent::run([root,cancel]{
        QStringList paths;
        const QSet<QString> extra{"jpg","jpeg","png","bmp","webp","gif","tiff","tif","avif","heic",
                                  "opus","oga","wma","ac3","mka","aifc","m2ts","mts","ts","flv","wmv","3gp"};
        QDirIterator it(root,QDir::Files|QDir::Readable|QDir::NoSymLinks,QDirIterator::Subdirectories);
        while (!*cancel && it.hasNext()) {
            const auto path=it.next();
            if (looksAudioPath(path) || looksVideoPath(path) || extra.contains(it.fileInfo().suffix().toLower()))
                paths.append(path);
        }
        paths.sort(Qt::CaseInsensitive);
        return paths;
    }));
    return true;
}

void Backend::endThumbBatch() {
    if (preparingThumbs_.isEmpty()) return;
    for (const auto& id:preparingThumbs_.keys()) requestThumb(id,false);
    preparingThumbs_.clear();
    preparedItems_.clear();
    emit importThumbsPrepared({});
}

void Backend::prepareImportThumbs(const QStringList& ids) {
    endThumbBatch();
    if (!session_ || ids.isEmpty()) {
        emit importThumbsPrepared({});
        return;
    }
    const QSet<QString> wanted(ids.begin(),ids.end());
    manduo::project::SearchQuery query;
    query.scope="current";
    query.limit=-1;
    try {
        int index=0;
        for (const auto& row:session_->store().binPage(query,nlohmann::json::object())) {
            const auto& rec=row.asset;
            const auto id=QString::fromStdString(rec.assetVersionId);
            const int position=index++;
            if (!wanted.contains(id)) continue;
            QJsonObject names;
            insertAssetNames(row,names);
            preparingThumbs_.insert(id,preparedItems_.size());
            preparedItems_.append(QVariantMap{{"id",id},{"label",names["displayName"].toString()},
                {"kind",rec.kind?QString::fromStdString(rec.kindName()):QStringLiteral("video")},{"isCurrent",true},
                {"binIndex",position},{"thumbUrl",QString{}}});
            requestThumb(id,true);
            // Visible items may have already consumed their original request.
            if (thumbUsers_.value(id)>1 && !thumbQueue_.contains(id)) thumbQueue_.append(id);
        }
    } catch (const std::exception& e) {
        qWarning()<<"import thumbnails"<<e.what();
        if (preparingThumbs_.isEmpty()) emit importThumbsPrepared({});
        else endThumbBatch();
        return;
    }
    if (preparedItems_.isEmpty()) {
        emit importThumbsPrepared({});
        return;
    }
    emit importThumbProgress(0,preparedItems_.size());
    QTimer::singleShot(0,this,&Backend::nextThumb);
}

void Backend::finishImportThumb(const QString& id,const QString& url) {
    if (!preparingThumbs_.contains(id)) return;
    const auto index=preparingThumbs_.take(id);
    requestThumb(id,false);
    auto item=preparedItems_.at(index).toMap();
    item["thumbUrl"]=url;
    preparedItems_[index]=item;
    const int total=preparedItems_.size();
    emit importThumbProgress(total-preparingThumbs_.size(),total);
    if (preparingThumbs_.isEmpty()) emit importThumbsPrepared(std::exchange(preparedItems_,{}));
}
