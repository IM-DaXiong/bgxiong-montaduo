import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

MdDialog {
    id: panel
    objectName: "motionProjectDialog"
    property bool english: false
    function label(zh, en) { return english ? en : zh }
    heading: label("动态模板", "Motion templates")
    closeLabel: label("关闭", "Close ") + heading
    property int token: 0
    property string busy: ""
    // Keep both messages for the same response. Switching language never
    // submits another project action or reopens the current draft.
    property var notice: ["", ""]
    readonly property string status: notice[english ? 1 : 0]
    property var caps: ({})
    property var draft: null
    property var rows: []
    property string selected: ""
    property int draftRevision: 0
    property int planRevision: 0
    property string activePlan: ""
    property string targetBinding: ""
    property bool sharedDraft: false
    property var previewParams: null
    property var ready: null
    property var media: []
    property int attempts: 0
    property bool edited: false
    function resetPreview() {
        poll.stop()
        ready = null
        previewParams = null
        attempts = 0
    }
    function saveTitle() {
        resetPreview()
        let args = {motionProjectId:projectInput.text,sourceId:sourceInput.text,
            expectedRevision:draftRevision,requestId:"manduo-"+Date.now()+"-"+token,
            changes:[{cardId:selected,op:"setProp",path:"/title",value:titleInput.text}]}
        if (activePlan) {
            args.packagingPlanId = activePlan
            args.expectedPlanRevision = planRevision
            run("motion.packaging.plan.update",args)
        } else run("motion.project.save",args)
    }
    function loadPlan() {
        resetPreview()
        run("motion.packaging.plan.get",{motionProjectId:projectInput.text,sourceId:sourceInput.text,
            packagingPlanId:plan.text.trim()})
    }
    Timer {
        id:poll
        interval:1800
        onTriggered:if (panel.visible && panel.previewParams && !panel.busy)
            panel.run("motion.packaging.preview",panel.previewParams)
    }

    function can(name) { return !busy && !!caps.actions?.includes(name) }
    function run(action, params) {
        if (busy) return
        busy = action
        notice = action === "local.place" ? ["正在添加…", "Adding to timeline…"] :
            action === "motion.packaging.preview" ? ["正在制作预览…", "Preparing preview…"] :
            action.endsWith(".save") || action.endsWith(".update") ? ["正在保存…", "Saving…"] : ["正在读取…", "Loading…"]
        let input = {action:action,params:params || {}}
        if (action !== "capabilities") {
            input.projectId = caps.projectId
            input.sequenceId = caps.sequenceId
            input.expectedRevision = caps.expectedRevision
        }
        backend.requestMotion(++token,JSON.stringify(input))
    }
    function reload() {
        caps = ({})
        draft = null
        rows = []
        resetPreview()
        media = []
        activePlan = ""
        targetBinding = ""
        planRevision = 0
        plan.clear()
        selected = ""
        run("capabilities")
    }
    function readDraft(data) {
        if (!data.project?.motionProjectId || !data.source?.sourceId || !data.draft) {
            notice = ["没有可用草稿，请核对项目和来源", "No draft available. Check the project and source."]
            return
        }
        resetPreview()
        activePlan = data.source.activePlanId || ""
        plan.text = activePlan
        targetBinding = ""
        planRevision = 0
        sharedDraft = data.project.hostKind !== "manduo"
            || data.project.externalProjectUid !== caps.externalProjectUid || data.project.timelineUid !== caps.sequenceId
        draft = data.draft
        edited = false
        projectInput.text = data.project.motionProjectId
        sourceInput.text = data.source.sourceId
        draftRevision = draft.latestValidRevision
        rows = Object.keys(draft.state?.cards || {})
        selected = rows.includes(selected) ? selected : (rows[0] || "")
        titleInput.text = draft.state?.cards?.[selected]?.props?.title || ""
        notice = ["草稿版本 " + draftRevision + " · " + rows.length + " 张图卡",
                  "Draft " + draftRevision + " · Cards: " + rows.length]
        if (activePlan && can("motion.packaging.plan.get")) loadPlan()
    }
    function getDraft() {
        resetPreview()
        draft = null
        run("motion.project.get",{motionProjectId:projectInput.text.trim(),sourceId:sourceInput.text.trim()})
    }
    onOpened: {
        projectInput.clear()
        sourceInput.clear()
        reload()
    }
    onClosed: { ++token; busy = ""; draft = null; resetPreview() }
    Connections {
        target: backend
        function onMotionFinished(ticket, response) {
            if (ticket !== panel.token || !panel.visible) return
            const action = panel.busy
            panel.busy = ""
            const r = JSON.parse(response)
            if (!r.ok) {
                panel.notice = r.code === "motion_revision_changed" ? ["工程已变化，请刷新", "Project changed. Refresh to continue."] :
                               r.code === "motion_read_only" ? ["当前为只读", "Read-only access"] :
                               r.code === "motion_outcome_unknown" ? ["结果待确认，请重新读取", "Result unconfirmed. Load again to check."] :
                               r.pending ? ["素材待核对，请连接比格熊后重试", "Connect to BGXiong and retry the media check."] : ["未完成，请核对连接和项目版本", "Check your connection and project version."]
                return
            }
            if (action === "capabilities") {
                panel.caps = r
                panel.run("local.references")
            } else if (action === "local.references") {
                const state = !panel.caps.hostConnected ? ["离线", "Offline"]
                            : panel.caps.readOnly ? ["只读", "Read-only"] : ["已连接", "Connected"]
                const count = r.data.references.length
                panel.notice = [state[0] + " · " + count + " 项素材关联" + (r.pending ? "待核对" : ""),
                                state[1] + " · Media links: " + count + (r.pending ? " (pending)" : "")]
                refresh.forceActiveFocus()
                if (panel.can("motion.project.open") && !projectInput.text)
                    panel.run("motion.project.open",{createIfMissing:false})
            } else if (action === "motion.storage.reconcile") {
                panel.notice = ["已核对 " + r.data.references.length + " 项素材关联",
                                "Media links checked: " + r.data.references.length]
            } else if (action === "motion.project.save" || action === "motion.packaging.plan.update") {
                panel.getDraft()
            } else if (action === "motion.project.open" || action === "motion.project.get") {
                if (r.data.status === "bound" && r.data.targetBindingId &&
                    r.data.draftRevision === panel.draftRevision && r.data.planRevision === panel.planRevision) {
                    panel.targetBinding = r.data.targetBindingId
                    panel.notice = ["已绑定当前时间线", "Current timeline linked"]
                } else if (r.data.status === "notFound") panel.notice = ["当前工程暂无草稿", "No draft for this project yet."]
                else panel.readDraft(r.data)
            } else if (action === "local.media") {
                panel.media = r.data.items.filter(x => x.readability === "ready" && !x.assetId.startsWith("motion-"))
                panel.notice = ["本地可用素材 " + panel.media.length,
                                "Local media available: " + panel.media.length]
                if (panel.media.length) mediaMenu.popup()
            } else if (action === "motion.packaging.media.index") {
                const count = r.data.items.filter(x => x.readability === "ready").length
                panel.notice = ["可用素材 " + count, "Media available: " + count]
            } else if (action === "motion.packaging.plan.get") {
                if (r.data.draftRevision !== panel.draftRevision) {
                    panel.notice = ["方案版本已变化，请重新读取", "Plan changed. Load it again."]
                    return
                }
                panel.planRevision = r.data.planRevision
                panel.activePlan = r.data.packagingPlanId
                panel.rows = Object.keys(r.data.plan?.cards || {}).filter(k =>
                    r.data.plan.cards[k].packagingPlanId === panel.activePlan)
                if (panel.rows.length && !panel.rows.includes(panel.selected)) {
                    panel.selected = panel.rows[0]
                    titleInput.text = r.data.plan.cards[panel.selected]?.props?.title || ""
                }
                panel.notice = ["草稿版本 " + panel.draftRevision + " · 方案版本 " + panel.planRevision,
                                "Draft " + panel.draftRevision + " · Plan " + panel.planRevision]
            } else if (action === "motion.packaging.preview") {
                if (r.data.status === "ready") {
                    panel.ready = r.data
                    panel.notice = [r.data.scenes.length + " 张图卡可添加",
                                "Cards ready to add: " + r.data.scenes.length]
                } else if (r.data.status === "rendering" && ++panel.attempts < 90) {
                    panel.notice = ["正在制作预览…", "Preparing preview…"]
                    poll.restart()
                } else panel.notice = ["预览尚未完成，请稍后再查", "Preview not ready. Check again later."]
            } else if (action === "local.place") {
                panel.resetPreview()
                panel.caps.expectedRevision = r.revision
                panel.notice = ["已添加到时间线", "Added to timeline"]
                if (panel.can("motion.storage.reconcile")) panel.run("motion.storage.reconcile")
            }
        }
    }
    component Field: TextField {
        Layout.fillWidth: true
        selectByMouse: true
        enabled: !panel.busy
        color: backend.displaySkin.text
        placeholderTextColor: backend.displaySkin.textMuted
        background: Rectangle { color: backend.displaySkin.bgSunken; radius: 4; border.color: backend.displaySkin.border }
    }
    ColumnLayout {
        width: panel.availableWidth
        spacing: 12
        Flow {
            Layout.fillWidth: true
            Layout.preferredHeight: implicitHeight
            spacing: 6
            MdButton { id:refresh; text:panel.label("刷新", "Refresh"); enabled:!panel.busy; onClicked:panel.reload() }
            MdButton {
                text:panel.draft && panel.can("motion.packaging.media.index") ? panel.label("添加本地素材", "Add local media") : panel.label("本地素材", "Local media")
                enabled:!panel.busy
                onClicked:panel.run("local.media")
                MdMenu {
                    id:mediaMenu
                    MenuItem {
                        text:panel.label("添加全部可用素材", "Add all available media")
                        enabled:!!panel.draft && panel.can("motion.packaging.media.index")
                        visible:panel.media.length > 1
                        height:visible ? implicitHeight : 0
                        onTriggered:panel.run("motion.packaging.media.index",{motionProjectId:projectInput.text,
                            assetIds:panel.media.map(item=>item.assetId)})
                    }
                    Instantiator {
                        model:panel.media
                        delegate:MenuItem {
                            required property var modelData
                            text:modelData.displayName
                            enabled:!!panel.draft && panel.can("motion.packaging.media.index")
                            onTriggered:panel.run("motion.packaging.media.index",{motionProjectId:projectInput.text,assetIds:[modelData.assetId]})
                        }
                        onObjectAdded:function(i,o){mediaMenu.insertItem(i+1,o)}
                        onObjectRemoved:function(i,o){mediaMenu.removeItem(o)}
                    }
                }
            }
            MdButton { text:panel.label("核对素材", "Check media"); enabled:panel.can("motion.storage.reconcile"); onClicked:panel.run("motion.storage.reconcile") }
            MdButton { text:panel.label("打开当前工程草稿", "Open project draft"); enabled:panel.can("motion.project.open")
                onClicked:panel.run("motion.project.open",{createIfMissing:true,displayName:panel.caps.projectId}) }
            MdButton {
                objectName: "motionLanguage"
                text: panel.label("English", "中文")
                onClicked: panel.english = !panel.english
            }
        }
        RowLayout {
            Field { id:projectInput; objectName:"motionProjectId"; placeholderText:panel.label("动态模板项目 ID", "Motion project ID"); onTextEdited:{panel.draft=null;panel.resetPreview()} }
            Field { id:sourceInput; objectName:"motionSourceId"; placeholderText:panel.label("来源 ID", "Source ID"); onTextEdited:{panel.draft=null;panel.resetPreview()} }
            MdButton { objectName:"readMotionDraft"; text:panel.label("读取", "Load"); enabled:panel.can("motion.project.get") && projectInput.text.trim().length>0 && sourceInput.text.trim().length>0
                onClicked:panel.getDraft() }
        }
        RowLayout {
            visible:!!panel.draft
            Field { id:card; text:panel.selected; placeholderText:panel.label("图卡 ID", "Card ID")
                onTextEdited: { panel.edited=false; panel.resetPreview(); panel.selected=text; titleInput.text=panel.draft?.state?.cards?.[text]?.props?.title || "" } }
            Field { id:titleInput; objectName:"motionTitle"; placeholderText:panel.label("图卡标题", "Card title")
                onTextEdited:{panel.edited=true; panel.resetPreview()}
            }
            MdButton { objectName:"saveMotionDraft"; text:panel.label("保存", "Save"); primary:true
                enabled:(panel.activePlan ? (panel.planRevision>0 && panel.can("motion.packaging.plan.update"))
                                         : panel.can("motion.project.save")) && panel.selected.trim().length>0 && !!panel.draft
                onClicked:panel.saveTitle()
            }
        }
        RowLayout {
            visible:!!panel.draft && !!panel.caps.actions?.includes("motion.packaging.plan.get")
            Field { id:plan; placeholderText:panel.label("包装方案 ID", "Plan ID"); onTextEdited:{panel.targetBinding=""; panel.planRevision=0; panel.resetPreview()} }
            MdButton { text:panel.label("读取方案", "Load plan"); enabled:!panel.busy && plan.text.trim().length>0; onClicked:panel.loadPlan() }
        }
        RowLayout {
            visible:!!panel.draft && panel.planRevision>0
            MdButton {
                objectName:"bindMotionTarget"
                visible:panel.sharedDraft
                text:panel.targetBinding ? panel.label("已绑定", "Linked") : panel.label("绑定当前时间线", "Link timeline")
                enabled:!panel.edited && !panel.targetBinding && panel.can("motion.project.open")
                onClicked:{
                    panel.resetPreview()
                    panel.run("motion.project.open",{bindFrom:{motionProjectId:projectInput.text,sourceId:sourceInput.text,
                        packagingPlanId:plan.text.trim(),draftRevision:panel.draftRevision,
                        planRevision:panel.planRevision,confirmed:true}})
                }
            }
            MdButton { objectName:"previewMotionPlan"; text:panel.label("预演", "Preview"); enabled:(!panel.sharedDraft || !!panel.targetBinding) && !panel.edited && panel.can("motion.packaging.preview") && panel.planRevision>0 && !poll.running
                onClicked:{
                    panel.resetPreview()
                    panel.previewParams={motionProjectId:projectInput.text,sourceId:sourceInput.text,packagingPlanId:plan.text.trim(),
                        draftRevision:panel.draftRevision,planRevision:panel.planRevision}
                    if (panel.targetBinding) panel.previewParams.targetBindingId=panel.targetBinding
                    panel.run("motion.packaging.preview",panel.previewParams)
                }
            }
            MdButton {
                primary:true; text:panel.label("添加到时间线", "Add to timeline")
                enabled:!!panel.ready && !panel.edited && !!panel.draft
                        && panel.can("motion.packaging.preview") && panel.can("motion.packaging.preflight")
                onClicked:panel.run("local.place",Object.assign({},panel.previewParams,{confirmedBundleId:panel.ready.bundleId}))
            }
        }
        Image {
            objectName:"motionThumbnail"
            visible:!!panel.ready && !!panel.draft
            Layout.fillWidth:true
            Layout.preferredHeight:140
            fillMode:Image.PreserveAspectFit
            asynchronous:true
            source:panel.ready?.thumbnail || ""
        }
        Text { text:panel.status; color:backend.displaySkin.text; textFormat:Text.PlainText; Layout.fillWidth:true; wrapMode:Text.Wrap }
    }
}
