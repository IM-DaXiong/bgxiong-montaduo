import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MontaDuo

Rectangle {
    id: root
    objectName: "episodeContextPanel"
    color: backend.displaySkin.bgRaised
    border.color: backend.displaySkin.border
    border.width: 1
    focus: true

    signal closeRequested()

    property int activeTab: 0 // 0 = 本镜头, 1 = 本集剧本
    property string currentProjectKey: backend.projectPath || backend.projectId || ""
    property string currentAssetId: backend.activeContextAssetId || ""
    property bool loading: false
    property int requestSeq: 0

    // Asset detail state
    property var detail: null
    property bool includeAnalysis: false
    property bool promptExpanded: false
    property bool negExpanded: false
    property bool channelsExpanded: false

    // Per-(project, assetVersionId) unsaved draft map
    property var unsavedDrafts: ({})
    property string notesText: ""
    property int notesServerRev: 0
    property string notesServerText: ""
    property bool notesDirty: false
    property string saveFeedback: ""
    property bool conflictOpen: false
    property int conflictServerRev: 0
    property string conflictServerText: ""

    // Pending navigation when unsaved draft exists
    property var pendingAction: null

    // Episode context state
    property var contextList: []
    property string selectedContextId: ""
    property var epSummary: null
    property var epScenes: []
    property var epCharacters: []
    property var epSlots: []
    property string scriptText: ""
    property var scriptCursorStack: [""]
    property int scriptPageIdx: 0
    property string scriptNextCursor: ""

    function draftKey(assetId) {
        return currentProjectKey + "::" + (assetId || "")
    }

    function guardDraft(actionFn) {
        if (notesDirty) {
            pendingAction = actionFn
            draftDialog.open()
            return false
        }
        actionFn()
        return true
    }

    function loadAssetDetail(assetId) {
        requestSeq += 1
        const seq = requestSeq
        const proj = currentProjectKey
        loading = true
        saveFeedback = ""
        conflictOpen = false
        if (!assetId) {
            detail = null
            notesText = ""
            notesServerRev = 0
            notesServerText = ""
            notesDirty = false
            loading = false
            return
        }
        Qt.callLater(function() {
            if (seq !== requestSeq || proj !== currentProjectKey) return
            try {
                const parsed = JSON.parse(backend.assetDetailJson(assetId, includeAnalysis))
                if (seq !== requestSeq || proj !== currentProjectKey) return
                detail = parsed && parsed.ok ? parsed : null
                const ed = detail && detail.editor ? detail.editor : null
                notesServerRev = ed && ed.revision ? ed.revision : 0
                notesServerText = ed && ed.editorNotes ? ed.editorNotes : ""
                const k = draftKey(assetId)
                if (unsavedDrafts[k] !== undefined) {
                    notesText = unsavedDrafts[k]
                    notesDirty = (notesText !== notesServerText)
                } else {
                    notesText = notesServerText
                    notesDirty = false
                }
            } catch (e) {
                detail = null
            }
            loading = false
        })
    }

    function loadEpisodeContexts() {
        try {
            const parsed = JSON.parse(backend.episodeContextListJson())
            contextList = (parsed && parsed.ok && parsed.items) ? parsed.items : []
            if (contextList.length === 1) {
                selectEpisodeContext(contextList[0].contextId)
            } else if (selectedContextId && contextList.some(c => c.contextId === selectedContextId)) {
                selectEpisodeContext(selectedContextId)
            } else {
                selectedContextId = ""
                epSummary = null
                epScenes = []
                epCharacters = []
                epSlots = []
                scriptText = ""
                scriptCursorStack = [""]
                scriptPageIdx = 0
                scriptNextCursor = ""
            }
        } catch (e) {
            contextList = []
        }
    }

    function selectEpisodeContext(ctxId) {
        selectedContextId = ctxId
        if (!ctxId) return
        try {
            const sum = JSON.parse(backend.episodeContextSectionJson(ctxId, "summary", "", 0))
            epSummary = (sum && sum.ok) ? sum.summary : null
            const sc = JSON.parse(backend.episodeContextSectionJson(ctxId, "scenes", "", 100))
            epScenes = (sc && sc.ok && sc.items) ? sc.items : []
            const ch = JSON.parse(backend.episodeContextSectionJson(ctxId, "characters", "", 100))
            epCharacters = (ch && ch.ok && ch.items) ? ch.items : []
            const sl = JSON.parse(backend.episodeContextSectionJson(ctxId, "slots", "", 100))
            epSlots = (sl && sl.ok && sl.items) ? sl.items : []
            scriptCursorStack = [""]
            scriptPageIdx = 0
            loadScriptPage("")
        } catch (e) {
            epSummary = null
        }
    }

    function loadScriptPage(cursor) {
        if (!selectedContextId) return
        try {
            const res = JSON.parse(backend.episodeContextSectionJson(selectedContextId, "script", cursor || "", 16384))
            if (res && res.ok) {
                scriptText = res.text || ""
                scriptNextCursor = res.nextCursor || ""
            }
        } catch (e) {}
    }

    function saveNotes(expectedRev) {
        if (!currentAssetId) return
        saveFeedback = "保存中…"
        Qt.callLater(function() {
            try {
                const res = JSON.parse(backend.saveAssetEditorNotes(currentAssetId, expectedRev, notesText))
                if (res && res.ok) {
                    notesServerRev = res.revision
                    notesServerText = res.editorNotes || ""
                    notesText = notesServerText
                    notesDirty = false
                    conflictOpen = false
                    delete unsavedDrafts[draftKey(currentAssetId)]
                    saveFeedback = res.changed ? ("已保存 (修订 r" + res.revision + ")") : "内容未变化"
                    loadAssetDetail(currentAssetId)
                } else if (res && res.conflict) {
                    conflictOpen = true
                    conflictServerRev = res.revision
                    conflictServerText = res.editorNotes || ""
                    saveFeedback = "检测到并发修订冲突 (当前 r" + res.revision + ")，请核对后再次提交"
                } else {
                    saveFeedback = "保存失败：" + ((res && res.message) ? res.message : "未知错误") + "（文本已保留，可重试）"
                }
            } catch (e) {
                saveFeedback = "保存异常（文本已保留，可重试）"
            }
        })
    }

    function copyTextSafe(text, label) {
        if (!text || text === "未记录" || text === "未提供") {
            saveFeedback = label + "为空，未复制"
            return
        }
        saveFeedback = backend.copyPlainText(text) ? ("已复制" + label) : ("复制" + label + "失败")
    }

    Keys.onEscapePressed: guardDraft(function() { root.closeRequested() })

    Connections {
        target: backend
        function onSelectionChanged() {
            const nextId = backend.activeContextAssetId || ""
            if (nextId !== root.currentAssetId) {
                root.guardDraft(function() {
                    root.currentAssetId = nextId
                    root.loadAssetDetail(nextId)
                })
            }
        }
        function onProjectChanged() {
            root.currentProjectKey = backend.projectPath || backend.projectId || ""
            root.currentAssetId = backend.activeContextAssetId || ""
            root.loadEpisodeContexts()
            root.loadAssetDetail(root.currentAssetId)
        }
    }

    Component.onCompleted: {
        loadEpisodeContexts()
        loadAssetDetail(currentAssetId)
    }

    MdDialog {
        id: draftDialog
        parent: Overlay.overlay
        anchors.centerIn: parent
        heading: "编辑备注尚未保存"
        contentItem: ColumnLayout {
            spacing: 10
            Text {
                text: "当前镜头有未保存的编辑备注，离开前如何处理？"
                color: backend.displaySkin.text
                wrapMode: Text.WordWrap
                Layout.maximumWidth: 320
            }
            RowLayout {
                spacing: 8
                MdButton {
                    text: "保存并继续"
                    onClicked: {
                        draftDialog.close()
                        root.saveNotes(root.notesServerRev)
                        if (root.pendingAction && !root.conflictOpen) {
                            const fn = root.pendingAction; root.pendingAction = null; fn()
                        }
                    }
                }
                MdButton {
                    text: "放弃草稿"
                    flat: true
                    onClicked: {
                        draftDialog.close()
                        root.notesDirty = false
                        delete root.unsavedDrafts[root.draftKey(root.currentAssetId)]
                        root.notesText = root.notesServerText
                        if (root.pendingAction) {
                            const fn = root.pendingAction; root.pendingAction = null; fn()
                        }
                    }
                }
                MdButton {
                    text: "取消离开"
                    flat: true
                    onClicked: {
                        draftDialog.close()
                        root.pendingAction = null
                    }
                }
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 8
        spacing: 8

        // Header bar
        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            Text {
                text: "剧本与提示词"
                color: backend.displaySkin.text
                font.bold: true
                font.pixelSize: 13
                Layout.fillWidth: true
                elide: Text.ElideRight
            }
            MdButton {
                text: "本镜头"
                checkable: true
                checked: root.activeTab === 0
                flat: !checked
                onClicked: root.activeTab = 0
            }
            MdButton {
                text: "本集剧本"
                checkable: true
                checked: root.activeTab === 1
                flat: !checked
                onClicked: { root.activeTab = 1; root.loadEpisodeContexts() }
            }
            MdButton {
                text: "收起"
                flat: true
                onClicked: root.guardDraft(function() { root.closeRequested() })
            }
        }

        // Feedback banner
        Text {
            visible: root.saveFeedback.length > 0
            text: root.saveFeedback
            color: backend.displaySkin.accentFill
            font.pixelSize: 11
            wrapMode: Text.WordWrap
            Layout.fillWidth: true
        }

        // TAB 0: 本镜头
        ScrollView {
            visible: root.activeTab === 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentWidth: availableWidth

            ColumnLayout {
                width: parent.width
                spacing: 10

                Text {
                    visible: root.loading
                    text: "正在加载镜头资料…"
                    color: backend.displaySkin.textMuted
                    font.pixelSize: 12
                }

                Text {
                    visible: !root.loading && !root.detail
                    text: root.currentAssetId ? "未找到该版本的分层元数据（外部素材或纯本地文件）。" : "未选中素材或时间线片段。可切至「本集剧本」查看剧本与缺片位置。"
                    color: backend.displaySkin.textMuted
                    wrapMode: Text.WordWrap
                    Layout.fillWidth: true
                }

                // Header summary
                Rectangle {
                    visible: !!root.detail
                    Layout.fillWidth: true
                    implicitHeight: shotHeaderCol.implicitHeight + 12
                    radius: 4
                    color: backend.displaySkin.bgSunken
                    border.color: backend.displaySkin.border
                    ColumnLayout {
                        id: shotHeaderCol
                        anchors.fill: parent
                        anchors.margins: 6
                        spacing: 3
                        Text {
                            text: root.detail ? (root.detail.alias || root.detail.assetVersionId) : ""
                            color: backend.displaySkin.text
                            font.bold: true
                            wrapMode: Text.WordWrap
                            Layout.fillWidth: true
                        }
                        Text {
                            text: root.detail ? ("版本：" + root.detail.assetVersionId + (root.detail.isCurrent ? " · 当前版本" : " · 历史版本")) : ""
                            color: backend.displaySkin.textMuted
                            font.pixelSize: 11
                            elide: Text.ElideRight
                            Layout.fillWidth: true
                        }
                    }
                }

                // 1. 导入意图
                GroupBox {
                    visible: !!root.detail
                    title: "导入意图"
                    Layout.fillWidth: true
                    ColumnLayout {
                        width: parent.width
                        spacing: 4
                        Text {
                            text: (root.detail && root.detail.intentContext)
                                ? JSON.stringify(root.detail.intentContext, null, 2)
                                : "未记录"
                            color: backend.displaySkin.text
                            font.pixelSize: 11
                            wrapMode: Text.WordWrap
                            Layout.fillWidth: true
                        }
                    }
                }

                // 2. 生成记录
                GroupBox {
                    visible: !!root.detail
                    title: "生成记录"
                    Layout.fillWidth: true
                    ColumnLayout {
                        width: parent.width
                        spacing: 4
                        RowLayout {
                            Layout.fillWidth: true
                            Text {
                                text: (root.detail && root.detail.generationRecord && root.detail.generationRecord.evidenceSource)
                                    ? ("出处：" + root.detail.generationRecord.evidenceSource)
                                    : "出处：未记录"
                                color: backend.displaySkin.textMuted
                                font.pixelSize: 11
                                Layout.fillWidth: true
                            }
                            MdButton {
                                text: root.promptExpanded ? "折叠" : "展开"
                                flat: true
                                visible: !!(root.detail && root.detail.generationRecord && root.detail.generationRecord.prompt)
                                onClicked: root.promptExpanded = !root.promptExpanded
                            }
                            MdButton {
                                text: "复制提示词"
                                flat: true
                                visible: !!(root.detail && root.detail.generationRecord && root.detail.generationRecord.prompt)
                                onClicked: root.copyTextSafe(root.detail.generationRecord.prompt, "生成提示词")
                            }
                        }
                        Text {
                            text: (root.detail && root.detail.generationRecord && root.detail.generationRecord.prompt)
                                ? root.detail.generationRecord.prompt
                                : "未记录"
                            color: backend.displaySkin.text
                            font.pixelSize: 11
                            wrapMode: Text.WordWrap
                            maximumLineCount: root.promptExpanded ? 1000 : 4
                            elide: Text.ElideRight
                            Layout.fillWidth: true
                        }
                        Text {
                            visible: !!(root.detail && root.detail.generationRecord && root.detail.generationRecord.negativePrompt)
                            text: "负向：" + (root.detail && root.detail.generationRecord && root.detail.generationRecord.negativePrompt ? root.detail.generationRecord.negativePrompt : "")
                            color: backend.displaySkin.textMuted
                            font.pixelSize: 11
                            wrapMode: Text.WordWrap
                            Layout.fillWidth: true
                        }
                    }
                }

                // 3. 当前草稿（仅当前版本）
                GroupBox {
                    visible: !!(root.detail && root.detail.draft)
                    title: "当前草稿（未冻结）"
                    Layout.fillWidth: true
                    ColumnLayout {
                        width: parent.width
                        spacing: 4
                        Text {
                            text: (root.detail && root.detail.draft && root.detail.draft.prompt) ? root.detail.draft.prompt : ""
                            color: backend.displaySkin.text
                            font.pixelSize: 11
                            wrapMode: Text.WordWrap
                            Layout.fillWidth: true
                        }
                        MdButton {
                            text: "复制草稿"
                            flat: true
                            onClicked: root.copyTextSafe(root.detail.draft.prompt, "当前草稿")
                        }
                    }
                }

                // 4. 观察/转写（按需加载）
                GroupBox {
                    visible: !!root.detail
                    title: "观察与转写证据"
                    Layout.fillWidth: true
                    ColumnLayout {
                        width: parent.width
                        spacing: 4
                        MdButton {
                            text: root.includeAnalysis ? "隐藏观察证据" : "按需加载观察证据"
                            flat: true
                            onClicked: {
                                root.includeAnalysis = !root.includeAnalysis
                                root.loadAssetDetail(root.currentAssetId)
                            }
                        }
                        Text {
                            visible: root.includeAnalysis
                            text: (root.detail && root.detail.analysis && root.detail.analysis.length)
                                ? JSON.stringify(root.detail.analysis, null, 2)
                                : "暂无观察/转写记录"
                            color: backend.displaySkin.textMuted
                            font.pixelSize: 11
                            wrapMode: Text.WordWrap
                            Layout.fillWidth: true
                        }
                    }
                }

                // 5. 编辑备注（仅写 editor 层，冲突并排核对）
                GroupBox {
                    visible: !!root.detail
                    title: "编辑备注（修订 r" + root.notesServerRev + (root.notesDirty ? " · 未保存" : "") + "）"
                    Layout.fillWidth: true
                    ColumnLayout {
                        width: parent.width
                        spacing: 6
                        TextArea {
                            id: notesArea
                            Layout.fillWidth: true
                            implicitHeight: 84
                            wrapMode: TextArea.Wrap
                            text: root.notesText
                            color: backend.displaySkin.text
                            placeholderText: "记录剪辑师备注（重同步不会被上游覆盖）"
                            background: Rectangle {
                                radius: 4
                                color: backend.displaySkin.bgSunken
                                border.color: root.notesDirty ? backend.displaySkin.accentFill : backend.displaySkin.border
                            }
                            onTextChanged: {
                                if (text !== root.notesText) {
                                    root.notesText = text
                                    root.notesDirty = (text !== root.notesServerText)
                                    root.unsavedDrafts[root.draftKey(root.currentAssetId)] = text
                                }
                            }
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 6
                            MdButton {
                                text: "保存备注"
                                enabled: root.notesDirty
                                onClicked: root.saveNotes(root.notesServerRev)
                            }
                            MdButton {
                                text: "清空"
                                flat: true
                                enabled: root.notesText.length > 0
                                onClicked: {
                                    root.notesText = ""
                                    root.notesDirty = (root.notesServerText.length > 0)
                                }
                            }
                        }
                        // Conflict side-by-side resolution
                        Rectangle {
                            visible: root.conflictOpen
                            Layout.fillWidth: true
                            implicitHeight: conflictCol.implicitHeight + 12
                            radius: 4
                            color: backend.displaySkin.bgSunken
                            border.color: backend.displaySkin.accentFill
                            ColumnLayout {
                                id: conflictCol
                                anchors.fill: parent
                                anchors.margins: 6
                                spacing: 4
                                Text {
                                    text: "发现服务端新修订 r" + root.conflictServerRev + "："
                                    color: backend.displaySkin.accentFill
                                    font.bold: true
                                    font.pixelSize: 11
                                }
                                Text {
                                    text: "服务端版本：" + (root.conflictServerText || "（空）")
                                    color: backend.displaySkin.text
                                    font.pixelSize: 11
                                    wrapMode: Text.WordWrap
                                    Layout.fillWidth: true
                                }
                                Text {
                                    text: "本地草稿：" + (root.notesText || "（空）")
                                    color: backend.displaySkin.text
                                    font.pixelSize: 11
                                    wrapMode: Text.WordWrap
                                    Layout.fillWidth: true
                                }
                                RowLayout {
                                    spacing: 6
                                    MdButton {
                                        text: "以本地草稿提交 (基于 r" + root.conflictServerRev + ")"
                                        onClicked: root.saveNotes(root.conflictServerRev)
                                    }
                                    MdButton {
                                        text: "采用服务端"
                                        flat: true
                                        onClicked: {
                                            root.notesServerRev = root.conflictServerRev
                                            root.notesServerText = root.conflictServerText
                                            root.notesText = root.conflictServerText
                                            root.notesDirty = false
                                            root.conflictOpen = false
                                            delete root.unsavedDrafts[root.draftKey(root.currentAssetId)]
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        // TAB 1: 本集剧本
        ScrollView {
            visible: root.activeTab === 1
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentWidth: availableWidth

            ColumnLayout {
                width: parent.width
                spacing: 8

                Text {
                    visible: root.contextList.length === 0
                    text: "当前工程暂无剧集上下文。"
                    color: backend.displaySkin.textMuted
                    wrapMode: Text.WordWrap
                    Layout.fillWidth: true
                }

                // Multi-episode selector (never silently defaults when >1)
                ColumnLayout {
                    visible: root.contextList.length > 1
                    Layout.fillWidth: true
                    spacing: 4
                    Text {
                        text: "工程包含多个剧集，请选择："
                        color: backend.displaySkin.textMuted
                        font.pixelSize: 11
                    }
                    Repeater {
                        model: root.contextList
                        MdButton {
                            Layout.fillWidth: true
                            text: (modelData.episodeTitle || modelData.episodeId || modelData.contextId)
                            checked: root.selectedContextId === modelData.contextId
                            flat: !checked
                            onClicked: root.selectEpisodeContext(modelData.contextId)
                        }
                    }
                }

                // Episode summary
                Rectangle {
                    visible: !!root.epSummary
                    Layout.fillWidth: true
                    implicitHeight: epSumCol.implicitHeight + 12
                    radius: 4
                    color: backend.displaySkin.bgSunken
                    border.color: backend.displaySkin.border
                    ColumnLayout {
                        id: epSumCol
                        anchors.fill: parent
                        anchors.margins: 6
                        spacing: 3
                        Text {
                            text: root.epSummary ? ((root.epSummary.storyName || "") + " · " + (root.epSummary.episodeTitle || root.epSummary.episodeId || "")) : ""
                            color: backend.displaySkin.text
                            font.bold: true
                            wrapMode: Text.WordWrap
                            Layout.fillWidth: true
                        }
                        Text {
                            text: "大纲：" + ((root.epSummary && root.epSummary.episodeSummary) ? root.epSummary.episodeSummary : "未提供")
                            color: backend.displaySkin.textMuted
                            font.pixelSize: 11
                            wrapMode: Text.WordWrap
                            Layout.fillWidth: true
                        }
                        Text {
                            text: root.epSummary ? ("场次 " + root.epSummary.sceneCount + " · 人物 " + root.epSummary.characterCount + " · 槽位 " + root.epSummary.slotCount) : ""
                            color: backend.displaySkin.textMuted
                            font.pixelSize: 11
                        }
                    }
                }

                // Missing / all episode slots
                GroupBox {
                    visible: root.epSlots.length > 0
                    title: "镜头槽位与缺片位置 (" + root.epSlots.length + ")"
                    Layout.fillWidth: true
                    ColumnLayout {
                        width: parent.width
                        spacing: 4
                        Repeater {
                            model: root.epSlots
                            Rectangle {
                                Layout.fillWidth: true
                                implicitHeight: slotTxt.implicitHeight + 8
                                radius: 3
                                color: modelData.assetVersionId ? backend.displaySkin.bgSunken : backend.displaySkin.bgLocked
                                Text {
                                    id: slotTxt
                                    anchors.fill: parent
                                    anchors.margins: 4
                                    text: "#" + modelData.playOrder + " " + (modelData.title || modelData.sourceNodeId) +
                                          (modelData.assetVersionId ? " [已出片]" : (" [缺片: " + (modelData.missingReason || "missing") + "]")) +
                                          (modelData.dialogueText ? ("\n台词：" + modelData.dialogueText) : "")
                                    color: backend.displaySkin.text
                                    font.pixelSize: 11
                                    wrapMode: Text.WordWrap
                                }
                            }
                        }
                    }
                }

                // Paginated script
                GroupBox {
                    visible: !!root.epSummary
                    title: "本集剧本正文（第 " + (root.scriptPageIdx + 1) + " 页）"
                    Layout.fillWidth: true
                    ColumnLayout {
                        width: parent.width
                        spacing: 6
                        RowLayout {
                            Layout.fillWidth: true
                            MdButton {
                                text: "上一页"
                                flat: true
                                enabled: root.scriptPageIdx > 0
                                onClicked: {
                                    root.scriptPageIdx -= 1
                                    root.loadScriptPage(root.scriptCursorStack[root.scriptPageIdx])
                                }
                            }
                            MdButton {
                                text: "下一页"
                                flat: true
                                enabled: root.scriptNextCursor.length > 0
                                onClicked: {
                                    root.scriptPageIdx += 1
                                    if (root.scriptCursorStack.length <= root.scriptPageIdx)
                                        root.scriptCursorStack.push(root.scriptNextCursor)
                                    root.loadScriptPage(root.scriptNextCursor)
                                }
                            }
                            Item { Layout.fillWidth: true }
                            MdButton {
                                text: "复制本页"
                                flat: true
                                enabled: root.scriptText.length > 0
                                onClicked: root.copyTextSafe(root.scriptText, "剧本本页")
                            }
                        }
                        Text {
                            text: root.scriptText || "（正文为空）"
                            color: backend.displaySkin.text
                            font.pixelSize: 11
                            wrapMode: Text.WordWrap
                            Layout.fillWidth: true
                        }
                    }
                }
            }
        }
    }
}
