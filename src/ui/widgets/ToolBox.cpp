#include "ToolBox.h"

#include "../ThemeManager.h"
#include "PluginDragPayload.h"
#include "core/common/ModuleIconProvider.h"
#include "core/manager/PluginManager.h"

#include <QHeaderView>
#include <QMimeData>
#include <QRegularExpression>
#include <QTreeWidgetItemIterator>

namespace DeepLux {
namespace {

class PluginToolBoxTree final : public QTreeWidget {
public:
    using QTreeWidget::QTreeWidget;

protected:
    QStringList mimeTypes() const override {
        QStringList types = QTreeWidget::mimeTypes();
        types.append(QString::fromLatin1(PluginDragPayload::kPluginIdMimeType));
        return types;
    }

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    QMimeData* mimeData(const QList<QTreeWidgetItem*>& items) const override{
#else
    QMimeData* mimeData(const QList<QTreeWidgetItem*> items) const override {
#endif
        QMimeData* data = QTreeWidget::mimeData(items);
    if (items.size() == 1)
        PluginDragPayload::setPluginId(data, items.first()->data(0, Qt::UserRole + 2).toString());
    return data;
}
}; // namespace

QString cleanDisplayName(const QString& name) {
    QString result = name.trimmed();
    const int separator = result.indexOf(QStringLiteral(" - "));
    if (separator >= 0 && separator <= 2 &&
        result.left(separator).contains(QRegularExpression(QStringLiteral("^\\d+$")))) {
        result = result.mid(separator + 3).trimmed();
    }
    return result;
}

} // namespace DeepLux

ToolBox::ToolBox(QWidget* parent) : QWidget(parent) {
    setupUi();
    populateBuiltInTools();
    connect(&PluginManager::instance(), &PluginManager::pluginLoaded, this, &ToolBox::updatePluginItem);
    // 插件元数据扫描完成/异步加载全部结束时统一刷新：pluginLoaded 只覆盖真正加载的插件，
    // 扫描后已可解析但未加载的插件也需要恢复拖拽标志与 tooltip。
    auto refreshAll = [this]() {
        for (QTreeWidgetItemIterator it(m_tree); *it; ++it) {
            if ((*it)->data(0, Qt::UserRole).toString() == QLatin1String("plugin"))
                updatePluginItem((*it)->data(0, Qt::UserRole + 1).toString());
        }
    };
    connect(&PluginManager::instance(), &PluginManager::scanCompleted, this, refreshAll);
    connect(&PluginManager::instance(), &PluginManager::allPluginsLoaded, this, refreshAll);
}

ToolBox::~ToolBox() = default;

void ToolBox::setupUi() {
    m_layout = new QVBoxLayout(this);
    m_layout->setContentsMargins(0, 0, 0, 0);
    m_layout->setSpacing(4);

    m_searchEdit = new QLineEdit(this);
    m_searchEdit->setObjectName("ToolSearchEdit");
    m_searchEdit->setPlaceholderText(tr("搜索工具..."));
    m_searchEdit->setClearButtonEnabled(true);
    m_searchEdit->setMaximumHeight(28);
    m_layout->addWidget(m_searchEdit);
    connect(m_searchEdit, &QLineEdit::textChanged, this, &ToolBox::setSearchFilter);

    m_tree = new PluginToolBoxTree(this);
    m_tree->setObjectName("ToolBoxTree");
    m_tree->setHeaderHidden(true);
    m_tree->setDragEnabled(true);
    m_tree->setDragDropMode(QAbstractItemView::DragOnly);
    m_tree->setAnimated(true);
    m_tree->setSelectionMode(QAbstractItemView::SingleSelection);
    m_tree->setMouseTracking(true);
    m_tree->setAcceptDrops(false);
    m_tree->setColumnCount(2);
    m_tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_tree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_tree->header()->setStretchLastSection(false);
    m_tree->setFrameShape(QFrame::NoFrame);
    m_layout->addWidget(m_tree, 1);

    connect(m_tree, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* item) {
        if (item && item->data(0, Qt::UserRole).toString() == QLatin1String("plugin"))
            emit moduleDoubleClicked(item->data(0, Qt::UserRole + 1).toString());
    });
}

QTreeWidgetItem* ToolBox::addCategory(const QString& label, const QString& categoryKey, bool expanded) {
    auto* item = new QTreeWidgetItem(m_tree, QStringList(cleanDisplayName(label)));
    item->setData(0, Qt::UserRole, QStringLiteral("category"));
    item->setData(0, Qt::UserRole + 3, label);
    item->setData(0, Qt::UserRole + 4, categoryKey);
    item->setFlags(item->flags() & ~Qt::ItemIsDragEnabled);
    item->setIcon(0, ModuleIconProvider::instance().iconFor(categoryKey, categoryKey));
    item->setText(1, QStringLiteral("0"));
    item->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
    QFont countFont = item->font(1);
    countFont.setFamily(ThemeManager::monoFamily());
    countFont.setPointSize(qMax(9, ThemeManager::layoutMetrics().baseFontSize - 3));
    item->setFont(1, countFont);
    item->setForeground(1, QColor(ThemeManager::tokens(m_darkTheme).text3));
    item->setExpanded(expanded);
    m_categories.insert(categoryKey, item);
    return item;
}

void ToolBox::addPlugin(QTreeWidgetItem* parent, const QString& displayName, const QString& pluginName) {
    const QString text = cleanDisplayName(displayName);
    PluginManager& plugins = PluginManager::instance();
    const QString canonicalName = plugins.resolveModuleName(pluginName);
    const PluginInfo info = plugins.pluginInfo(canonicalName.isEmpty() ? pluginName : canonicalName);
    auto* item = new QTreeWidgetItem(parent, QStringList(text));
    item->setIcon(0, ModuleIconProvider::instance().iconFor(pluginName, info.category,
                                                            parent->data(0, Qt::UserRole + 4).toString()));
    item->setToolTip(0, pluginName);
    item->setData(0, Qt::UserRole, QStringLiteral("plugin"));
    item->setData(0, Qt::UserRole + 1, pluginName);
    item->setData(0, Qt::UserRole + 2, info.id);
    parent->setText(1, QString::number(parent->childCount()));
    if (plugins.resolveModuleName(info.id).isEmpty()) {
        item->setFlags(item->flags() & ~Qt::ItemIsDragEnabled);
        item->setToolTip(0, tr("该插件不可加入流程"));
    }
    m_displayNames.insert(pluginName, text);
}

void ToolBox::populateBuiltInTools() {
    struct Category {
        const char* title;
        const char* key;
        bool expanded;
        std::initializer_list<std::pair<const char*, const char*>> plugins;
    };
    const Category categories[] = {
        {"00 - 相机驱动",
         "camera",
         true,
         {{"DirectShow 相机", "DirectShow Camera"},
          {"海康相机", "Hikvision Camera"},
          {"Video4Linux2 相机", "Video4Linux2 Camera"}}},
        {"01 - 图像处理",
         "image_processing",
         false,
         {{"图像采集", "GrabImage"},
          {"保存图像", "SaveImage"},
          {"显示图像", "ShowImage"},
          {"图像预处理", "PerProcessing"},
          {"图像裁剪", "CropImage"},
          {"内置图像操作", "ImageScript"},
          {"拼图", "JigsawPuzzle"}}},
        {"02 - 检测识别",
         "detection",
         false,
         {{"颜色识别", "ColorRecognition"}, {"斑点分析", "Blob"}, {"二维码识别", "QRCode"}, {"找圆", "FindCircle"}}},
        {"03 - 几何测量",
         "geometry",
         false,
         {{"距离测量 (点到点)", "DistancePP"},
          {"距离测量 (点到线)", "DistancePL"},
          {"线段距离", "LinesDistance"},
          {"测量矩形", "MeasureRect"},
          {"测量直线", "MeasureLine"},
          {"测量圆", "MeasureCircle"},
          {"测量间隙", "MeasureGap"},
          {"测量输入", "MeasurementInput"},
          {"点到平面距离", "PointSurfaceDistance"},
          {"区域统计", "RegionStats"},
          {"自由曲面", "FreeformSurface"}}},
        {"04 - 几何拟合",
         "relation",
         false,
         {{"圆拟合", "FitCircle"}, {"椭圆拟合", "FitEllipse"}, {"直线拟合", "FitLine"}, {"平面拟合", "FitPlane"}}},
        {"05 - 坐标标定", "calibration", false, {{"N 点标定", "NPointCalibration"}, {"坐标偏移", "CalculateOffset"}}},
        {"06 - 对位工具", "alignment", false, {{"模板匹配", "Matching"}}},
        {"07 - 逻辑工具",
         "logic",
         false,
         {{"如果", "If"},
          {"循环", "Loop"},
          {"While 循环", "While"},
          {"停止循环", "StopWhile"},
          {"条件判断", "Condition"},
          {"延时", "Delay"},
          {"并行执行", "Parallel"},
          {"队列入", "QueueIn"},
          {"队列出", "QueueOut"}}},
        {"08 - 系统工具",
         "system",
         false,
         {{"系统时间", "SystemTime"},
          {"时间切片", "TimeSlice"},
          {"数据检查", "DataCheck"},
          {"显示数据", "DisplayData"}}},
        {"09 - 变量工具", "variable", false, {{"变量定义", "VarDefine"}, {"变量设置", "VarSet"}, {"数学运算", "Math"}}},
        {"10 - 文件操作",
         "file",
         false,
         {{"保存数据", "SaveData"}, {"表格输出", "TableOutPut"}, {"写入文本", "WriteText"}, {"文件夹操作", "Folder"}}},
        {"11 - 3D 工具",
         "3d",
         false,
         {{"加载点云", "LoadPointCloud"},
          {"3D 预处理", "3DPreProcessing"},
          {"显示点", "ShowPoint"},
          {"3D 间隙测量", "GapMeasure3D"}}},
        {"12 - 深度学习",
         "deep_learning",
         false,
         {{"SAM 分割", "SamPredict"},
          {"海尔汉缺陷检测", "JiErHanDefectsDet"},
          {"边缘缺陷检测", "EdgeDefectDetection"}}},
        {"13 - 字符串处理",
         "string",
         false,
         {{"分割字符串", "SplitString"}, {"字符串格式化", "StrFormat"}, {"创建字符串", "CreateString"}}},
        {"14 - 通信",
         "communication",
         false,
         {{"PLC 通信", "PLCCommunicate"},
          {"PLC 读取", "PLCRead"},
          {"PLC 写入", "PLCWrite"},
          {"TCP 客户端", "TCPClient"},
          {"TCP 服务器", "TCPServer"},
          {"串口通信", "SerialPort"}}},
    };

    for (const Category& category : categories) {
        QTreeWidgetItem* item = addCategory(tr(category.title), QString::fromLatin1(category.key), category.expanded);
        for (const auto& [label, plugin] : category.plugins)
            addPlugin(item, tr(label), QString::fromLatin1(plugin));
    }
}

void ToolBox::addCategory(const QString& name) {
    if (!m_categories.contains(name))
        addCategory(name, name, true);
}

void ToolBox::addModule(const QString& category, const QString& moduleId, const QString& name,
                        const QString& iconPath) {
    Q_UNUSED(iconPath)
    QTreeWidgetItem* parent = m_categories.value(category);
    if (!parent)
        parent = addCategory(category, category, true);
    addPlugin(parent, name, moduleId);
}

void ToolBox::clear() {
    m_tree->clear();
    m_categories.clear();
    m_displayNames.clear();
}

void ToolBox::setSearchFilter(const QString& filter) {
    m_filter = filter.trimmed().toLower();
    updateFilter();
}

void ToolBox::updateFilter() {
    for (int i = 0; i < m_tree->topLevelItemCount(); ++i) {
        QTreeWidgetItem* category = m_tree->topLevelItem(i);
        bool hasVisibleChild = false;
        for (int j = 0; j < category->childCount(); ++j) {
            QTreeWidgetItem* module = category->child(j);
            const QString name = module->text(0).toLower();
            const QString id = module->data(0, Qt::UserRole + 1).toString().toLower();
            const bool visible = m_filter.isEmpty() || name.contains(m_filter) || id.contains(m_filter);
            module->setHidden(!visible);
            hasVisibleChild |= visible;
        }
        category->setHidden(!hasVisibleChild && !m_filter.isEmpty());
        if (hasVisibleChild)
            category->setExpanded(true);
    }
}

QString ToolBox::toolDisplayName(const QString& pluginName, const QString& fallback) const {
    const QString cached = m_displayNames.value(pluginName).trimmed();
    if (!cached.isEmpty())
        return cached;
    const QString managerName = PluginManager::instance().moduleDisplayName(pluginName).trimmed();
    return !managerName.isEmpty() ? managerName : (fallback.isEmpty() ? pluginName : fallback);
}

void ToolBox::updatePluginItem(const QString& pluginName) {
    const QString displayName = PluginManager::instance().moduleDisplayName(pluginName);
    const PluginInfo info = PluginManager::instance().pluginInfo(pluginName);
    for (QTreeWidgetItemIterator it(m_tree); *it; ++it) {
        QTreeWidgetItem* item = *it;
        const QString itemName = item->data(0, Qt::UserRole + 1).toString();
        if (item->data(0, Qt::UserRole).toString() != QLatin1String("plugin") ||
            (itemName != pluginName && PluginManager::instance().resolveModuleName(itemName) != pluginName &&
             item->data(0, Qt::UserRole + 2).toString() != info.id))
            continue;

        item->setText(0, displayName);
        const QString colorCategory = item->parent()->data(0, Qt::UserRole + 4).toString();
        item->setIcon(0, ModuleIconProvider::instance().iconFor(pluginName, info.category, colorCategory));
        item->setData(0, Qt::UserRole + 2, info.id);
        Qt::ItemFlags flags = item->flags();
        if (PluginManager::instance().resolveModuleName(info.id).isEmpty()) {
            flags &= ~Qt::ItemIsDragEnabled;
            item->setToolTip(0, tr("该插件不可加入流程"));
        } else {
            flags |= Qt::ItemIsDragEnabled;
            // 插件后来才注册成功时，必须清掉 addPlugin 阶段写入的禁用提示。
            item->setToolTip(0, itemName);
        }
        item->setFlags(flags);
        m_displayNames.insert(pluginName, displayName);
        return;
    }

    QString category = info.category.toLower();
    const QString module = pluginName.toLower();
    if (module.contains("sam") || module.contains("edgedefect") || module.contains("jierhan"))
        category = QStringLiteral("deep_learning");
    else if (module.contains("matching"))
        category = QStringLiteral("alignment");
    else if (module.contains("pointcloud") || module.contains("3dpreprocessing") || module.contains("gapmeasure3d") ||
             module.contains("showpoint"))
        category = QStringLiteral("3d");
    else if (module.contains("measure") || module.contains("distance") || module.contains("fit") ||
             module.contains("surface") || module.contains("regionstats"))
        category = QStringLiteral("geometry");
    else if (module.contains("savedata") || module.contains("tableoutput") || module.contains("writetext") ||
             module.contains("folder"))
        category = QStringLiteral("file");
    else if (module.contains("camera"))
        category = QStringLiteral("camera");

    static const QMap<QString, QString> categoryAliases = {{"file_comm", "file"}, {"hymson3d", "3d"}};
    category = categoryAliases.value(category, category);
    QTreeWidgetItem* parent = m_categories.value(category);
    if (parent)
        addPlugin(parent, displayName, pluginName);
}

void ToolBox::refreshCategoryColors(bool darkTheme) {
    m_darkTheme = darkTheme;
    for (auto it = m_categories.cbegin(); it != m_categories.cend(); ++it) {
        QTreeWidgetItem* item = it.value();
        item->setIcon(0, ModuleIconProvider::instance().iconFor(it.key(), it.key()));
        item->setForeground(1, QColor(ThemeManager::tokens(darkTheme).text3));
    }
}

} // namespace DeepLux
