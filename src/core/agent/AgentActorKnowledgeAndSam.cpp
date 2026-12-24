#include "AgentActor.h"
#include "AgentController.h"
#include "AgentMemoryStore.h"
#include "AgentRunWaiter.h"
#include "AgentToolImage.h"
#include "AnnotationSessionExport.h"
#include "AnnotationSessionTransform.h"
#include "PointCloudProjection.h"
#include "SamPredictor.h"
#include "ToolSchema.h"
#include "VisualTuningHelpers.h"
#include "base/ModuleBase.h"
#include "common/Logger.h"
#include "common/UserManager.h"
#include "communication/CommunicationManager.h"
#include "device/CameraManager.h"
#include "device/CameraParameterWrite.h"
#include "display/DisplayData.h"
#include "engine/FlowExecutionService.h"
#include "engine/FlowGraphAnalyzer.h"
#include "engine/RunEngine.h"
#include "geometry/MeasurementData.h"
#include "interface/ICamera.h"
#include "io/LabelMeImporter.h"
#include "io/PlyLoader.h"
#include "io/TiffLoader.h"
#include "manager/GlobalVarManager.h"
#include "manager/PluginManager.h"
#include "manager/ProjectManager.h"
#include "model/Annotation.h"
#include "model/AnnotationMaskOps.h"
#include "model/Project.h"
#include "platform/PathUtils.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMetaType>
#include <QMutex>
#include <QMutexLocker>
#include <QPointer>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QThread>
#include <QUndoCommand>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#ifdef Q_OS_UNIX
#include <sys/stat.h>
#elif defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <io.h>
#include <windows.h>
#endif

#include "AgentActorInternal.h"

namespace DeepLux {

using namespace AgentActorDetail;

QString AgentActor::userKnowledgeDir() {
    const QString dir = PathUtils::appDataPath() + QStringLiteral("/knowledge");
    PathUtils::ensureDirExists(dir);
    return dir;
}

namespace {
QStringList builtInKnowledgeDocumentPaths() {
    ensureAgentResources();
    QStringList paths;
    const QDir builtin(QStringLiteral(":/agent/knowledge"));
    const QStringList builtinNames = builtin.entryList({QStringLiteral("*.md")}, QDir::Files, QDir::Name);
    for (const QString& name : builtinNames)
        paths.append(builtin.filePath(name));
    if (paths.isEmpty()) {
        for (const QString& path :
             {QDir::currentPath() + QStringLiteral("/src/core/agent/knowledge/DEEPLUX.md"),
              QCoreApplication::applicationDirPath() + QStringLiteral("/../src/core/agent/knowledge/DEEPLUX.md")}) {
            if (QFileInfo::exists(path))
                paths.append(QFileInfo(path).absoluteFilePath());
        }
    }
    return paths;
}
} // namespace

QStringList AgentActor::knowledgeDocumentPaths() {
    QStringList paths = builtInKnowledgeDocumentPaths();

    // 用户知识库目录（Agent 设置 → 知识库 添加的文档）
    const QDir userDir(userKnowledgeDir());
    const QStringList userNames = userDir.entryList(
        {QStringLiteral("*.md"), QStringLiteral("*.markdown"), QStringLiteral("*.txt")}, QDir::Files, QDir::Name);
    for (const QString& name : userNames) {
        const QString path = userDir.filePath(name);
        const QFileInfo info(path);
        if (info.isFile() && !info.isSymLink())
            paths.append(path);
    }

    return paths;
}

QJsonArray AgentActor::listKnowledgeDocuments() {
    QJsonArray documents;
    const QStringList builtinPaths = builtInKnowledgeDocumentPaths();
    for (const QString& path : knowledgeDocumentPaths()) {
        const QFileInfo info(path);
        const bool builtin = builtinPaths.contains(path);
        const QString name = info.fileName();
        documents.append(QJsonObject{
            {QStringLiteral("documentId"),
             QStringLiteral("%1:%2").arg(builtin ? QStringLiteral("builtin") : QStringLiteral("user"), name)},
            {QStringLiteral("name"), name},
            {QStringLiteral("source"), builtin ? QStringLiteral("builtin") : QStringLiteral("user")},
            {QStringLiteral("sizeBytes"), info.size()},
            {QStringLiteral("removable"), !builtin}});
    }
    return documents;
}

namespace {
QString knowledgePathForId(const QString& documentId) {
    const bool builtin = documentId.startsWith(QStringLiteral("builtin:"));
    const bool user = documentId.startsWith(QStringLiteral("user:"));
    if (!builtin && !user)
        return {};
    const QString name = documentId.mid(documentId.indexOf(QLatin1Char(':')) + 1);
    if (name.isEmpty() || name == QStringLiteral(".") || name == QStringLiteral("..") ||
        name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\')) || QFileInfo(name).fileName() != name)
        return {};
    QString path;
    if (builtin) {
        for (const QString& candidate : builtInKnowledgeDocumentPaths()) {
            if (QFileInfo(candidate).fileName() == name) {
                path = candidate;
                break;
            }
        }
    } else {
        path = QDir(AgentActor::userKnowledgeDir()).filePath(name);
    }
    if (!AgentActor::knowledgeDocumentPaths().contains(path))
        return {};
    return path;
}

bool isWithinKnowledgeDirectory(const QString& path) {
    const QString root = QFileInfo(AgentActor::userKnowledgeDir()).canonicalFilePath();
    const QString resolved = QFileInfo(path).canonicalFilePath();
    if (root.isEmpty() || resolved.isEmpty() || resolved.size() <= root.size())
        return false;
#ifdef Q_OS_WIN
    constexpr Qt::CaseSensitivity kCase = Qt::CaseInsensitive;
#else
    constexpr Qt::CaseSensitivity kCase = Qt::CaseSensitive;
#endif
    if (!resolved.startsWith(root, kCase))
        return false;
    const QChar boundary = resolved.at(root.size());
    return boundary == QLatin1Char('/') || boundary == QLatin1Char('\\');
}

QMutex& knowledgeImportMutex() {
    static QMutex mutex;
    return mutex;
}
} // namespace

QJsonObject AgentActor::previewKnowledgeDocument(const QString& documentId) {
    const QString path = knowledgePathForId(documentId);
    if (path.isEmpty())
        return makeToolError(QStringLiteral("Knowledge document was not found"),
                             QStringLiteral("KNOWLEDGE_DOCUMENT_NOT_FOUND"));
    const QFileInfo info(path);
    const bool builtin = documentId.startsWith(QStringLiteral("builtin:"));
    if (!info.isFile() || info.isSymLink() || (!builtin && !isWithinKnowledgeDirectory(path)))
        return makeToolError(QStringLiteral("Knowledge document is not a regular in-library file"),
                             QStringLiteral("KNOWLEDGE_DOCUMENT_UNREADABLE"));

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return makeToolError(QStringLiteral("Knowledge document could not be read"),
                             QStringLiteral("KNOWLEDGE_DOCUMENT_UNREADABLE"));
    constexpr qint64 previewLimit = 512 * 1024;
    QByteArray bytes = file.read(previewLimit + 1);
    if (file.error() != QFileDevice::NoError)
        return makeToolError(QStringLiteral("Knowledge document could not be read"),
                             QStringLiteral("KNOWLEDGE_DOCUMENT_UNREADABLE"));
    const bool truncated = bytes.size() > previewLimit;
    if (truncated)
        bytes.resize(previewLimit);
    return QJsonObject{{QStringLiteral("documentId"), documentId},
                       {QStringLiteral("name"), info.fileName()},
                       {QStringLiteral("content"), QString::fromUtf8(bytes)},
                       {QStringLiteral("truncated"), truncated},
                       {QStringLiteral("sizeBytes"), info.size()}};
}

QJsonObject AgentActor::addKnowledgeDocument(const QString& sourcePath) {
    const QFileInfo sourceInfo(sourcePath);
    const QString suffix = sourceInfo.suffix().toLower();
    if (sourcePath.trimmed().isEmpty() || !sourceInfo.isFile() || sourceInfo.isSymLink() || !sourceInfo.isReadable() ||
        (suffix != QStringLiteral("md") && suffix != QStringLiteral("markdown") && suffix != QStringLiteral("txt")))
        return makeToolError(QStringLiteral("Source must be a readable regular .md, .markdown, or .txt file"),
                             QStringLiteral("KNOWLEDGE_DOCUMENT_SOURCE_INVALID"));

    QFile source(sourcePath);
    if (!source.open(QIODevice::ReadOnly))
        return makeToolError(QStringLiteral("Knowledge document source could not be read"),
                             QStringLiteral("KNOWLEDGE_DOCUMENT_SOURCE_INVALID"));
    const QByteArray bytes = source.readAll();
    if (source.error() != QFileDevice::NoError)
        return makeToolError(QStringLiteral("Knowledge document source could not be read"),
                             QStringLiteral("KNOWLEDGE_DOCUMENT_SOURCE_INVALID"));

    const QString name = sourceInfo.fileName();
    if (name.isEmpty() || name == QStringLiteral(".") || name == QStringLiteral("..") ||
        name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\')))
        return makeToolError(QStringLiteral("Knowledge document filename is invalid"),
                             QStringLiteral("KNOWLEDGE_DOCUMENT_SOURCE_INVALID"));

    QMutexLocker locker(&knowledgeImportMutex());
    const QString userDir = userKnowledgeDir();
    const QString target = QDir(userDir).filePath(name);
    const QFileInfo targetInfo(target);
    if (targetInfo.exists() || targetInfo.isSymLink())
        return makeToolError(QStringLiteral("A knowledge document with this filename already exists"),
                             QStringLiteral("KNOWLEDGE_DOCUMENT_EXISTS"));

    QSaveFile output(target);
    output.setDirectWriteFallback(false);
    if (!output.open(QIODevice::WriteOnly) || output.write(bytes) != bytes.size() || !output.commit()) {
        output.cancelWriting();
        return makeToolError(QStringLiteral("Knowledge document could not be imported"),
                             QStringLiteral("KNOWLEDGE_DOCUMENT_WRITE_FAILED"));
    }
    return QJsonObject{{QStringLiteral("status"), QStringLiteral("added")},
                       {QStringLiteral("documentId"), QStringLiteral("user:%1").arg(name)},
                       {QStringLiteral("name"), name},
                       {QStringLiteral("sizeBytes"), bytes.size()}};
}

QJsonObject AgentActor::removeKnowledgeDocument(const QString& documentId) {
    if (!documentId.startsWith(QStringLiteral("user:")))
        return makeToolError(QStringLiteral("Only user knowledge documents can be removed"),
                             QStringLiteral("KNOWLEDGE_DOCUMENT_READ_ONLY"));
    const QString path = knowledgePathForId(documentId);
    if (path.isEmpty())
        return makeToolError(QStringLiteral("Knowledge document was not found"),
                             QStringLiteral("KNOWLEDGE_DOCUMENT_NOT_FOUND"));
    QMutexLocker locker(&knowledgeImportMutex());
    const QFileInfo info(path);
    if (!info.isFile() || info.isSymLink() || !isWithinKnowledgeDirectory(path))
        return makeToolError(QStringLiteral("Knowledge document is not a regular in-library file"),
                             QStringLiteral("KNOWLEDGE_DOCUMENT_NOT_FOUND"));
    if (!QFile::remove(path))
        return makeToolError(QStringLiteral("Knowledge document could not be removed"),
                             QStringLiteral("KNOWLEDGE_DOCUMENT_REMOVE_FAILED"));
    return QJsonObject{{QStringLiteral("status"), QStringLiteral("removed")},
                       {QStringLiteral("documentId"), documentId},
                       {QStringLiteral("name"), info.fileName()}};
}

QJsonObject AgentActor::readDocumentation(const QJsonObject& params) {
    QString topic = params.value("topic").toString().toLower();
    if (topic.isEmpty()) {
        return makeToolError("Missing 'topic' parameter", QStringLiteral("MISSING_PARAM"));
    }

    const auto parseInteger = [&params](const QString& key, int defaultValue, int minimum, int maximum,
                                        int* value) -> bool {
        const QJsonValue input = params.value(key);
        if (input.isUndefined()) {
            *value = defaultValue;
            return true;
        }
        if (!input.isDouble())
            return false;
        const double number = input.toDouble();
        if (!std::isfinite(number) || std::floor(number) != number || number < minimum || number > maximum)
            return false;
        *value = static_cast<int>(number);
        return true;
    };
    int offset = 0;
    int limit = 10;
    if (!parseInteger(QStringLiteral("offset"), 0, 0, std::numeric_limits<int>::max(), &offset) ||
        !parseInteger(QStringLiteral("limit"), 10, 1, 50, &limit))
        return makeToolError(
            QStringLiteral("offset must be a non-negative integer and limit must be an integer in [1,50]"),
            QStringLiteral("INVALID_PARAM"));

    const QStringList knowledgePaths = knowledgeDocumentPaths();
    if (knowledgePaths.isEmpty()) {
        // 内嵌摘要作为 fallback
        return QJsonObject{{"topic", topic},
                           {"content", "Knowledge base not found. Use get_module_params_schema(instanceId) "
                                       "to discover parameters for specific modules."},
                           {"sections", 0},
                           {"offset", offset},
                           {"limit", limit},
                           {"totalSections", 0},
                           {"hasMore", false}};
    }

    // 遍历全部知识库文档（内置 + 用户添加），按二、三级标题分节；
    // 兼顾精确子串命中、中英文分词/二元切片与 BM25 相关性排序，提高中文语义与多词检索召回率。
    struct DocSection {
        QString docName;
        QString titleLower;
        QString textLower;
        QString formatted;
        QHash<QString, int> termFreq;
        int tokenCount = 0;
        int order = 0;
    };
    auto tokenizeText = [](const QString& input) -> QStringList {
        const QString lower = input.toLower();
        QStringList tokens;
        static const QRegularExpression wordRe(QStringLiteral("[a-z0-9_.:-]+"));
        QRegularExpressionMatchIterator it = wordRe.globalMatch(lower);
        while (it.hasNext()) {
            const QString w = it.next().captured(0);
            if (!w.isEmpty())
                tokens.append(w);
        }
        // 提取连续 CJK 字符做 2-gram + 单字补齐，无需外部分词器即可匹配中文术语
        QString cjkRun;
        auto flushCjk = [&]() {
            if (cjkRun.isEmpty())
                return;
            if (cjkRun.size() == 1) {
                tokens.append(cjkRun);
            } else {
                for (int i = 0; i + 1 < cjkRun.size(); ++i)
                    tokens.append(cjkRun.mid(i, 2));
                if (cjkRun.size() <= 6)
                    tokens.append(cjkRun);
            }
            cjkRun.clear();
        };
        for (const QChar ch : lower) {
            if (ch.unicode() >= 0x4E00 && ch.unicode() <= 0x9FFF)
                cjkRun.append(ch);
            else
                flushCjk();
        }
        flushCjk();
        return tokens;
    };

    QList<DocSection> allSections;
    int seq = 0;
    for (const QString& path : knowledgePaths) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
            continue;
        }
        const QString content = QString::fromUtf8(file.readAll());
        file.close();

        const QString docName = QFileInfo(path).fileName();
        QStringList sections;
        QString currentSection;
        static const QRegularExpression sectionHeading(QStringLiteral("^#{2,3}\\s+"));
        for (const QString& line : content.split(QLatin1Char('\n'))) {
            if (sectionHeading.match(line).hasMatch() && !currentSection.isEmpty()) {
                sections.append(currentSection);
                currentSection.clear();
            }
            currentSection.append(line);
            currentSection.append(QLatin1Char('\n'));
        }
        if (!currentSection.isEmpty())
            sections.append(currentSection);
        for (const QString& sec : sections) {
            const QString body =
                sec.length() > 2000 ? sec.left(2000) + "\n... (truncated, use more specific topic)" : sec.trimmed();
            const int nl = sec.indexOf(QLatin1Char('\n'));
            const QString heading = (nl >= 0 ? sec.left(nl) : sec).toLower();
            DocSection record;
            record.docName = docName;
            record.titleLower = heading;
            record.textLower = sec.toLower();
            record.formatted = QStringLiteral("[来源: %1]\n%2").arg(docName, body);
            record.order = seq++;
            const QStringList tokens = tokenizeText(sec);
            record.tokenCount = qMax(1, tokens.size());
            for (const QString& tok : tokens)
                record.termFreq[tok] += 1;
            allSections.append(std::move(record));
        }
    }

    QStringList relevant;
    if (topic == QLatin1String("all")) {
        for (const DocSection& s : allSections)
            relevant.append(s.formatted);
    } else if (!allSections.isEmpty()) {
        // 机器视觉领域中英文同义扩展（仅追加，不丢原始词）
        static const QVector<QStringList> synonymGroups{
            {QStringLiteral("点云"), QStringLiteral("pointcloud"), QStringLiteral("point_cloud"),
             QStringLiteral("pointcloud3d"), QStringLiteral("3d")},
            {QStringLiteral("平面度"), QStringLiteral("flatness"), QStringLiteral("hymsonplanardegree"),
             QStringLiteral("planardegree"), QStringLiteral("fitplane")},
            {QStringLiteral("缺陷"), QStringLiteral("defect"), QStringLiteral("defectdetection")},
            {QStringLiteral("间隙"), QStringLiteral("gap"), QStringLiteral("gapmeasure3d"),
             QStringLiteral("measuregap")},
            {QStringLiteral("裁剪"), QStringLiteral("crop"), QStringLiteral("cropimage"), QStringLiteral("rectangles"),
             QStringLiteral("region")},
            {QStringLiteral("视口"), QStringLiteral("分屏"), QStringLiteral("viewport"), QStringLiteral("split2"),
             QStringLiteral("split3"), QStringLiteral("grid4")},
            {QStringLiteral("流程"), QStringLiteral("flow"), QStringLiteral("工位"), QStringLiteral("workflow")},
            {QStringLiteral("标定"), QStringLiteral("calibration"), QStringLiteral("npoint")},
        };
        QSet<QString> queryTerms;
        for (const QString& tok : tokenizeText(topic))
            queryTerms.insert(tok);
        for (const QStringList& group : synonymGroups) {
            bool hit = false;
            for (const QString& g : group) {
                if (topic.contains(g) || queryTerms.contains(g)) {
                    hit = true;
                    break;
                }
            }
            if (hit) {
                for (const QString& g : group) {
                    queryTerms.insert(g);
                    for (const QString& sub : tokenizeText(g))
                        queryTerms.insert(sub);
                }
            }
        }

        double avgDocLen = 0.0;
        for (const DocSection& s : allSections)
            avgDocLen += s.tokenCount;
        avgDocLen = qMax(1.0, avgDocLen / static_cast<double>(allSections.size()));

        QHash<QString, int> docFreq;
        for (const QString& term : queryTerms) {
            int df = 0;
            for (const DocSection& s : allSections) {
                if (s.termFreq.contains(term))
                    ++df;
            }
            docFreq.insert(term, df);
        }

        struct ScoredSection {
            double score = 0.0;
            int order = 0;
            QString formatted;
        };
        QList<ScoredSection> scored;
        constexpr double k1 = 1.2;
        constexpr double b = 0.75;
        const double totalDocs = static_cast<double>(allSections.size());
        for (const DocSection& s : allSections) {
            double score = 0.0;
            const bool exactBodyHit = s.textLower.contains(topic);
            const bool exactTitleHit = s.titleLower.contains(topic);
            if (exactTitleHit)
                score += 2000.0;
            else if (exactBodyHit)
                score += 1000.0;

            for (const QString& term : queryTerms) {
                const int tf = s.termFreq.value(term, 0);
                if (tf <= 0)
                    continue;
                const int df = docFreq.value(term, 0);
                const double idf = std::log((totalDocs - df + 0.5) / (df + 0.5) + 1.0);
                const double norm = tf * (k1 + 1.0) / (tf + k1 * (1.0 - b + b * s.tokenCount / avgDocLen));
                const double titleBoost = s.titleLower.contains(term) ? 2.0 : 1.0;
                score += idf * norm * titleBoost;
            }
            if (score > 0.0)
                scored.append({score, s.order, s.formatted});
        }
        std::sort(scored.begin(), scored.end(), [](const ScoredSection& a, const ScoredSection& b) {
            if (std::abs(a.score - b.score) > 1e-6)
                return a.score > b.score;
            return a.order < b.order;
        });
        for (const ScoredSection& item : scored)
            relevant.append(item.formatted);
    }

    const int totalSections = relevant.size();
    const QStringList page = relevant.mid(offset, limit);
    if (totalSections == 0) {
        return QJsonObject{{"topic", topic},
                           {"content", QString("No documentation found for '%1'. "
                                               "Try broader topics like 'workflow', 'modules', 'params', "
                                               "or a module name like 'FindCircle'. Users can add custom "
                                               "documents via Agent Settings → Knowledge Base.")
                                           .arg(topic)},
                           {"sections", 0},
                           {"offset", offset},
                           {"limit", limit},
                           {"totalSections", 0},
                           {"hasMore", false}};
    }

    return QJsonObject{{"topic", topic},
                       {"sections", page.size()},
                       {"content", page.join("\n\n")},
                       {"offset", offset},
                       {"limit", limit},
                       {"totalSections", totalSections},
                       {"hasMore", static_cast<qint64>(offset) + page.size() < totalSections}};
}

// --- SAM 批3：Agent 工具化 SAM（共享 SamPredictor 同步预测核心）---

QJsonObject AgentActor::samPredict(const QJsonObject& params) {
    const QString serverUrl = params.value("serverUrl").toString(QStringLiteral("http://127.0.0.1:8990"));
    const int timeoutMs = params.value("timeoutMs").toInt(30000);

    SamPromptItem item;
    item.label = params.value("label").toString(QStringLiteral("object"));
    QString perr;
    if (!parseSamPointsJson(params.value("points"), item.positivePoints, true, perr))
        return makeToolError(QString("points 非法: %1").arg(perr), QStringLiteral("INVALID_PARAM"));
    if (!parseSamPointsJson(params.value("negativePoints"), item.negativePoints, true, perr))
        return makeToolError(QString("negativePoints 非法: %1").arg(perr), QStringLiteral("INVALID_PARAM"));
    if (!parseSamBoxJson(params.value("box"), item.box, perr))
        return makeToolError(QString("box 非法: %1").arg(perr), QStringLiteral("INVALID_PARAM"));
    if (item.positivePoints.isEmpty() && !item.box.isValid())
        return makeToolError(QString("points 与 box 至少提供一个 prompt"), QStringLiteral("INVALID_PARAM"));
    // 批4（C）：候选选择（0=最佳；上界越界由 SamPredictor 按实际候选数失败关闭）
    const QJsonValue candIdx = params.value("candidateIndex");
    if (!candIdx.isUndefined() && !candIdx.isNull()) {
        if (!candIdx.isDouble() || candIdx.toDouble() < 0 || candIdx.toDouble() > 7 ||
            candIdx.toDouble() != double(qRound(candIdx.toDouble())))
            return makeToolError(QString("candidateIndex 必须为 [0,7] 整数"), QStringLiteral("INVALID_PARAM"));
        item.candidateIndex = qRound(candIdx.toDouble());
    }

    // imagePath 存在性/serverUrl/timeoutMs 由 runSamPredictBatch 先行校验（不发网络请求）
    const SamPredictOutcome outcome =
        runSamPredictBatch(serverUrl, params.value("imagePath").toString(), {item}, timeoutMs);
    if (!outcome.ok && !outcome.uncertainStage.isEmpty())
        return makeSamUncertainToolResult(outcome);
    if (!outcome.ok)
        return makeToolError(outcome.error, QStringLiteral("PRECONDITION_FAILED"));

    const Region2D& region = outcome.regions.first();
    QJsonArray polygon;
    for (const QPointF& p : region.polygon)
        polygon.append(QJsonArray{p.x(), p.y()});
    // 批4（C）：候选摘要回传（score 列表，降序）——LLM 可据此改选 candidateIndex
    QJsonArray candidateScores;
    for (const double s : outcome.candidateScores.value(0))
        candidateScores.append(s);
    // 不回传 maskRle 本体（可达 MB 级，会撑爆 LLM 上下文），仅给出长度
    return QJsonObject{
        {"status", QStringLiteral("predicted")},
        {"label", region.label},
        {"score", region.score},
        {"bbox", QJsonArray{region.bbox.x(), region.bbox.y(), region.bbox.width(), region.bbox.height()}},
        {"polygon", polygon},
        {"polygonPoints", region.polygon.size()},
        {"maskRleLength", region.maskRle.size()},
        {"modelName", outcome.modelName},
        {"candidateCount", candidateScores.size()},
        {"candidateScores", candidateScores},
        {"candidateIndex", item.candidateIndex}};
}

QJsonObject AgentActor::samAnnotate(const QJsonObject& params) {
    const QString imagePath = params.value("imagePath").toString();
    const QString sessionPath = params.value("sessionPath").toString();
    const QString serverUrl = params.value("serverUrl").toString(QStringLiteral("http://127.0.0.1:8990"));
    const int timeoutMs = params.value("timeoutMs").toInt(30000);

    if (sessionPath.trimmed().isEmpty())
        return makeToolError(QString("sessionPath 不能为空"), QStringLiteral("INVALID_PARAM"));
    // 批4（B）：prompt 来源二选一——items 或 labelMePath（互斥且必选其一）
    const QString labelMePath = params.value("labelMePath").toString().trimmed();
    const QJsonValue itemsValue = params.value("items");
    const bool hasItems = itemsValue.isArray();
    if (hasItems == !labelMePath.isEmpty())
        return makeToolError(QString("items 与 labelMePath 必须恰好提供一个（互斥）"), QStringLiteral("INVALID_PARAM"));

    QList<SamPromptItem> prompts;
    int importedRectangles = 0;
    int skippedShapes = 0;
    if (!labelMePath.isEmpty()) {
        // LabelMe 矩形框 → box prompt 批量：严格导入失败关闭；非矩形/退化
        // 形状跳过并计数，结果中显式报告（不静默）
        QList<LabelMeShape> shapes;
        QString importError;
        if (!LabelMeImporter::loadShapes(labelMePath, shapes, &importError))
            return makeToolError(QString("LabelMe 导入失败：%1").arg(importError), QStringLiteral("INVALID_PARAM"));
        const QList<LabelMeBox> boxes = LabelMeImporter::rectangleBoxes(shapes, &skippedShapes);
        if (boxes.isEmpty())
            return makeToolError(QString("LabelMe 无可用矩形框（跳过非矩形/退化形状 %1 个）").arg(skippedShapes),
                                 QStringLiteral("INVALID_PARAM"));
        if (boxes.size() > 16)
            return makeToolError(QString("LabelMe 矩形数 %1 超出 [1,16]").arg(boxes.size()),
                                 QStringLiteral("INVALID_PARAM"));
        for (const LabelMeBox& labelMeBox : boxes) {
            SamPromptItem item;
            item.label = labelMeBox.label;
            item.box = labelMeBox.box;
            prompts.append(item);
        }
        importedRectangles = boxes.size();
    } else {
        const QJsonArray items = itemsValue.toArray();
        if (items.isEmpty() || items.size() > 16)
            return makeToolError(QString("items 数量必须在 [1,16]"), QStringLiteral("INVALID_PARAM"));
        for (int i = 0; i < items.size(); ++i) {
            if (!items[i].isObject())
                return makeToolError(QString("items[%1] 必须为对象").arg(i), QStringLiteral("INVALID_PARAM"));
            const QJsonObject itemObj = items[i].toObject();
            SamPromptItem item;
            item.label = itemObj.value("label").toString(QStringLiteral("object"));
            QString perr;
            if (!parseSamPointsJson(itemObj.value("points"), item.positivePoints, true, perr))
                return makeToolError(QString("items[%1].points 非法: %2").arg(i).arg(perr),
                                     QStringLiteral("INVALID_PARAM"));
            if (!parseSamPointsJson(itemObj.value("negativePoints"), item.negativePoints, true, perr))
                return makeToolError(QString("items[%1].negativePoints 非法: %2").arg(i).arg(perr),
                                     QStringLiteral("INVALID_PARAM"));
            if (!parseSamBoxJson(itemObj.value("box"), item.box, perr))
                return makeToolError(QString("items[%1].box 非法: %2").arg(i).arg(perr),
                                     QStringLiteral("INVALID_PARAM"));
            if (item.positivePoints.isEmpty() && !item.box.isValid())
                return makeToolError(QString("items[%1]：points 与 box 至少提供一个 prompt").arg(i),
                                     QStringLiteral("INVALID_PARAM"));
            // 批4（C）：每项可选 candidateIndex（0=最佳；越界由 SamPredictor 失败关闭）
            const QJsonValue candIdx = itemObj.value("candidateIndex");
            if (!candIdx.isUndefined() && !candIdx.isNull()) {
                if (!candIdx.isDouble() || candIdx.toDouble() < 0 || candIdx.toDouble() > 7 ||
                    candIdx.toDouble() != double(qRound(candIdx.toDouble())))
                    return makeToolError(QString("items[%1].candidateIndex 必须为 [0,7] 整数").arg(i),
                                         QStringLiteral("INVALID_PARAM"));
                item.candidateIndex = qRound(candIdx.toDouble());
            }
            prompts.append(item);
        }
    }

    // 图像必须可读：会话需要记录真实宽高（不伪造尺寸）
    const QImage image(imagePath);
    if (imagePath.isEmpty() || image.isNull())
        return makeToolError(QString("无法读取图像：%1").arg(imagePath), QStringLiteral("PRECONDITION_FAILED"));

    // 既有会话：追加语义；加载失败、绑定异图、同路径尺寸不符或内容摘要不符
    // 均失败关闭（不覆盖用户数据，不把旧坐标系标注追加进新图）
    AnnotationSession session;
    const QString digest = AnnotationSession::computeImageDigest(image);
    if (QFileInfo::exists(sessionPath)) {
        QString loadError;
        session = AnnotationSession::load(sessionPath, &loadError);
        if (!loadError.isEmpty())
            return makeToolError(QString("标注会话加载失败：%1").arg(loadError), QStringLiteral("PRECONDITION_FAILED"));
        if (!session.imagePath.isEmpty() && session.imagePath != imagePath)
            return makeToolError(QString("会话已绑定其他图像（%1），拒绝混图追加").arg(session.imagePath),
                                 QStringLiteral("PRECONDITION_FAILED"));
        // 批3 复核二轮（P1-4）：同路径 ≠ 同图——文件被替换后旧标注属于旧坐标系，
        // 尺寸与像素内容摘要（AnnotationSession::computeImageDigest）双重校验
        if (session.imageWidth > 0 && session.imageHeight > 0 &&
            (session.imageWidth != image.width() || session.imageHeight != image.height()))
            return makeToolError(QString("同路径图像尺寸与既有会话不一致（旧 %1x%2 vs 新 %3x%4），拒绝追加")
                                     .arg(session.imageWidth)
                                     .arg(session.imageHeight)
                                     .arg(image.width())
                                     .arg(image.height()),
                                 QStringLiteral("PRECONDITION_FAILED"));
        // 批3 复核三轮（P1-1）：摘要策略收紧——有摘要必须一致；无摘要且已含
        // 标注 = 无法证明图像未被替换，拒绝追加（不静默把旧坐标系标注重绑到
        // 新图）；仅空会话允许补记摘要
        if (!session.imageDigest.isEmpty()) {
            if (session.imageDigest != digest)
                return makeToolError(QString("同路径图像内容已变化（摘要不符），拒绝把旧坐标系标注追加进新图"),
                                     QStringLiteral("PRECONDITION_FAILED"));
        } else if (!session.annotations.isEmpty()) {
            return makeToolError(QString("既有会话缺少图像摘要且已含标注，无法校验图像未被替换，拒绝追加"),
                                 QStringLiteral("PRECONDITION_FAILED"));
        }
    }
    session.imageDigest = digest; // 仅三种路径到达：新文件 / 摘要一致 / 空会话补记

    // 全有或全无：任一 prompt 预测失败则不写文件
    const SamPredictOutcome outcome = runSamPredictBatch(serverUrl, imagePath, prompts, timeoutMs);
    if (!outcome.ok) {
        if (!outcome.uncertainStage.isEmpty())
            return makeSamUncertainToolResult(outcome);
        QJsonObject result = makeToolError(outcome.error, QStringLiteral("PRECONDITION_FAILED"));
        if (outcome.failedIndex >= 0)
            result.insert(QStringLiteral("failedItem"), outcome.failedIndex);
        return result;
    }

    const QString modelName = outcome.modelName.isEmpty() ? QStringLiteral("sam") : outcome.modelName;
    QJsonArray objectIds;
    for (int i = 0; i < outcome.regions.size(); ++i) {
        const Region2D& region = outcome.regions[i];
        AnnotationObject obj;
        obj.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        obj.label = region.label;
        obj.bbox = region.bbox;
        obj.polygon = region.polygon;
        obj.maskRle = region.maskRle;
        obj.score = region.score;
        obj.prompts.pointsPos = prompts[i].positivePoints;
        obj.prompts.pointsNeg = prompts[i].negativePoints;
        if (prompts[i].box.isValid())
            obj.prompts.box = prompts[i].box;
        obj.modelName = modelName;
        session.annotations.append(obj);
        objectIds.append(obj.id);
    }
    session.imagePath = imagePath;
    session.imageWidth = image.width();
    session.imageHeight = image.height();
    if (session.modelName.isEmpty())
        session.modelName = modelName;

    QString saveError;
    if (!session.save(sessionPath, &saveError))
        return makeToolError(QString("标注会话保存失败：%1").arg(saveError), QStringLiteral("PRECONDITION_FAILED"));

    QJsonObject result{{"status", QStringLiteral("annotated")},
                       {"added", objectIds.size()},
                       {"total", session.annotations.size()},
                       {"sessionPath", sessionPath},
                       {"objectIds", objectIds}};
    if (importedRectangles > 0) {
        // 批4（B）：LabelMe 导入统计显式回传（跳过数不为 0 时一并报告，不静默）
        result.insert(QStringLiteral("importedRectangles"), importedRectangles);
        result.insert(QStringLiteral("skippedShapes"), skippedShapes);
    }
    return result;
}

QJsonObject AgentActor::getAnnotationSession(const QJsonObject& params) {
    constexpr qint64 kMaxSessionBytes = 64LL * 1024 * 1024;
    constexpr qint64 kMaxResponseBytes = 64 * 1024;
    constexpr int kMaxPageSize = 50;

    const QJsonValue pathValue = params.value(QStringLiteral("sessionPath"));
    if (!pathValue.isString() || pathValue.toString().isEmpty())
        return makeToolError(QStringLiteral("sessionPath must be a non-empty string"), QStringLiteral("INVALID_PARAM"));

    auto readInteger = [&params](const QString& key, int defaultValue, int maximum, int* out) {
        const QJsonValue value = params.value(key);
        if (value.isUndefined()) {
            *out = defaultValue;
            return true;
        }
        if (!value.isDouble() || !std::isfinite(value.toDouble()) || value.toDouble() < 0 ||
            value.toDouble() > maximum || std::floor(value.toDouble()) != value.toDouble())
            return false;
        *out = int(value.toDouble());
        return true;
    };

    int offset = 0;
    int limit = 20;
    if (!readInteger(QStringLiteral("offset"), 0, std::numeric_limits<int>::max(), &offset) ||
        !readInteger(QStringLiteral("limit"), 20, kMaxPageSize, &limit) || limit < 1)
        return makeToolError(QStringLiteral("offset must be a non-negative integer and limit must be in [1, 50]"),
                             QStringLiteral("INVALID_PARAM"));

    const QJsonValue polygonValue = params.value(QStringLiteral("includePolygon"));
    if (!polygonValue.isUndefined() && !polygonValue.isBool())
        return makeToolError(QStringLiteral("includePolygon must be a boolean"), QStringLiteral("INVALID_PARAM"));
    const bool includePolygon = polygonValue.toBool(false);

    const QString sessionPath = pathValue.toString();
    const QFileInfo info(sessionPath);
    if (!info.exists())
        return makeToolError(QStringLiteral("Annotation session file was not found"), QStringLiteral("FILE_NOT_FOUND"));
    if (!info.isFile() || info.isSymLink())
        return makeToolError(QStringLiteral("Annotation session path must name a regular file"),
                             QStringLiteral("PRECONDITION_FAILED"));

    QFile file(sessionPath);
    if (!file.open(QIODevice::ReadOnly))
        return makeToolError(QStringLiteral("Annotation session file is not readable"),
                             QStringLiteral("PRECONDITION_FAILED"));

    QString loadError;
    AnnotationSession::LoadResult loadResult = AnnotationSession::LoadResult::IoError;
    const AnnotationSession session =
        AnnotationSession::loadFromDevice(file, kMaxSessionBytes, &loadResult, &loadError);
    if (loadResult == AnnotationSession::LoadResult::SizeLimitExceeded)
        return makeToolError(QStringLiteral("Annotation session exceeds the 64 MiB Agent read limit"),
                             QStringLiteral("INPUT_LIMIT_EXCEEDED"));
    if (loadResult == AnnotationSession::LoadResult::IoError)
        return makeToolError(QStringLiteral("Annotation session could not be read: %1").arg(loadError),
                             QStringLiteral("PRECONDITION_FAILED"));
    if (loadResult != AnnotationSession::LoadResult::Success)
        return makeToolError(QStringLiteral("Invalid annotation session: %1").arg(loadError),
                             QStringLiteral("INVALID_SESSION"));

    const int total = session.annotations.size();
    const int first = std::min(offset, total);
    const int last = int(std::min<qint64>(total, qint64(first) + limit));
    QJsonArray annotations;
    for (int i = first; i < last; ++i) {
        const AnnotationObject& object = session.annotations[i];
        const AnnotationPrompt& prompt = object.prompts;
        QJsonObject item{
            {QStringLiteral("id"), object.id},
            {QStringLiteral("label"), object.label},
            {QStringLiteral("bbox"),
             QJsonArray{object.bbox.x(), object.bbox.y(), object.bbox.width(), object.bbox.height()}},
            {QStringLiteral("score"), object.score},
            {QStringLiteral("modelName"), object.modelName},
            {QStringLiteral("prompt"), QJsonObject{{QStringLiteral("positivePointCount"), prompt.pointsPos.size()},
                                                   {QStringLiteral("negativePointCount"), prompt.pointsNeg.size()},
                                                   {QStringLiteral("hasBox"), prompt.box.has_value()}}}};
        if (includePolygon) {
            QJsonArray polygon;
            for (const QPointF& point : object.polygon)
                polygon.append(QJsonArray{point.x(), point.y()});
            item.insert(QStringLiteral("polygon"), polygon);
        }
        annotations.append(item);
    }

    QJsonObject result{{QStringLiteral("status"), QStringLiteral("session_loaded")},
                       {QStringLiteral("sessionPath"), sessionPath},
                       {QStringLiteral("imagePath"), session.imagePath},
                       {QStringLiteral("imageWidth"), session.imageWidth},
                       {QStringLiteral("imageHeight"), session.imageHeight},
                       {QStringLiteral("modelName"), session.modelName},
                       {QStringLiteral("hasImageDigest"), !session.imageDigest.isEmpty()},
                       {QStringLiteral("total"), total},
                       {QStringLiteral("offset"), offset},
                       {QStringLiteral("limit"), limit},
                       {QStringLiteral("hasMore"), last < total},
                       {QStringLiteral("annotations"), annotations}};
    if (QJsonDocument(result).toJson(QJsonDocument::Compact).size() > kMaxResponseBytes)
        return makeToolError(QStringLiteral("Annotation session page exceeds 65536 UTF-8 bytes; lower limit or omit "
                                            "includePolygon"),
                             QStringLiteral("OUTPUT_LIMIT"));
    return result;
}

// --- 第一迭代：闭环 / 观测工具 ---

bool AgentActor::engineMatchesProject(const Project* project) const {
    if (!project)
        return false;
    RunEngine& engine = RunEngine::instance();
    if (!engine.loadedProjectMatches(project))
        return false;
    const QList<ModuleInstance> modules = project->modules();
    const QList<ModuleBase*> engineModules = engine.modules();
    if (modules.size() != engineModules.size())
        return false;
    QHash<QString, const ModuleBase*> runtimeById;
    for (const ModuleBase* module : engineModules) {
        const QString instanceId = module->instanceName().isEmpty() ? module->name() : module->instanceName();
        runtimeById.insert(instanceId, module);
    }
    for (const ModuleInstance& instance : modules) {
        const ModuleBase* runtimeModule = runtimeById.value(instance.id);
        if (!runtimeModule || runtimeModule->property("deeplux.pluginId").toString() != instance.moduleId)
            return false;
        QJsonObject expectedParams = runtimeModule->defaultParams();
        for (auto it = instance.params.constBegin(); it != instance.params.constEnd(); ++it)
            expectedParams.insert(it.key(), it.value());
        if (runtimeModule->currentParams() != expectedParams) {
            return false;
        }
    }
    return true;
}

bool AgentActor::ensureEngineLoaded(QString* error, bool forceReload) {
    Project* project = ProjectManager::instance().currentProject();
    if (!project) {
        if (error)
            *error = QStringLiteral("No project opened");
        return false;
    }
    RunEngine& engine = RunEngine::instance();
    if (!forceReload && !m_engineProjectDirty && engineMatchesProject(project))
        return true;
    if (engine.isBusy()) {
        if (error)
            *error = QStringLiteral("Flow is running");
        return false;
    }
    QString loadError;
    QMetaObject::Connection errorConn = QObject::connect(&engine, &RunEngine::errorOccurred, &engine,
                                                         [&loadError](const QString& err) { loadError = err; });
    const bool loaded = engine.loadProject(project);
    QObject::disconnect(errorConn);
    if (!loaded) {
        if (error)
            *error = loadError.isEmpty() ? QStringLiteral("Failed to load project") : loadError;
        return false;
    }
    m_engineProjectDirty = false;
    return true;
}

AgentActor::RunWaitResult AgentActor::runAndWait(const QString& mode, int timeoutMs, bool forceReload,
                                                 const QJsonObject& authorization) {
    Q_UNUSED(mode)
    RunWaitResult out;
    RunEngine& engine = RunEngine::instance();
    Project* project = ProjectManager::instance().currentProject();
    if (project) {
        QString loadError;
        if (!ensureEngineLoaded(&loadError, forceReload)) {
            out.error = loadError;
            return out;
        }
    }
    // 无工程时保持 run_flow 既有语义：直接使用引擎里已手动加载的模块
    if (engine.modules().isEmpty()) {
        out.error = project ? QStringLiteral("No modules to run") : QStringLiteral("No project opened");
        return out;
    }
    // 后台执行（设计 §8.2）：run_flow(wait=true) 通过 FlowExecutionService 启动 Single。
    FlowExecutionService::JobRequest request;
    request.authorization = authorization;
    const AgentRunWaiter::Outcome outcome = m_runWaiter->waitForRun(
        engine, timeoutMs, [&request]() { return FlowExecutionService::instance().startSingle(&request); });
    out.started = !outcome.rejectedStart && !outcome.reentrantRejected;
    out.finished = outcome.finished;
    out.timedOut = outcome.timedOut;
    out.aborted = outcome.aborted;
    out.pausedAtBreakpoint = outcome.pausedAtBreakpoint;
    out.pausedByUser = outcome.pausedByUser;
    out.startFailed = outcome.startFailed;
    out.startError = outcome.startError;
    out.runId = request.runId;
    out.reentrant = outcome.reentrantRejected;
    out.rejectedStart = outcome.rejectedStart;
    out.failedModule = outcome.failedModule;
    out.elapsedMs = outcome.result.elapsedMs;
    out.ok = outcome.finished && outcome.result.success;
    if (outcome.finished && !outcome.result.success)
        out.error = outcome.result.errorMessage;
    out.totalRuns = engine.totalRuns();
    out.successRuns = engine.successRuns();
    if (outcome.finished) {
        // 后台执行（设计 §8.2）：引擎 runFinished 早于 Service job 收尾（endExternalJob），
        // 返回前等待 job 真正结束，保持 wait=true“返回即引擎空闲”的既有语义
        // （否则紧随其后的 get_node_runtime_outputs 等工具会读到 engine_busy）。
        // t13：收尾确认同样走事件循环；此时 worker 只做 endExternalJob，等待通常瞬间完成。
        (void) waitForServiceIdleViaEvents(FlowExecutionService::instance(), 5000);
    }
    if (outcome.timedOut || outcome.aborted) {
        // 超时/中止：优先 Service::stop()（job 级取消标志；无 Service job 时它内部回退引擎停止），
        // 并等待停止收尾，避免调用方紧接着读到忙状态。
        // t13 观察：这里必须在 GUI 事件循环内等待 jobFinished——同步 waitForIdle 会阻塞 GUI，
        // 而 worker 可能正阻塞在 BlockingQueuedConnection 等待 GUI 执行 gui 亲和模块（互等死锁）。
        FlowExecutionService::instance().stop();
        (void) waitForServiceIdleViaEvents(FlowExecutionService::instance(), 5000);
    }
    return out;
}

QJsonObject AgentActor::validateWorkflow(const QJsonObject& params) {
    Q_UNUSED(params)
    Project* project = ProjectManager::instance().currentProject();
    if (!project)
        return errorObject(QStringLiteral("No project opened"), QStringLiteral("no_project"));
    RunEngine& engine = RunEngine::instance();
    if (engine.isBusy())
        return errorObject(QStringLiteral("Flow is running; stop it before validating"), QStringLiteral("engine_busy"));
    QString loadError;
    if (!ensureEngineLoaded(&loadError))
        return errorObject(loadError, QStringLiteral("engine_load_failed"));

    const int moduleCount = project->modules().size();
    QJsonArray issues;
    if (moduleCount == 0) {
        issues.append(QJsonObject{{QStringLiteral("code"), QStringLiteral("no_modules")},
                                  {QStringLiteral("node"), QString()},
                                  {QStringLiteral("message"), QStringLiteral("Project has no modules")}});
        return QJsonObject{
            {QStringLiteral("ok"), false}, {QStringLiteral("issues"), issues}, {QStringLiteral("moduleCount"), 0}};
    }
    for (const RunEngine::FlowIssue& issue : engine.validateFlowIssues()) {
        issues.append(QJsonObject{{QStringLiteral("code"), issue.code},
                                  {QStringLiteral("node"), issue.node},
                                  {QStringLiteral("port"), issue.port},
                                  {QStringLiteral("message"), issue.message}});
    }
    return QJsonObject{{QStringLiteral("ok"), issues.isEmpty()},
                       {QStringLiteral("issues"), issues},
                       {QStringLiteral("moduleCount"), moduleCount}};
}

QJsonObject AgentActor::getNodeRuntimeOutputs(const QJsonObject& params) {
    Project* project = ProjectManager::instance().currentProject();
    if (!project)
        return errorObject(QStringLiteral("No project opened"), QStringLiteral("no_project"));
    RunEngine& engine = RunEngine::instance();
    if (engine.isBusy()) {
        return errorObject(QStringLiteral("Flow is running; stop it before reading node outputs"),
                           QStringLiteral("engine_busy"));
    }
    QString loadError;
    if (!ensureEngineLoaded(&loadError))
        return errorObject(loadError, QStringLiteral("engine_load_failed"));

    const QString nodeName = params.value("nodeName").toString();
    NodeRef ref;
    if (!resolveNodeRef(project, nodeName, &ref))
        return errorObject(QString("Module not found: %1").arg(nodeName), QStringLiteral("node_not_found"));

    const QMap<QString, RunEngine::ModuleRuntimeInfo> snapshot = engine.moduleRuntimeSnapshot();
    const RunEngine::ModuleRuntimeInfo info = snapshot.value(ref.runtimeName);
    const PortOutputsPayload payload = serializePortOutputs(engine.nodePortOutputs(ref.runtimeName));

    QJsonObject result{{QStringLiteral("node"), ref.runtimeName},
                       {QStringLiteral("instanceId"), ref.instanceId},
                       {QStringLiteral("frameId"), static_cast<double>(engine.lastFrameId())},
                       {QStringLiteral("outputs"), payload.outputs}};
    if (!payload.unsupported.isEmpty()) {
        QJsonArray unsupported;
        for (const QString& port : payload.unsupported)
            unsupported.append(port);
        result.insert(QStringLiteral("unsupportedPorts"), unsupported);
    }
    if (!info.valid) {
        result.insert(QStringLiteral("lastStatus"), QStringLiteral("unknown"));
        result.insert(QStringLiteral("note"), QStringLiteral("node has no runtime output yet; run the flow first"));
        return result;
    }
    QString status = QStringLiteral("success");
    if (info.skipped)
        status = QStringLiteral("skipped");
    else if (!info.success)
        status = QStringLiteral("failed");
    result.insert(QStringLiteral("lastStatus"), status);
    result.insert(QStringLiteral("elapsedMs"), info.elapsedMs);
    result.insert(QStringLiteral("finishedAt"), info.finishedAt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz")));
    if (status == QStringLiteral("failed"))
        result.insert(QStringLiteral("errorMessage"), info.errorMessage);
    return result;
}

QJsonObject AgentActor::getExecutionLogs(const QJsonObject& params) {
    const QString category = params.value("category").toString().trimmed();
    const QString levelName = params.value("level").toString(QStringLiteral("debug")).trimmed().toLower();
    const QString keyword = params.value("keyword").toString();
    const int limit = qBound(1, params.value("limit").toInt(50), 200);

    LogLevel minLevel = LogLevel::Debug;
    if (levelName == QStringLiteral("info"))
        minLevel = LogLevel::Info;
    else if (levelName == QStringLiteral("warning"))
        minLevel = LogLevel::Warning;
    else if (levelName == QStringLiteral("error"))
        minLevel = LogLevel::Error;
    else if (levelName == QStringLiteral("success"))
        minLevel = LogLevel::Success;

    QList<LogEntry> matched;
    const QList<LogEntry> all = Logger::instance().logs();
    for (const LogEntry& entry : all) {
        if (!category.isEmpty() && entry.category != category)
            continue;
        if (static_cast<int>(entry.level) < static_cast<int>(minLevel))
            continue;
        if (!keyword.isEmpty() && !entry.message.contains(keyword, Qt::CaseInsensitive))
            continue;
        matched.append(entry);
    }

    QJsonArray entries;
    const int first = qMax(0, matched.size() - limit);
    for (int i = first; i < matched.size(); ++i) {
        entries.append(QJsonObject{
            {QStringLiteral("time"), matched[i].timestamp.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"))},
            {QStringLiteral("level"), logLevelName(matched[i].level)},
            {QStringLiteral("category"), matched[i].category},
            {QStringLiteral("message"), matched[i].message}});
    }
    return QJsonObject{{QStringLiteral("entries"), entries},
                       {QStringLiteral("total"), matched.size()},
                       {QStringLiteral("truncated"), matched.size() > entries.size()},
                       {QStringLiteral("source"), QStringLiteral("Logger::memory")}};
}

QJsonObject AgentActor::tuneNodeAndVerify(const QJsonObject& params) {
    Project* project = ProjectManager::instance().currentProject();
    if (!project)
        return QJsonObject{{"success", false}, {"error", "No project opened"}, {"code", "no_project"}};

    const QString nodeName = params.value("nodeName").toString();
    RunEngine& engine = RunEngine::instance();
    if (engine.isBusy()) {
        return QJsonObject{
            {"success", false}, {"error", "Flow is running; stop it before tuning"}, {"code", "engine_busy"}};
    }

    QString loadError;
    if (!ensureEngineLoaded(&loadError))
        return QJsonObject{{"success", false}, {"error", loadError}, {"code", "engine_load_failed"}};

    NodeRef ref;
    if (!resolveNodeRef(project, nodeName, &ref)) {
        return QJsonObject{
            {"success", false}, {"error", QString("Module not found: %1").arg(nodeName)}, {"code", "node_not_found"}};
    }

    const QJsonValue parametersValue = params.value("parameters");
    const QJsonObject patch = parametersValue.toObject();
    if (!parametersValue.isObject() || patch.isEmpty() || patch.size() > 32)
        return invalidParameter(QStringLiteral("'parameters' must be a non-empty object with 1..32 keys"), QString());

    const QString runMode = params.value("runMode").toString(QStringLiteral("flow"));
    if (runMode != QStringLiteral("flow") && runMode != QStringLiteral("node"))
        return invalidParameter(QString("Invalid runMode: %1").arg(runMode), QString());
    const int timeoutMs = qBound(1000, params.value("timeoutMs").toInt(60000), 300000);

    const std::optional<ModuleInstance> instOpt = project->moduleById(ref.instanceId);
    if (!instOpt) {
        return QJsonObject{
            {"success", false}, {"error", QString("Module not found: %1").arg(nodeName)}, {"code", "node_not_found"}};
    }
    std::unique_ptr<IModule> mod(PluginManager::instance().createModule(instOpt->moduleId));
    if (!mod) {
        return QJsonObject{{"success", false},
                           {"error", QString("Cannot create module for validation: %1").arg(instOpt->moduleId)},
                           {"code", "invalid_parameter"}};
    }

    // 预校验全部键：任一键失败 → 工程参数零修改
    const QJsonObject currentParams = mergedParams(mod.get(), *instOpt);
    QJsonObject normalized;
    QJsonObject merged = currentParams;
    for (auto it = patch.constBegin(); it != patch.constEnd(); ++it) {
        const ParamNormalizeResult conversion = normalizeParamValue(mod.get(), *instOpt, it.key(), it.value());
        if (!conversion.ok)
            return invalidParameter(conversion.error, it.key());
        normalized.insert(it.key(), conversion.value);
        merged.insert(it.key(), conversion.value);
        QString verr;
        if (!mod->validateParams(merged, verr))
            return invalidParameter(verr, it.key());
    }

    QJsonObject beforeValues;
    QJsonObject afterValues;
    for (auto it = normalized.constBegin(); it != normalized.constEnd(); ++it) {
        beforeValues.insert(it.key(), scalarToString(currentParams.value(it.key())));
        afterValues.insert(it.key(), scalarToString(merged.value(it.key())));
    }

    // 复用 set_module_params 的原子参数命令，保留同一撤销代际检查与批次宏语义。
    const QJsonObject applied = setModuleParams(
        QJsonObject{{QStringLiteral("instanceId"), ref.instanceId}, {QStringLiteral("values"), normalized}});
    if (applied.contains(QStringLiteral("error")))
        return applied;
    m_engineProjectDirty = true;

    QJsonObject result{{QStringLiteral("node"), ref.runtimeName}, {QStringLiteral("instanceId"), ref.instanceId},
                       {QStringLiteral("runMode"), runMode},      {QStringLiteral("applied"), normalized.size()},
                       {QStringLiteral("before"), beforeValues},  {QStringLiteral("after"), afterValues},
                       {QStringLiteral("undoable"), true}};

    if (runMode == QStringLiteral("node")) {
        // 零副作用改参核对：不执行节点、不触发运行，返回上一帧输出
        const PortOutputsPayload payload = serializePortOutputs(engine.nodePortOutputs(ref.runtimeName));
        const RunEngine::ModuleRuntimeInfo info = engine.moduleRuntimeSnapshot().value(ref.runtimeName);
        QString status = QStringLiteral("unknown");
        if (info.valid)
            status = info.skipped ? QStringLiteral("skipped")
                                  : (info.success ? QStringLiteral("success") : QStringLiteral("failed"));
        result.insert(QStringLiteral("success"), true);
        result.insert(QStringLiteral("executed"), false);
        result.insert(QStringLiteral("staleOutputs"), payload.outputs);
        result.insert(QStringLiteral("lastStatus"), status);
        result.insert(QStringLiteral("note"), QStringLiteral("runMode=node does not execute the flow; outputs are from "
                                                             "the previous run. Use runMode=flow to verify."));
        return result;
    }

    const auto tuneFailure = [&](const QString& code, const QString& error, const QString& failedModule) {
        QJsonObject failure{
            {"success", false},
            {"code", code},
            {"error", error},
            {"node", ref.runtimeName},
            {"runMode", runMode},
            {"applied", normalized.size()},
            {"parametersRolledBack", false},
            {"note", QStringLiteral("Parameters were applied and kept; undo one step to roll back the whole patch.")},
            {"before", beforeValues},
            {"after", afterValues}};
        if (!failedModule.isEmpty())
            failure.insert(QStringLiteral("failedModule"), failedModule);
        return failure;
    };

    const RunWaitResult run = runAndWait(QStringLiteral("once"), timeoutMs, true);
    if (run.timedOut)
        return tuneFailure(QStringLiteral("timeout"), QString("Flow did not finish within %1 ms").arg(timeoutMs),
                           QString());
    if (run.aborted)
        return tuneFailure(QStringLiteral("cancelled"), QStringLiteral("Run aborted by user"), QString());
    if (run.reentrant) {
        return tuneFailure(QStringLiteral("reentrant_wait"),
                           QStringLiteral("Another run wait is already active on this thread"), QString());
    }
    if (run.pausedAtBreakpoint) {
        return tuneFailure(QStringLiteral("paused_at_breakpoint"),
                           QStringLiteral("Flow paused at a breakpoint; continue or stop it from the UI"), QString());
    }
    if (!run.started)
        return tuneFailure(QStringLiteral("run_failed"), run.error, run.failedModule);

    const PortOutputsPayload payload = serializePortOutputs(engine.nodePortOutputs(ref.runtimeName));
    const RunEngine::ModuleRuntimeInfo info = engine.moduleRuntimeSnapshot().value(ref.runtimeName);
    QString status = QStringLiteral("unknown");
    if (info.valid)
        status = info.skipped ? QStringLiteral("skipped")
                              : (info.success ? QStringLiteral("success") : QStringLiteral("failed"));
    result.insert(QStringLiteral("success"), run.ok);
    result.insert(QStringLiteral("elapsedMs"), run.elapsedMs);
    result.insert(QStringLiteral("outputs"), payload.outputs);
    result.insert(QStringLiteral("lastStatus"), status);
    if (!run.ok) {
        result.insert(QStringLiteral("code"), QStringLiteral("run_failed"));
        result.insert(QStringLiteral("failedModule"), run.failedModule);
        result.insert(QStringLiteral("errorMessage"), run.error);
        result.insert(QStringLiteral("error"), run.error);
        // 设计取舍：参数保留（不静默回滚），一次撤销可回滚整组；用显式字段告知模型
        result.insert(QStringLiteral("parametersRolledBack"), false);
        result.insert(QStringLiteral("note"),
                      QStringLiteral("Parameters were applied and kept; undo one step to roll back the whole patch."));
    }
    return result;
}

namespace {
// Phase 2（3D 投影快照）：扫描引擎输出寻找点云源。regionId 非空只看 region:<id> 端口；
// 否则取所有模块所有端口的第一个点云。两种载荷形态：直接 PointCloudData 元类型，
// 或 ImageData 携带点云（MeasurementKeys::PointCloud 载体）。
std::optional<PointCloudData> findPointCloudSource(Project* proj, RunEngine& engine, const QString& regionId) {
    if (!proj)
        return std::nullopt;
    const QString regionKey = regionId.isEmpty() ? QString() : QStringLiteral("region:") + regionId;
    for (const ModuleInstance& instance : proj->modules()) {
        // 注册键解析与 resolveNodeRef 一致（显示名优先、实例 id 兜底）
        QString runtimeKey;
        if (engine.getModule(instance.name))
            runtimeKey = instance.name;
        else if (engine.getModule(instance.id))
            runtimeKey = instance.id;
        else
            continue;
        const PortValueMap ports = engine.nodePortOutputs(runtimeKey);
        for (auto it = ports.constBegin(); it != ports.constEnd(); ++it) {
            if (!regionKey.isEmpty() && it.key() != regionKey)
                continue;
            const QVariant& value = it.value();
            if (value.userType() == qMetaTypeId<PointCloudData>())
                return value.value<PointCloudData>();
            if (value.canConvert<ImageData>()) {
                QString extractError;
                const std::optional<PointCloudData> extracted =
                    MeasurementData::pointCloud(value.value<ImageData>(), &extractError);
                if (extracted.has_value())
                    return extracted;
            }
        }
    }
    return std::nullopt;
}

// 投影结果 → 结果 JSON（imagePath/source/pointCount/bounds/…）。写盘失败返回空对象。
QJsonObject buildPointCloudProjectionJson(const PointCloudProjectionResult& rendered, const QString& regionId,
                                          const QRect& cropRect = QRect(), bool annotateGrid = false,
                                          QString* outErrorCode = nullptr, QString* outErrorText = nullptr) {
    QImage finalImage = rendered.image;
    QRect appliedCrop;
    if (cropRect.isValid() || annotateGrid) {
        finalImage = VisualTuningHelpers::applyCropAndGrid(finalImage, cropRect, annotateGrid, 0, &appliedCrop);
        if (finalImage.isNull()) {
            if (outErrorCode)
                *outErrorCode = QStringLiteral("invalid_param");
            if (outErrorText)
                *outErrorText = QStringLiteral("cropRect does not intersect projected image bounds");
            return QJsonObject();
        }
    }
    const QString path = AgentToolImage::writeImage(finalImage, QStringLiteral("capture_viewport_image"));
    if (path.isEmpty())
        return QJsonObject();
    QJsonObject result{
        {QStringLiteral("imagePath"), path},
        {QStringLiteral("width"), finalImage.width()},
        {QStringLiteral("height"), finalImage.height()},
        {QStringLiteral("source"), QStringLiteral("pointcloud_projection")},
        {QStringLiteral("projection"), projectionAxisName(ProjectionAxis::TopZ)},
        {QStringLiteral("pointCount"), rendered.pointCount},
        {QStringLiteral("bytes"), static_cast<double>(QFileInfo(path).size())},
        {QStringLiteral("bounds"), QJsonObject{{QStringLiteral("minX"), rendered.bounds[0]},
                                               {QStringLiteral("maxX"), rendered.bounds[1]},
                                               {QStringLiteral("minY"), rendered.bounds[2]},
                                               {QStringLiteral("maxY"), rendered.bounds[3]},
                                               {QStringLiteral("minZ"), rendered.bounds[4]},
                                               {QStringLiteral("maxZ"), rendered.bounds[5]}}},
    };
    if (!regionId.isEmpty())
        result.insert(QStringLiteral("regionId"), regionId);
    if (annotateGrid)
        result.insert(QStringLiteral("annotatedGrid"), true);
    if (cropRect.isValid() && appliedCrop.isValid()) {
        result.insert(QStringLiteral("appliedCropRect"),
                      QJsonArray{appliedCrop.x(), appliedCrop.y(), appliedCrop.width(), appliedCrop.height()});
    }
    return result;
}

QString formatCompactJsonValue(const QJsonValue& val) {
    if (val.isString())
        return val.toString().left(40);
    if (val.isBool())
        return val.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (val.isDouble())
        return QString::number(val.toDouble(), 'g', 6);
    if (val.isArray())
        return QString::fromUtf8(QJsonDocument(val.toArray()).toJson(QJsonDocument::Compact)).left(40);
    if (val.isObject())
        return QString::fromUtf8(QJsonDocument(val.toObject()).toJson(QJsonDocument::Compact)).left(40);
    return QStringLiteral("null");
}
} // namespace

QJsonObject AgentActor::captureViewportImage(const QJsonObject& params) {
    // 多视口/多区域截图（Visual-in-the-Loop 升级）：
    // - viewportId：指定视口的合成画面（含 ROI/拟合叠加与 3D 渲染结果）；
    // - regionId：CropImage 区域——先解析固定到该区域的视口绑定，回退模块 region:<id> 端口输出图；
    // - 两者皆空：遗留路径（主数据源视口 → 上一帧流程输出）。
    // Phase 2 + Phase A：projection 参数支持显式轴 / multi_view（2×2 四视图拼图）/ auto / viewport；
    // 可选 cropRect（局部放大）与 annotateGrid（原图坐标网格与尺寸徽章）。
    const QString requestedViewportId = params.value(QStringLiteral("viewportId")).toString().trimmed();
    QString regionId = params.value(QStringLiteral("regionId")).toString().trimmed();
    if (regionId.startsWith(QStringLiteral("region:"))) {
        regionId = regionId.section(QLatin1Char(':'), 1); // 兼容端口 id 写法 region:rect_1
    }
    QRect cropRect;
    QString cropErr;
    if (!VisualTuningHelpers::parseCropRect(params.value(QStringLiteral("cropRect")), &cropRect, &cropErr))
        return errorObject(cropErr, QStringLiteral("invalid_param"));
    const bool annotateGrid = params.value(QStringLiteral("annotateGrid")).toBool(false);

    Project* proj = ProjectManager::instance().currentProject();
    RunEngine& engine = RunEngine::instance();

    const QString projectionMode = params.value(QStringLiteral("projection")).toString().trimmed().toLower();
    ProjectionAxis explicitAxis = ProjectionAxis::TopZ;
    const bool hasExplicitAxis = parseProjectionAxis(projectionMode, &explicitAxis);
    const bool isMultiView = (projectionMode == QLatin1String("multi_view"));
    if (!projectionMode.isEmpty() && !hasExplicitAxis && !isMultiView && projectionMode != QLatin1String("auto") &&
        projectionMode != QLatin1String("viewport")) {
        return errorObject(
            QString("Invalid projection mode: %1 (expected auto | viewport | top_z | front_y | side_x | multi_view)")
                .arg(projectionMode),
            QStringLiteral("invalid_param"));
    }

    // 显式 multi_view：纯 CPU 2×2 四视图拼图（TopZ / FrontY / SideX / Z 统计卡）。
    if (isMultiView) {
        const std::optional<PointCloudData> cloud = findPointCloudSource(proj, engine, regionId);
        if (!cloud.has_value()) {
            return errorObject(
                regionId.isEmpty()
                    ? QString("No point cloud found in module outputs — run the flow first, or pass regionId "
                              "to target a specific region")
                    : QString("Region '%1' produced no point cloud output — run the flow or pin a viewport to it "
                              "first")
                          .arg(regionId),
                QStringLiteral("no_point_cloud"));
        }
        QString errCode;
        QString errText;
        QImage multiImg = VisualTuningHelpers::composePointCloudMultiView(*cloud, 480, 360, &errCode, &errText);
        if (multiImg.isNull())
            return errorObject(errText.isEmpty() ? QStringLiteral("Failed to render point-cloud multi_view") : errText,
                               errCode.isEmpty() ? QStringLiteral("invalid_point_cloud") : errCode);
        QRect appliedCrop;
        if (cropRect.isValid() || annotateGrid) {
            multiImg = VisualTuningHelpers::applyCropAndGrid(multiImg, cropRect, annotateGrid, 0, &appliedCrop);
            if (multiImg.isNull())
                return errorObject(QStringLiteral("cropRect does not intersect image bounds"),
                                   QStringLiteral("invalid_param"));
        }
        const QString path = AgentToolImage::writeImage(multiImg, QStringLiteral("capture_viewport_image"));
        if (path.isEmpty())
            return errorObject(QStringLiteral("Failed to write multi_view image: cannot save PNG"),
                               QStringLiteral("image_write_failed"));
        QJsonObject res{{QStringLiteral("imagePath"), path},
                        {QStringLiteral("width"), multiImg.width()},
                        {QStringLiteral("height"), multiImg.height()},
                        {QStringLiteral("source"), QStringLiteral("pointcloud_multi_view")},
                        {QStringLiteral("projection"), QStringLiteral("multi_view")},
                        {QStringLiteral("bytes"), static_cast<double>(QFileInfo(path).size())}};
        if (!regionId.isEmpty())
            res.insert(QStringLiteral("regionId"), regionId);
        if (annotateGrid)
            res.insert(QStringLiteral("annotatedGrid"), true);
        if (cropRect.isValid() && appliedCrop.isValid()) {
            res.insert(QStringLiteral("appliedCropRect"),
                       QJsonArray{appliedCrop.x(), appliedCrop.y(), appliedCrop.width(), appliedCrop.height()});
        }
        return res;
    }

    // 显式轴向：纯 CPU 正交投影高度图（offscreen/headless 可用），点云源严格限定。
    if (hasExplicitAxis) {
        const std::optional<PointCloudData> cloud = findPointCloudSource(proj, engine, regionId);
        if (!cloud.has_value()) {
            return errorObject(
                regionId.isEmpty()
                    ? QString("No point cloud found in module outputs — run the flow first, or pass regionId "
                              "to target a specific region")
                    : QString("Region '%1' produced no point cloud output — run the flow or pin a viewport to it "
                              "first")
                          .arg(regionId),
                QStringLiteral("no_point_cloud"));
        }
        const PointCloudProjectionResult rendered = PointCloudProjection::project(*cloud, explicitAxis);
        if (!rendered.valid)
            return errorObject(rendered.errorText, rendered.errorCode);
        QString errCode;
        QString errText;
        QJsonObject projectedResult =
            buildPointCloudProjectionJson(rendered, regionId, cropRect, annotateGrid, &errCode, &errText);
        if (projectedResult.isEmpty()) {
            return errorObject(errText.isEmpty() ? QStringLiteral("Failed to write projected image: cannot save PNG")
                                                 : errText,
                               errCode.isEmpty() ? QStringLiteral("image_write_failed") : errCode);
        }
        // 显式轴：projection 字段用真实轴向（buildPointCloudProjectionJson 缺省填 top_z）。
        projectedResult.insert(QStringLiteral("projection"), projectionAxisName(explicitAxis));
        return projectedResult;
    }

    // auto 模式回退：GL 抓帧无图像时以 CPU top_z 点云投影替代；无点云/写盘失败返回空对象（调用方保留原错误）。
    const auto tryAutoPointCloudFallback = [&]() -> QJsonObject {
        if (projectionMode != QLatin1String("auto"))
            return QJsonObject();
        const std::optional<PointCloudData> cloud = findPointCloudSource(proj, engine, regionId);
        if (!cloud.has_value())
            return QJsonObject();
        const PointCloudProjectionResult rendered = PointCloudProjection::project(*cloud, ProjectionAxis::TopZ);
        if (!rendered.valid)
            return QJsonObject();
        return buildPointCloudProjectionJson(rendered, regionId, cropRect, annotateGrid);
    };

    // regionId → 固定到该区域的视口（工程绑定，pinnedRegionId 兼容 region: 前缀）。
    QString effectiveViewportId = requestedViewportId;
    QImage regionImage;
    if (!regionId.isEmpty() && effectiveViewportId.isEmpty() && proj) {
        for (const ViewportBinding& binding : proj->viewportBindings()) {
            QString pinnedRegion = binding.pinnedRegionId;
            if (pinnedRegion.startsWith(QStringLiteral("region:"))) {
                pinnedRegion = pinnedRegion.section(QLatin1Char(':'), 1);
            }
            if (pinnedRegion == regionId && !binding.viewportId.isEmpty()) {
                effectiveViewportId = binding.viewportId;
                break;
            }
        }
    }
    // 无绑定视口可解析 → 回退模块 region:<id> 端口的运行输出图（与 export_node_output 同源，忙时拒绝）。
    if (!regionId.isEmpty() && effectiveViewportId.isEmpty()) {
        if (engine.isBusy()) {
            return errorObject(QStringLiteral("Flow is running; stop it before capturing a region output image"),
                               QStringLiteral("engine_busy"));
        }
        if (!proj) {
            return errorObject(QStringLiteral("No project opened"), QStringLiteral("no_project"));
        }
        for (const ModuleInstance& instance : proj->modules()) {
            // 与 resolveNodeRef 一致地解析引擎注册键（显示名优先、实例 id 兜底）：
            // loadProject 现以 instanceName=inst.id 注册，此处为防御性对齐——
            // 未来注册键变化时不会静默查空、误报 region_not_resolved。
            QString runtimeKey;
            if (engine.getModule(instance.name))
                runtimeKey = instance.name;
            else if (engine.getModule(instance.id))
                runtimeKey = instance.id;
            else
                continue;
            const QVariant imageValue = engine.nodePortOutputs(runtimeKey).value(QStringLiteral("region:") + regionId);
            if (imageValue.userType() == qMetaTypeId<ImageData>()) {
                const ImageData data = imageValue.value<ImageData>();
                if (data.isValid()) {
                    regionImage = data.toQImage();
                    break;
                }
            }
        }
        if (regionImage.isNull()) {
            const QJsonObject autoFallback = tryAutoPointCloudFallback();
            if (!autoFallback.isEmpty())
                return autoFallback;
            return errorObject(QString("Region '%1' is not pinned to any viewport and no module produced "
                                       "region:%1 output — run the flow or pin a viewport to it first")
                                   .arg(regionId),
                               QStringLiteral("region_not_resolved"));
        }
    }

    QImage image;
    QString source;
    QString providerError;
    if (!effectiveViewportId.isEmpty()) {
        // 显式视口：只认该视口内容，不回退 lastOutput（避免「要 B 给 A」的假成功）。
        if (m_viewportImageProvider) {
            image = m_viewportImageProvider(effectiveViewportId, &providerError);
        }
        if (image.isNull()) {
            const QJsonObject autoFallback = tryAutoPointCloudFallback();
            if (!autoFallback.isEmpty())
                return autoFallback;
            return errorObject(providerError.isEmpty()
                                   ? QString("Viewport '%1' has no displayable content").arg(effectiveViewportId)
                                   : providerError,
                               QStringLiteral("no_image"));
        }
        source = QStringLiteral("viewport");
    } else if (!regionImage.isNull()) {
        image = regionImage;
        source = QStringLiteral("region_output");
    } else {
        if (m_viewportImageProvider) {
            image = m_viewportImageProvider(QString(), &providerError);
            if (!image.isNull())
                source = QStringLiteral("viewport");
        }
        if (image.isNull()) {
            const ImageData last = engine.lastOutput();
            if (last.isValid()) {
                image = last.toQImage();
                source = QStringLiteral("last_output");
            }
        }
        if (image.isNull()) {
            const QJsonObject autoFallback = tryAutoPointCloudFallback();
            if (!autoFallback.isEmpty())
                return autoFallback;
            return errorObject(providerError.isEmpty() ? QStringLiteral("No image available in the viewport")
                                                       : providerError,
                               QStringLiteral("no_image"));
        }
    }
    QRect appliedCrop;
    if (cropRect.isValid() || annotateGrid) {
        image = VisualTuningHelpers::applyCropAndGrid(image, cropRect, annotateGrid, 0, &appliedCrop);
        if (image.isNull())
            return errorObject(QStringLiteral("cropRect does not intersect image bounds"),
                               QStringLiteral("invalid_param"));
    }
    const QString path = AgentToolImage::writeImage(image, QStringLiteral("capture_viewport_image"));
    if (path.isEmpty())
        return errorObject(QStringLiteral("Failed to write image: cannot save PNG"),
                           QStringLiteral("image_write_failed"));
    QJsonObject result{{QStringLiteral("imagePath"), path},
                       {QStringLiteral("width"), image.width()},
                       {QStringLiteral("height"), image.height()},
                       {QStringLiteral("source"), source},
                       {QStringLiteral("bytes"), static_cast<double>(QFileInfo(path).size())}};
    if (!effectiveViewportId.isEmpty())
        result.insert(QStringLiteral("viewportId"), effectiveViewportId);
    if (!regionId.isEmpty())
        result.insert(QStringLiteral("regionId"), regionId);
    if (annotateGrid)
        result.insert(QStringLiteral("annotatedGrid"), true);
    if (cropRect.isValid() && appliedCrop.isValid()) {
        result.insert(QStringLiteral("appliedCropRect"),
                      QJsonArray{appliedCrop.x(), appliedCrop.y(), appliedCrop.width(), appliedCrop.height()});
    }
    return result;
}

QJsonObject AgentActor::exportNodeOutput(const QJsonObject& params) {
    Project* project = ProjectManager::instance().currentProject();
    if (!project)
        return errorObject(QStringLiteral("No project opened"), QStringLiteral("no_project"));
    RunEngine& engine = RunEngine::instance();
    if (engine.isBusy()) {
        return errorObject(QStringLiteral("Flow is running; stop it before exporting node output"),
                           QStringLiteral("engine_busy"));
    }
    QString loadError;
    if (!ensureEngineLoaded(&loadError))
        return errorObject(loadError, QStringLiteral("engine_load_failed"));

    const QString nodeName = params.value("nodeName").toString();
    NodeRef ref;
    if (!resolveNodeRef(project, nodeName, &ref))
        return errorObject(QString("Module not found: %1").arg(nodeName), QStringLiteral("node_not_found"));

    const QString format = params.value("format").toString(QStringLiteral("png")).toLower();
    QImage image;
    QString source = QStringLiteral("module_output");
    const PortValueMap ports = engine.nodePortOutputs(ref.runtimeName);
    const QVariant imageValue = ports.value(QStringLiteral("image"));
    if (imageValue.userType() == qMetaTypeId<ImageData>()) {
        const ImageData data = imageValue.value<ImageData>();
        if (data.isValid())
            image = data.toQImage();
    }
    if (image.isNull()) {
        const ImageData moduleImage = engine.moduleOutput(ref.runtimeName);
        if (moduleImage.isValid())
            image = moduleImage.toQImage();
    }
    // R3（设计 §4.6）：本工具只接受节点运行输出，禁止回退到视口/上一帧——
    // 回退会把"节点无图像"变成假成功，且与 capture_viewport_image 的职责混淆。
    if (image.isNull())
        return errorObject(QString("Node '%1' produced no image output").arg(ref.runtimeName),
                           QStringLiteral("no_image_output"));

    const QString path = AgentToolImage::writeImage(image, QStringLiteral("export_node_output"), format);
    if (path.isEmpty())
        return errorObject(QStringLiteral("Failed to write image"), QStringLiteral("image_write_failed"));
    return QJsonObject{{QStringLiteral("imagePath"), path},
                       {QStringLiteral("width"), image.width()},
                       {QStringLiteral("height"), image.height()},
                       {QStringLiteral("source"), source},
                       {QStringLiteral("format"), format},
                       {QStringLiteral("bytes"), static_cast<double>(QFileInfo(path).size())}};
}

QJsonObject AgentActor::searchTools(const QJsonObject& params) {
    const QString query = params.value(QStringLiteral("query")).toString().trimmed();
    const QString category = params.value(QStringLiteral("category")).toString().trimmed();
    // 空查询守卫：query 与 category 皆空会命中全部工具并一次性解锁多个领域分组，
    // 削弱分层按需加载的省 token 效果（审核问题 #4）。
    if (query.isEmpty() && category.isEmpty())
        return errorObject(QStringLiteral("search_tools requires a non-empty 'query' or 'category'"),
                           QStringLiteral("invalid_param"));
    const int limit = qBound(1, params.value(QStringLiteral("limit")).toInt(15), 50);

    const QHash<QString, int> usageCounts =
        AgentMemoryStore::toolUsageCounts(ProjectManager::instance().currentProject());
    const QList<ToolDefinition> matched = ToolSchema::instance().searchTools(query, category, limit, usageCounts);
    QJsonArray toolsArray;
    QSet<QString> activatedCategories;
    for (const ToolDefinition& tool : matched) {
        if (!tool.category.isEmpty() && tool.category != QLatin1String("core"))
            activatedCategories.insert(tool.category);
        QJsonArray paramNames;
        for (const ToolParam& p : tool.params)
            paramNames.append(p.name);
        toolsArray.append(QJsonObject{{QStringLiteral("name"), tool.name},
                                      {QStringLiteral("category"), tool.category},
                                      {QStringLiteral("readOnly"), tool.readOnly},
                                      {QStringLiteral("dangerous"), tool.dangerous},
                                      {QStringLiteral("description"), tool.description},
                                      {QStringLiteral("paramNames"), paramNames}});
    }
    QStringList cats = activatedCategories.values();
    cats.sort();
    QJsonArray catsJson;
    for (const QString& c : cats)
        catsJson.append(c);
    return QJsonObject{
        {QStringLiteral("status"), QStringLiteral("ok")},
        {QStringLiteral("total"), toolsArray.size()},
        {QStringLiteral("activatedCategories"), catsJson},
        {QStringLiteral("availableCategories"), QJsonArray::fromStringList(ToolSchema::instance().categories())},
        {QStringLiteral("tools"), toolsArray}};
}

QJsonObject AgentActor::updatePlan(const QJsonObject& params) {
    const QJsonValue stepsValue = params.value(QStringLiteral("steps"));
    if (!stepsValue.isArray())
        return makeToolError(QStringLiteral("steps must be an array"), QStringLiteral("INVALID_PARAM"));
    const QJsonArray rawSteps = stepsValue.toArray();
    if (rawSteps.size() > 16)
        return makeToolError(QStringLiteral("At most 16 plan steps are allowed"), QStringLiteral("INVALID_PARAM"));

    static const QSet<QString> validStatuses{QStringLiteral("pending"), QStringLiteral("in_progress"),
                                             QStringLiteral("done"), QStringLiteral("skipped"),
                                             QStringLiteral("failed")};
    QJsonArray normalizedSteps;
    for (const QJsonValue& val : rawSteps) {
        if (!val.isObject())
            return makeToolError(QStringLiteral("Each plan step must be an object"), QStringLiteral("INVALID_PARAM"));
        const QJsonObject step = val.toObject();
        const QString title = step.value(QStringLiteral("title")).toString().trimmed();
        const QString status = step.value(QStringLiteral("status")).toString(QStringLiteral("pending")).trimmed();
        if (title.isEmpty() || !validStatuses.contains(status))
            return makeToolError(QStringLiteral("Step requires non-empty title and valid status"),
                                 QStringLiteral("INVALID_PARAM"));
        normalizedSteps.append(QJsonObject{{QStringLiteral("title"), title}, {QStringLiteral("status"), status}});
    }
    return QJsonObject{{QStringLiteral("status"), QStringLiteral("ok")},
                       {QStringLiteral("total"), normalizedSteps.size()},
                       {QStringLiteral("steps"), normalizedSteps}};
}

QJsonObject AgentActor::inspectViewportOrPort(const QJsonObject& params) {
    const QString viewportId = params.value(QStringLiteral("viewportId")).toString().trimmed();
    const QString nodeName = params.value(QStringLiteral("nodeName")).toString().trimmed();
    const QString port = params.value(QStringLiteral("port")).toString(QStringLiteral("image")).trimmed();
    const QString format = params.value(QStringLiteral("format")).toString(QStringLiteral("png")).toLower();
    if (format != QLatin1String("png") && format != QLatin1String("jpg"))
        return errorObject(QStringLiteral("Unsupported image format"), QStringLiteral("INVALID_PARAM"));
    QRect cropRect;
    QString cropErr;
    if (!VisualTuningHelpers::parseCropRect(params.value(QStringLiteral("cropRect")), &cropRect, &cropErr))
        return errorObject(cropErr, QStringLiteral("INVALID_PARAM"));
    const bool annotateGrid = params.value(QStringLiteral("annotateGrid")).toBool(false);

    if (!viewportId.isEmpty()) {
        QJsonObject guiRes = AgentController::instance().executeDataSourceViewAction(
            QStringLiteral("__capture_viewport_image"),
            QJsonObject{{QStringLiteral("viewportId"), viewportId}, {QStringLiteral("format"), format}});
        if (!guiRes.contains(QStringLiteral("error"))) {
            if (cropRect.isValid() || annotateGrid) {
                const QString origPath = guiRes.value(QStringLiteral("imagePath")).toString();
                QImage loaded(origPath);
                QRect appliedCrop;
                QImage transformed =
                    VisualTuningHelpers::applyCropAndGrid(loaded, cropRect, annotateGrid, 0, &appliedCrop);
                if (transformed.isNull())
                    return errorObject(QStringLiteral("cropRect does not intersect viewport image bounds"),
                                       QStringLiteral("INVALID_PARAM"));
                const QString newPath = AgentToolImage::writeImage(transformed, QStringLiteral("inspect_port"), format);
                if (newPath.isEmpty())
                    return errorObject(QStringLiteral("Failed to write image"), QStringLiteral("image_write_failed"));
                if (!origPath.isEmpty() && origPath != newPath)
                    QFile::remove(origPath);
                guiRes.insert(QStringLiteral("imagePath"), newPath);
                guiRes.insert(QStringLiteral("width"), transformed.width());
                guiRes.insert(QStringLiteral("height"), transformed.height());
                guiRes.insert(QStringLiteral("bytes"), static_cast<double>(QFileInfo(newPath).size()));
                if (annotateGrid)
                    guiRes.insert(QStringLiteral("annotatedGrid"), true);
                if (cropRect.isValid() && appliedCrop.isValid()) {
                    guiRes.insert(
                        QStringLiteral("appliedCropRect"),
                        QJsonArray{appliedCrop.x(), appliedCrop.y(), appliedCrop.width(), appliedCrop.height()});
                }
            }
            return guiRes;
        }
        if (nodeName.isEmpty())
            return guiRes;
    }

    if (nodeName.isEmpty())
        return errorObject(QStringLiteral("Either viewportId or nodeName is required"),
                           QStringLiteral("MISSING_PARAM"));

    Project* project = ProjectManager::instance().currentProject();
    if (!project)
        return errorObject(QStringLiteral("No project opened"), QStringLiteral("no_project"));
    RunEngine& engine = RunEngine::instance();
    if (engine.isBusy())
        return errorObject(QStringLiteral("Flow is running; stop it before inspecting node output"),
                           QStringLiteral("engine_busy"));
    QString loadError;
    if (!ensureEngineLoaded(&loadError))
        return errorObject(loadError, QStringLiteral("engine_load_failed"));

    NodeRef ref;
    if (!resolveNodeRef(project, nodeName, &ref))
        return errorObject(QString("Module not found: %1").arg(nodeName), QStringLiteral("node_not_found"));

    const PortValueMap ports = engine.nodePortOutputs(ref.runtimeName);
    QImage image;
    const QVariant portValue = ports.value(port);
    if (portValue.userType() == qMetaTypeId<ImageData>()) {
        const ImageData data = portValue.value<ImageData>();
        if (data.isValid())
            image = data.toQImage();
    }
    if (image.isNull() && port == QLatin1String("image")) {
        const ImageData fallback = engine.moduleOutput(ref.runtimeName);
        if (fallback.isValid())
            image = fallback.toQImage();
    }
    if (image.isNull())
        return errorObject(QString("Port '%1.%2' has no image output").arg(ref.runtimeName, port),
                           QStringLiteral("no_image_output"));

    QRect appliedCrop;
    if (cropRect.isValid() || annotateGrid) {
        image = VisualTuningHelpers::applyCropAndGrid(image, cropRect, annotateGrid, 0, &appliedCrop);
        if (image.isNull())
            return errorObject(QStringLiteral("cropRect does not intersect image bounds"),
                               QStringLiteral("INVALID_PARAM"));
    }

    const QString path = AgentToolImage::writeImage(image, QStringLiteral("inspect_port"), format);
    if (path.isEmpty())
        return errorObject(QStringLiteral("Failed to write image"), QStringLiteral("image_write_failed"));
    QJsonObject res{{QStringLiteral("imagePath"), path},
                    {QStringLiteral("width"), image.width()},
                    {QStringLiteral("height"), image.height()},
                    {QStringLiteral("source"), QStringLiteral("module_port")},
                    {QStringLiteral("node"), ref.runtimeName},
                    {QStringLiteral("port"), port},
                    {QStringLiteral("format"), format},
                    {QStringLiteral("bytes"), static_cast<double>(QFileInfo(path).size())}};
    if (annotateGrid)
        res.insert(QStringLiteral("annotatedGrid"), true);
    if (cropRect.isValid() && appliedCrop.isValid()) {
        res.insert(QStringLiteral("appliedCropRect"),
                   QJsonArray{appliedCrop.x(), appliedCrop.y(), appliedCrop.width(), appliedCrop.height()});
    }
    return res;
}

namespace {
// Phase 1（量化 expectation）：规则形状自检——在试跑前拒绝 min>max、非数值/非负整数边界与
// 非法 maxElapsedMs，避免无意义运行。返回空串 = 合法。
QString expectationRuleShapeError(const QJsonObject& expectation) {
    const auto checkBoundsRule = [&expectation](const QString& ruleName, bool integerBounds) -> QString {
        if (!expectation.contains(ruleName))
            return QString();
        const QJsonValue& ruleVal = expectation.value(ruleName);
        if (!ruleVal.isObject())
            return QStringLiteral("%1 must be an object").arg(ruleName);
        const QJsonObject rules = ruleVal.toObject();
        for (auto it = rules.constBegin(); it != rules.constEnd(); ++it) {
            if (!it.value().isObject())
                return QStringLiteral("%1['%2'] must be an object").arg(ruleName, it.key());
            const QJsonObject bounds = it.value().toObject();
            for (const QString& boundKey : {QStringLiteral("min"), QStringLiteral("max")}) {
                if (!bounds.contains(boundKey))
                    continue;
                const QJsonValue& bound = bounds.value(boundKey);
                if (!bound.isDouble())
                    return QStringLiteral("%1['%2']['%3'] must be a number").arg(ruleName, it.key(), boundKey);
                if (integerBounds) {
                    const double d = bound.toDouble();
                    if (d < 0.0 || std::floor(d) != d)
                        return QStringLiteral("%1['%2']['%3'] must be a non-negative integer")
                            .arg(ruleName, it.key(), boundKey);
                }
            }
            if (bounds.contains("min") && bounds.contains("max") &&
                bounds.value("min").toDouble() > bounds.value("max").toDouble())
                return QStringLiteral("%1['%2']: min must not exceed max").arg(ruleName, it.key());
        }
        return QString();
    };
    if (const QString err = checkBoundsRule("numericBounds", false); !err.isEmpty())
        return err;
    if (const QString err = checkBoundsRule("arraySizeBounds", true); !err.isEmpty())
        return err;
    if (expectation.contains("equals") && !expectation.value("equals").isObject())
        return QStringLiteral("equals must be an object");
    if (expectation.contains("maxElapsedMs")) {
        const QJsonValue& limit = expectation.value("maxElapsedMs");
        if (!limit.isDouble() || limit.toDouble() < 0.0)
            return QStringLiteral("maxElapsedMs must be a non-negative number");
    }
    return QString();
}
} // namespace

QJsonObject AgentActor::tuneNodeWithRollback(const QJsonObject& params) {
    Project* project = ProjectManager::instance().currentProject();
    if (!project)
        return QJsonObject{{"success", false}, {"error", "No project opened"}, {"code", "no_project"}};

    // 包装层只做工程级解析：引擎图加载是 tuneNodeAndVerify（ensureEngineLoaded）的职责。
    // 新会话中引擎尚未加载工程图时，resolveNodeRef 会误报 node_not_found。
    ModuleInstance preInst;
    const QString nodeName = params.value(QStringLiteral("nodeName")).toString();
    if (!resolveProjectModule(project, nodeName, &preInst)) {
        return QJsonObject{
            {"success", false}, {"error", QString("Module not found: %1").arg(nodeName)}, {"code", "node_not_found"}};
    }
    const QJsonObject priorRawParams = preInst.params;
    const QString targetInstanceId = preInst.id;

    // expectation 规则自检：非对象类型或非法形状在试跑前拒收（零副作用，不触发无意义运行）
    const QJsonValue expectationVal = params.value(QStringLiteral("expectation"));
    if (!expectationVal.isUndefined() && !expectationVal.isNull() && !expectationVal.isObject())
        return invalidParameter(QStringLiteral("expectation must be an object"), QStringLiteral("expectation"));
    const QJsonObject expectation = expectationVal.toObject();
    if (const QString shapeError = expectationRuleShapeError(expectation); !shapeError.isEmpty())
        return invalidParameter(shapeError, QStringLiteral("expectation"));

    const bool captureComparison = params.value(QStringLiteral("captureComparison")).toBool(false);
    const QJsonObject comparisonTarget = params.value(QStringLiteral("comparisonTarget")).toObject();
    const bool rememberOnSuccess = params.value(QStringLiteral("rememberOnSuccess")).toBool(false);
    if (captureComparison && comparisonTarget.contains(QStringLiteral("cropRect"))) {
        QRect testCrop;
        QString cropErr;
        if (!VisualTuningHelpers::parseCropRect(comparisonTarget.value(QStringLiteral("cropRect")), &testCrop,
                                                &cropErr)) {
            return invalidParameter(cropErr, QStringLiteral("comparisonTarget.cropRect"));
        }
    }

    auto captureForTarget = [this, &nodeName](const QJsonObject& target) -> QImage {
        const QString viewportId = target.value(QStringLiteral("viewportId")).toString().trimmed();
        const QString regionId = target.value(QStringLiteral("regionId")).toString().trimmed();
        const QString port = target.value(QStringLiteral("port")).toString().trimmed();
        const QString projection = target.value(QStringLiteral("projection")).toString().trimmed();
        const bool annotateGrid = target.value(QStringLiteral("annotateGrid")).toBool(false);
        const QJsonValue cropVal = target.value(QStringLiteral("cropRect"));

        auto consumeImageResult = [](const QJsonObject& res) -> QImage {
            const QString p = res.value(QStringLiteral("imagePath")).toString();
            if (p.isEmpty())
                return {};
            QImage loaded(p);
            QFile::remove(p);
            return loaded;
        };

        if (!port.isEmpty() ||
            (viewportId.isEmpty() && regionId.isEmpty() && projection.isEmpty() && !nodeName.isEmpty())) {
            QJsonObject req{{QStringLiteral("nodeName"), target.value(QStringLiteral("nodeName")).toString(nodeName)},
                            {QStringLiteral("port"), port.isEmpty() ? QStringLiteral("image") : port},
                            {QStringLiteral("annotateGrid"), annotateGrid}};
            if (!cropVal.isUndefined() && !cropVal.isNull())
                req.insert(QStringLiteral("cropRect"), cropVal);
            QImage img = consumeImageResult(inspectViewportOrPort(req));
            if (!img.isNull())
                return img;
        }
        QJsonObject capReq{{QStringLiteral("annotateGrid"), annotateGrid}};
        if (!viewportId.isEmpty())
            capReq.insert(QStringLiteral("viewportId"), viewportId);
        if (!regionId.isEmpty())
            capReq.insert(QStringLiteral("regionId"), regionId);
        if (!projection.isEmpty())
            capReq.insert(QStringLiteral("projection"), projection);
        else if (viewportId.isEmpty())
            capReq.insert(QStringLiteral("projection"), QStringLiteral("auto"));
        if (!cropVal.isUndefined() && !cropVal.isNull())
            capReq.insert(QStringLiteral("cropRect"), cropVal);
        return consumeImageResult(captureViewportImage(capReq));
    };

    QImage beforeImage;
    if (captureComparison)
        beforeImage = captureForTarget(comparisonTarget);

    QJsonObject tuneParams = params;
    tuneParams.insert(QStringLiteral("runMode"), QStringLiteral("flow"));
    QJsonObject result = tuneNodeAndVerify(tuneParams);
    if (result.value(QStringLiteral("applied")).toInt() <= 0)
        return result;

    const bool rollbackOnFailure = params.value(QStringLiteral("rollbackOnFailure")).toBool(true);
    const bool requiredSuccess = expectation.value(QStringLiteral("requiredSuccess")).toBool(true);
    const QJsonArray requiredOutputs = expectation.value(QStringLiteral("requiredOutputs")).toArray();

    bool expectationMet =
        !requiredSuccess || (result.value(QStringLiteral("success")).toBool() &&
                             result.value(QStringLiteral("lastStatus")).toString() == QLatin1String("success"));
    QStringList missingOutputs;
    const QJsonObject outputs = result.value(QStringLiteral("outputs")).toObject();
    for (const QJsonValue& req : requiredOutputs) {
        const QString key = req.toString();
        if (!key.isEmpty() && !outputs.contains(key)) {
            expectationMet = false;
            missingOutputs.append(key);
        }
    }
    if (!missingOutputs.isEmpty())
        result.insert(QStringLiteral("missingRequiredOutputs"), QJsonArray::fromStringList(missingOutputs));

    // Phase 1（量化 expectation）：数值边界 / 数组规模 / 精确匹配 / 耗时上限。
    // 缺键或类型不匹配计为失败；结构化原因写入 expectationFailures（key/rule/expected/actual/reason）。
    QJsonArray expectationFailures;
    const auto addFailure = [&expectationFailures](const QString& key, const QString& rule, const QJsonValue& expected,
                                                   const QJsonValue& actual, const QString& reason) {
        expectationFailures.append(
            QJsonObject{{"key", key}, {"rule", rule}, {"expected", expected}, {"actual", actual}, {"reason", reason}});
    };
    const auto boundViolation = [](const QJsonObject& bounds, double value, QString* reason) -> bool {
        if (bounds.contains("min") && value < bounds.value("min").toDouble()) {
            *reason = QStringLiteral("value %1 is below min %2").arg(value).arg(bounds.value("min").toDouble());
            return true;
        }
        if (bounds.contains("max") && value > bounds.value("max").toDouble()) {
            *reason = QStringLiteral("value %1 is above max %2").arg(value).arg(bounds.value("max").toDouble());
            return true;
        }
        return false;
    };
    const QJsonObject numericBounds = expectation.value(QStringLiteral("numericBounds")).toObject();
    for (auto it = numericBounds.constBegin(); it != numericBounds.constEnd(); ++it) {
        const QJsonObject bounds = it.value().toObject();
        if (!outputs.contains(it.key())) {
            expectationMet = false;
            addFailure(it.key(), "numericBounds", it.value(), QJsonValue(), "output key not present");
            continue;
        }
        const QJsonValue& actual = outputs.value(it.key());
        if (!actual.isDouble()) {
            expectationMet = false;
            addFailure(it.key(), "numericBounds", it.value(), actual, "output is not numeric");
            continue;
        }
        QString reason;
        if (boundViolation(bounds, actual.toDouble(), &reason)) {
            expectationMet = false;
            addFailure(it.key(), "numericBounds", bounds, actual, reason);
        }
    }
    const QJsonObject arraySizeBounds = expectation.value(QStringLiteral("arraySizeBounds")).toObject();
    for (auto it = arraySizeBounds.constBegin(); it != arraySizeBounds.constEnd(); ++it) {
        const QJsonObject bounds = it.value().toObject();
        if (!outputs.contains(it.key())) {
            expectationMet = false;
            addFailure(it.key(), "arraySizeBounds", it.value(), QJsonValue(), "output key not present");
            continue;
        }
        const QJsonValue& actual = outputs.value(it.key());
        int size = -1;
        if (actual.isArray()) {
            size = actual.toArray().size();
        } else if (actual.isObject() &&
                   actual.toObject().value(QStringLiteral("type")).toString() == QLatin1String("list")) {
            size = actual.toObject().value(QStringLiteral("count")).toInt(-1);
        }
        if (size < 0) {
            expectationMet = false;
            addFailure(it.key(), "arraySizeBounds", it.value(), actual, "output is not an array/list");
            continue;
        }
        QString reason;
        if (boundViolation(bounds, size, &reason)) {
            expectationMet = false;
            addFailure(it.key(), "arraySizeBounds", bounds, QJsonValue(size), reason);
        }
    }
    const QJsonObject equalsRule = expectation.value(QStringLiteral("equals")).toObject();
    for (auto it = equalsRule.constBegin(); it != equalsRule.constEnd(); ++it) {
        if (!outputs.contains(it.key())) {
            expectationMet = false;
            addFailure(it.key(), "equals", it.value(), QJsonValue(), "output key not present");
            continue;
        }
        if (!(outputs.value(it.key()) == it.value())) {
            expectationMet = false;
            addFailure(it.key(), "equals", it.value(), outputs.value(it.key()), "value mismatch");
        }
    }
    if (expectation.contains(QStringLiteral("maxElapsedMs")) && result.contains(QStringLiteral("elapsedMs"))) {
        const double limit = expectation.value(QStringLiteral("maxElapsedMs")).toDouble();
        const double elapsed = result.value(QStringLiteral("elapsedMs")).toDouble();
        if (elapsed > limit) {
            expectationMet = false;
            addFailure(QStringLiteral("_elapsed"), "maxElapsedMs", QJsonValue(limit), QJsonValue(elapsed),
                       "run exceeded the time budget");
        }
    }
    if (!expectationFailures.isEmpty())
        result.insert(QStringLiteral("expectationFailures"), expectationFailures);
    result.insert(QStringLiteral("expectationMet"), expectationMet);

    const QJsonObject patch = params.value(QStringLiteral("parameters")).toObject();
    // Phase A：在回滚之前抓取试跑后画面并合成 Before/After 并排对比图，确保失败时模型也能看到原因。
    if (captureComparison) {
        const QImage afterImage = captureForTarget(comparisonTarget);
        const bool includeDiff = comparisonTarget.value(QStringLiteral("includeDiff")).toBool(false);
        const QString beforeLabel = QStringLiteral("Before (%1)").arg(preInst.name);
        const QString patchCompact = QString::fromUtf8(QJsonDocument(patch).toJson(QJsonDocument::Compact)).left(60);
        const QString afterLabel =
            QStringLiteral("After %1 | %2")
                .arg(patchCompact, expectationMet ? QStringLiteral("PASS") : QStringLiteral("ROLLBACK"));
        const QImage comp = VisualTuningHelpers::composeBeforeAfterComparison(beforeImage, afterImage, beforeLabel,
                                                                              afterLabel, includeDiff);
        if (!comp.isNull()) {
            const QString compPath = AgentToolImage::writeImage(comp, QStringLiteral("tune_comparison"));
            if (!compPath.isEmpty()) {
                result.insert(QStringLiteral("imagePath"), compPath);
                result.insert(QStringLiteral("comparisonWidth"), comp.width());
                result.insert(QStringLiteral("comparisonHeight"), comp.height());
            }
        }
    }

    const QString bestKey = QStringLiteral("%1:%2").arg(project->id(), targetInstanceId);
    const QString pluginId = preInst.moduleId.isEmpty() ? preInst.name : preInst.moduleId;
    QStringList patchKeys = patch.keys();
    patchKeys.sort();

    if (expectationMet) {
        QJsonObject convergedParams = priorRawParams;
        if (const std::optional<ModuleInstance> updatedInst = project->moduleById(targetInstanceId))
            convergedParams = updatedInst->params;
        else {
            for (auto it = patch.constBegin(); it != patch.constEnd(); ++it)
                convergedParams.insert(it.key(), it.value());
        }
        m_bestTunedParams.insert(bestKey, convergedParams);

        if (rememberOnSuccess) {
            AgentMemoryEntry pref;
            pref.scope = MemoryScope::Project;
            pref.kind = MemoryKind::Preference;
            pref.status = MemoryStatus::Active;
            pref.source = QStringLiteral("visual_tune_converged");
            pref.conflictKey = QStringLiteral("%1:tuned:%2").arg(pluginId, patchKeys.join(QLatin1Char(',')));
            if (!pluginId.isEmpty())
                pref.plugins.append(pluginId);
            pref.tools = QStringList{QStringLiteral("tune_node_with_rollback"), QStringLiteral("set_module_params")};
            const QString patchJson = QString::fromUtf8(QJsonDocument(patch).toJson(QJsonDocument::Compact)).left(200);
            pref.rule = QStringLiteral("模块 %1 视觉调参收敛推荐参数：%2").arg(pluginId, patchJson);
            pref.rationale = QStringLiteral("Verified via tune_node_with_rollback (elapsedMs=%1)")
                                 .arg(result.value(QStringLiteral("elapsedMs")).toDouble(), 0, 'f', 1);
            QString memId;
            const bool saved = AgentMemoryStore::upsertEntry(project, pref, &memId);
            result.insert(QStringLiteral("memoryRecorded"), saved && !memId.isEmpty());
            if (!memId.isEmpty())
                result.insert(QStringLiteral("memoryId"), memId);
        }
    } else if (rollbackOnFailure) {
        QJsonObject restoreValues;
        QJsonArray keysToReset;
        for (auto it = patch.constBegin(); it != patch.constEnd(); ++it) {
            if (priorRawParams.contains(it.key()))
                restoreValues.insert(it.key(), priorRawParams.value(it.key()));
            else
                keysToReset.append(it.key());
        }
        if (!restoreValues.isEmpty())
            setModuleParams(QJsonObject{{QStringLiteral("instanceId"), targetInstanceId},
                                        {QStringLiteral("values"), restoreValues}});
        if (!keysToReset.isEmpty())
            resetModuleParams(
                QJsonObject{{QStringLiteral("instanceId"), targetInstanceId}, {QStringLiteral("keys"), keysToReset}});
        m_engineProjectDirty = true;
        result.insert(QStringLiteral("success"), false);
        result.insert(QStringLiteral("parametersRolledBack"), true);
        result.insert(QStringLiteral("note"),
                      QStringLiteral("Verification failed or violated expectation; prior parameters restored."));
        if (m_bestTunedParams.contains(bestKey))
            result.insert(QStringLiteral("bestKnownParams"), m_bestTunedParams.value(bestKey));

        // Phase 1（自进化失败经验）：调参回滚自动沉淀 FailureLesson 候选记忆
        AgentMemoryEntry lesson;
        lesson.scope = MemoryScope::Project;
        lesson.kind = MemoryKind::FailureLesson;
        lesson.status = MemoryStatus::Candidate;
        lesson.source = QStringLiteral("tune_rollback");
        lesson.conflictKey = QStringLiteral("%1:tune:%2").arg(pluginId, patchKeys.join(QLatin1Char(',')));
        if (!pluginId.isEmpty())
            lesson.plugins.append(pluginId);
        lesson.tools = QStringList{QStringLiteral("tune_node_with_rollback"), QStringLiteral("set_module_params")};
        const QString patchJson = QString::fromUtf8(QJsonDocument(patch).toJson(QJsonDocument::Compact)).left(200);
        const QString failDetail =
            !expectationFailures.isEmpty()
                ? QString::fromUtf8(QJsonDocument(expectationFailures).toJson(QJsonDocument::Compact)).left(300)
                : result.value(QStringLiteral("errorMessage")).toString().left(300);
        lesson.rule = QStringLiteral("模块 %1 避免使用导致回滚的参数组合 %2").arg(pluginId, patchJson);
        lesson.rationale = failDetail.isEmpty() ? QStringLiteral("tune_node_with_rollback verification failed")
                                                : QStringLiteral("Rollback reason: %1").arg(failDetail);
        AgentMemoryStore::upsertEntry(project, lesson);
    }
    return result;
}

QJsonObject AgentActor::analyzeImageRegion(const QJsonObject& params) {
    QRect roi;
    QString rectErr;
    if (!VisualTuningHelpers::parseCropRect(params.value(QStringLiteral("rect")), &roi, &rectErr))
        return errorObject(rectErr, QStringLiteral("invalid_param"));

    const QString viewportId = params.value(QStringLiteral("viewportId")).toString().trimmed();
    const QString nodeName = params.value(QStringLiteral("nodeName")).toString().trimmed();
    const QString port = params.value(QStringLiteral("port")).toString(QStringLiteral("image")).trimmed();
    QString regionId = params.value(QStringLiteral("regionId")).toString().trimmed();
    if (regionId.startsWith(QStringLiteral("region:")))
        regionId = regionId.section(QLatin1Char(':'), 1);

    Project* proj = ProjectManager::instance().currentProject();
    RunEngine& engine = RunEngine::instance();

    // 1) 显式指定 nodeName：按端口读取 2D 图像或 3D 点云
    if (!nodeName.isEmpty()) {
        if (!proj)
            return errorObject(QStringLiteral("No project opened"), QStringLiteral("no_project"));
        if (engine.isBusy())
            return errorObject(QStringLiteral("Flow is running; stop it before analyzing node output"),
                               QStringLiteral("engine_busy"));
        QString loadError;
        if (!ensureEngineLoaded(&loadError))
            return errorObject(loadError, QStringLiteral("engine_load_failed"));
        NodeRef ref;
        if (!resolveNodeRef(proj, nodeName, &ref))
            return errorObject(QString("Module not found: %1").arg(nodeName), QStringLiteral("node_not_found"));

        const PortValueMap ports = engine.nodePortOutputs(ref.runtimeName);
        const QVariant val = ports.value(port);
        if (val.userType() == qMetaTypeId<PointCloudData>()) {
            QJsonObject stats = VisualTuningHelpers::analyzePointCloudStats(val.value<PointCloudData>());
            stats.insert(QStringLiteral("source"), QStringLiteral("module_port"));
            stats.insert(QStringLiteral("node"), ref.runtimeName);
            stats.insert(QStringLiteral("port"), port);
            stats.insert(QStringLiteral("dataType"), QStringLiteral("point_cloud"));
            return stats;
        }
        QImage image;
        if (val.userType() == qMetaTypeId<ImageData>()) {
            const ImageData data = val.value<ImageData>();
            if (data.isValid()) {
                QString pcErr;
                const std::optional<PointCloudData> embeddedCloud = MeasurementData::pointCloud(data, &pcErr);
                if (embeddedCloud.has_value() && !embeddedCloud->isEmpty() && !roi.isValid()) {
                    QJsonObject stats = VisualTuningHelpers::analyzePointCloudStats(*embeddedCloud);
                    stats.insert(QStringLiteral("source"), QStringLiteral("module_port"));
                    stats.insert(QStringLiteral("node"), ref.runtimeName);
                    stats.insert(QStringLiteral("port"), port);
                    stats.insert(QStringLiteral("dataType"), QStringLiteral("point_cloud"));
                    return stats;
                }
                image = data.toQImage();
            }
        }
        if (image.isNull() && port == QLatin1String("image")) {
            const ImageData fallback = engine.moduleOutput(ref.runtimeName);
            if (fallback.isValid())
                image = fallback.toQImage();
        }
        if (image.isNull())
            return errorObject(QString("Port '%1.%2' has no image or point cloud output").arg(ref.runtimeName, port),
                               QStringLiteral("no_image_output"));

        QJsonObject stats = VisualTuningHelpers::analyzeImageRegionStats(image, roi);
        stats.insert(QStringLiteral("source"), QStringLiteral("module_port"));
        stats.insert(QStringLiteral("node"), ref.runtimeName);
        stats.insert(QStringLiteral("port"), port);
        stats.insert(QStringLiteral("dataType"), QStringLiteral("image"));
        return stats;
    }

    // 2) 显式指定 viewportId
    if (!viewportId.isEmpty()) {
        QString providerError;
        QImage img;
        if (m_viewportImageProvider)
            img = m_viewportImageProvider(viewportId, &providerError);
        if (!img.isNull()) {
            QJsonObject stats = VisualTuningHelpers::analyzeImageRegionStats(img, roi);
            stats.insert(QStringLiteral("source"), QStringLiteral("viewport"));
            stats.insert(QStringLiteral("viewportId"), viewportId);
            stats.insert(QStringLiteral("dataType"), QStringLiteral("image"));
            return stats;
        }
        const std::optional<PointCloudData> cloud = findPointCloudSource(proj, engine, regionId);
        if (cloud.has_value()) {
            QJsonObject stats = VisualTuningHelpers::analyzePointCloudStats(*cloud);
            stats.insert(QStringLiteral("source"), QStringLiteral("point_cloud"));
            stats.insert(QStringLiteral("viewportId"), viewportId);
            stats.insert(QStringLiteral("dataType"), QStringLiteral("point_cloud"));
            return stats;
        }
        return errorObject(providerError.isEmpty() ? QString("Viewport '%1' has no displayable content").arg(viewportId)
                                                   : providerError,
                           QStringLiteral("no_image"));
    }

    // 3) 显式指定 regionId
    if (!regionId.isEmpty()) {
        if (proj) {
            for (const ModuleInstance& instance : proj->modules()) {
                QString runtimeKey;
                if (engine.getModule(instance.name))
                    runtimeKey = instance.name;
                else if (engine.getModule(instance.id))
                    runtimeKey = instance.id;
                else
                    continue;
                const QVariant val = engine.nodePortOutputs(runtimeKey).value(QStringLiteral("region:") + regionId);
                if (val.userType() == qMetaTypeId<PointCloudData>()) {
                    QJsonObject stats = VisualTuningHelpers::analyzePointCloudStats(val.value<PointCloudData>());
                    stats.insert(QStringLiteral("source"), QStringLiteral("region_output"));
                    stats.insert(QStringLiteral("regionId"), regionId);
                    stats.insert(QStringLiteral("dataType"), QStringLiteral("point_cloud"));
                    return stats;
                }
                if (val.userType() == qMetaTypeId<ImageData>()) {
                    const ImageData data = val.value<ImageData>();
                    if (data.isValid()) {
                        QJsonObject stats = VisualTuningHelpers::analyzeImageRegionStats(data.toQImage(), roi);
                        stats.insert(QStringLiteral("source"), QStringLiteral("region_output"));
                        stats.insert(QStringLiteral("regionId"), regionId);
                        stats.insert(QStringLiteral("dataType"), QStringLiteral("image"));
                        return stats;
                    }
                }
            }
        }
        const std::optional<PointCloudData> cloud = findPointCloudSource(proj, engine, regionId);
        if (cloud.has_value()) {
            QJsonObject stats = VisualTuningHelpers::analyzePointCloudStats(*cloud);
            stats.insert(QStringLiteral("source"), QStringLiteral("region_output"));
            stats.insert(QStringLiteral("regionId"), regionId);
            stats.insert(QStringLiteral("dataType"), QStringLiteral("point_cloud"));
            return stats;
        }
        return errorObject(QString("Region '%1' produced no image or point cloud output").arg(regionId),
                           QStringLiteral("region_not_resolved"));
    }

    // 4) 缺省回退：主视口 → 流程最新输出 → 点云源
    QString providerError;
    if (m_viewportImageProvider) {
        const QImage img = m_viewportImageProvider(QString(), &providerError);
        if (!img.isNull()) {
            QJsonObject stats = VisualTuningHelpers::analyzeImageRegionStats(img, roi);
            stats.insert(QStringLiteral("source"), QStringLiteral("viewport"));
            stats.insert(QStringLiteral("dataType"), QStringLiteral("image"));
            return stats;
        }
    }
    const ImageData last = engine.lastOutput();
    if (last.isValid()) {
        QJsonObject stats = VisualTuningHelpers::analyzeImageRegionStats(last.toQImage(), roi);
        stats.insert(QStringLiteral("source"), QStringLiteral("last_output"));
        stats.insert(QStringLiteral("dataType"), QStringLiteral("image"));
        return stats;
    }
    const std::optional<PointCloudData> cloud = findPointCloudSource(proj, engine, QString());
    if (cloud.has_value()) {
        QJsonObject stats = VisualTuningHelpers::analyzePointCloudStats(*cloud);
        stats.insert(QStringLiteral("source"), QStringLiteral("point_cloud"));
        stats.insert(QStringLiteral("dataType"), QStringLiteral("point_cloud"));
        return stats;
    }
    return errorObject(QStringLiteral("No image or point cloud available to analyze"), QStringLiteral("no_image"));
}

QJsonObject AgentActor::previewParameterSweep(const QJsonObject& params) {
    Project* project = ProjectManager::instance().currentProject();
    if (!project)
        return QJsonObject{{"success", false}, {"error", "No project opened"}, {"code", "no_project"}};

    const QString nodeName = params.value(QStringLiteral("nodeName")).toString().trimmed();
    const QString paramKey = params.value(QStringLiteral("paramKey")).toString().trimmed();
    if (nodeName.isEmpty())
        return invalidParameter(QStringLiteral("nodeName must be non-empty"), QStringLiteral("nodeName"));
    if (paramKey.isEmpty())
        return invalidParameter(QStringLiteral("paramKey must be non-empty"), QStringLiteral("paramKey"));

    const QJsonValue valuesVal = params.value(QStringLiteral("values"));
    if (!valuesVal.isArray())
        return invalidParameter(QStringLiteral("values must be an array of 2..6 candidate values"),
                                QStringLiteral("values"));
    const QJsonArray values = valuesVal.toArray();
    if (values.size() < 2 || values.size() > 6)
        return invalidParameter(QStringLiteral("values must contain between 2 and 6 items"), QStringLiteral("values"));

    const QJsonObject captureTarget = params.value(QStringLiteral("captureTarget")).toObject();
    if (captureTarget.contains(QStringLiteral("cropRect"))) {
        QRect testCrop;
        QString cropErr;
        if (!VisualTuningHelpers::parseCropRect(captureTarget.value(QStringLiteral("cropRect")), &testCrop, &cropErr))
            return invalidParameter(cropErr, QStringLiteral("captureTarget.cropRect"));
    }

    ModuleInstance preInst;
    if (!resolveProjectModule(project, nodeName, &preInst)) {
        return QJsonObject{
            {"success", false}, {"error", QString("Module not found: %1").arg(nodeName)}, {"code", "node_not_found"}};
    }
    const QJsonObject priorRawParams = preInst.params;
    const QString targetInstanceId = preInst.id;
    const int timeoutMs = qBound(1000, params.value(QStringLiteral("timeoutMs")).toInt(30000), 120000);

    // 无论任一候选成功或失败，退出函数前均强制还原原参数。
    struct PriorParamGuard {
        AgentActor* actor;
        QString instanceId;
        QString key;
        bool hadPrior;
        QJsonValue priorValue;
        ~PriorParamGuard() {
            if (hadPrior) {
                actor->setModuleParams(QJsonObject{{QStringLiteral("instanceId"), instanceId},
                                                   {QStringLiteral("values"), QJsonObject{{key, priorValue}}}});
            } else {
                actor->resetModuleParams(
                    QJsonObject{{QStringLiteral("instanceId"), instanceId}, {QStringLiteral("keys"), QJsonArray{key}}});
            }
            actor->m_engineProjectDirty = true;
        }
    };

    auto captureForSweep = [this, &nodeName, &captureTarget]() -> QImage {
        const QString viewportId = captureTarget.value(QStringLiteral("viewportId")).toString().trimmed();
        const QString regionId = captureTarget.value(QStringLiteral("regionId")).toString().trimmed();
        const QString port = captureTarget.value(QStringLiteral("port")).toString().trimmed();
        const QString projection = captureTarget.value(QStringLiteral("projection")).toString().trimmed();
        const bool annotateGrid = captureTarget.value(QStringLiteral("annotateGrid")).toBool(false);
        const QJsonValue cropVal = captureTarget.value(QStringLiteral("cropRect"));

        auto consumeImage = [](const QJsonObject& res) -> QImage {
            const QString p = res.value(QStringLiteral("imagePath")).toString();
            if (p.isEmpty())
                return {};
            QImage loaded(p);
            QFile::remove(p);
            return loaded;
        };

        if (!port.isEmpty() || (viewportId.isEmpty() && regionId.isEmpty() && projection.isEmpty())) {
            QJsonObject req{
                {QStringLiteral("nodeName"), captureTarget.value(QStringLiteral("nodeName")).toString(nodeName)},
                {QStringLiteral("port"), port.isEmpty() ? QStringLiteral("image") : port},
                {QStringLiteral("annotateGrid"), annotateGrid}};
            if (!cropVal.isUndefined() && !cropVal.isNull())
                req.insert(QStringLiteral("cropRect"), cropVal);
            QImage img = consumeImage(inspectViewportOrPort(req));
            if (!img.isNull())
                return img;
        }
        QJsonObject capReq{{QStringLiteral("annotateGrid"), annotateGrid}};
        if (!viewportId.isEmpty())
            capReq.insert(QStringLiteral("viewportId"), viewportId);
        if (!regionId.isEmpty())
            capReq.insert(QStringLiteral("regionId"), regionId);
        if (!projection.isEmpty())
            capReq.insert(QStringLiteral("projection"), projection);
        else if (viewportId.isEmpty())
            capReq.insert(QStringLiteral("projection"), QStringLiteral("auto"));
        if (!cropVal.isUndefined() && !cropVal.isNull())
            capReq.insert(QStringLiteral("cropRect"), cropVal);
        return consumeImage(captureViewportImage(capReq));
    };

    QList<VisualTuningHelpers::SweepCell> cells;
    QJsonArray candidatesArray;
    {
        PriorParamGuard guard{this, targetInstanceId, paramKey, priorRawParams.contains(paramKey),
                              priorRawParams.value(paramKey)};
        for (int i = 0; i < values.size(); ++i) {
            const QJsonValue& candidateVal = values.at(i);
            const QString valStr = formatCompactJsonValue(candidateVal);
            QJsonObject trialParams{{QStringLiteral("nodeName"), nodeName},
                                    {QStringLiteral("parameters"), QJsonObject{{paramKey, candidateVal}}},
                                    {QStringLiteral("runMode"), QStringLiteral("flow")},
                                    {QStringLiteral("timeoutMs"), timeoutMs}};
            const QJsonObject runRes = tuneNodeAndVerify(trialParams);
            const int applied = runRes.value(QStringLiteral("applied")).toInt();
            const bool ok = applied > 0 && runRes.value(QStringLiteral("success")).toBool() &&
                            runRes.value(QStringLiteral("lastStatus")).toString() == QLatin1String("success");

            QStringList metricParts;
            metricParts.append(ok ? QStringLiteral("OK") : QStringLiteral("FAIL"));
            if (runRes.contains(QStringLiteral("elapsedMs")))
                metricParts.append(
                    QStringLiteral("%1ms").arg(runRes.value(QStringLiteral("elapsedMs")).toDouble(), 0, 'f', 0));
            const QJsonObject outputs = runRes.value(QStringLiteral("outputs")).toObject();
            int scalarShown = 0;
            for (auto it = outputs.constBegin(); it != outputs.constEnd() && scalarShown < 2; ++it) {
                if (it.value().isDouble() || it.value().isBool()) {
                    metricParts.append(QStringLiteral("%1=%2").arg(it.key(), formatCompactJsonValue(it.value())));
                    ++scalarShown;
                }
            }

            const QImage img = captureForSweep();
            VisualTuningHelpers::SweepCell cell;
            cell.label = QStringLiteral("%1=%2").arg(paramKey, valStr);
            cell.metricsText = metricParts.join(QStringLiteral(" | "));
            cell.image = img;
            cell.ok = ok;
            cells.append(cell);

            QJsonObject candObj{{QStringLiteral("index"), i},
                                {QStringLiteral("value"), candidateVal},
                                {QStringLiteral("success"), ok},
                                {QStringLiteral("applied"), applied},
                                {QStringLiteral("lastStatus"), runRes.value(QStringLiteral("lastStatus"))},
                                {QStringLiteral("outputs"), outputs}};
            if (runRes.contains(QStringLiteral("elapsedMs")))
                candObj.insert(QStringLiteral("elapsedMs"), runRes.value(QStringLiteral("elapsedMs")));
            if (runRes.contains(QStringLiteral("error")))
                candObj.insert(QStringLiteral("error"), runRes.value(QStringLiteral("error")));
            candidatesArray.append(candObj);
        }
    }

    QJsonObject result{{QStringLiteral("success"), true},
                       {QStringLiteral("node"), preInst.name},
                       {QStringLiteral("instanceId"), targetInstanceId},
                       {QStringLiteral("paramKey"), paramKey},
                       {QStringLiteral("candidates"), candidatesArray},
                       {QStringLiteral("parametersRestored"), true}};

    const QImage sheet = VisualTuningHelpers::composeParameterSweepSheet(
        cells, QStringLiteral("Sweep %1.%2 (%3 candidates)").arg(preInst.name, paramKey).arg(values.size()));
    if (!sheet.isNull()) {
        const QString sheetPath = AgentToolImage::writeImage(sheet, QStringLiteral("parameter_sweep"));
        if (!sheetPath.isEmpty()) {
            result.insert(QStringLiteral("imagePath"), sheetPath);
            result.insert(QStringLiteral("width"), sheet.width());
            result.insert(QStringLiteral("height"), sheet.height());
            result.insert(QStringLiteral("bytes"), static_cast<double>(QFileInfo(sheetPath).size()));
        }
    }
    return result;
}

QJsonObject AgentActor::searchMemory(const QJsonObject& params) {
    const QString query = params.value(QStringLiteral("query")).toString().trimmed();
    const QString scopeText = params.value(QStringLiteral("scope")).toString(QStringLiteral("all")).trimmed().toLower();
    std::optional<MemoryScope> scopeFilter;
    if (!scopeText.isEmpty() && scopeText != QLatin1String("all")) {
        if (scopeText != QLatin1String("project") && scopeText != QLatin1String("domain") &&
            scopeText != QLatin1String("user")) {
            return invalidParameter(QStringLiteral("scope must be all | project | domain | user"),
                                    QStringLiteral("scope"));
        }
        scopeFilter = scopeFromString(scopeText);
    }
    const int limit = qBound(1, params.value(QStringLiteral("limit")).toInt(8), 30);
    Project* project = ProjectManager::instance().currentProject();
    QStringList activePlugins;
    if (project) {
        for (const ModuleInstance& m : project->modules()) {
            if (!m.moduleId.isEmpty() && !activePlugins.contains(m.moduleId))
                activePlugins.append(m.moduleId);
        }
    }
    const QList<AgentMemoryEntry> matched = AgentMemoryStore::searchEntries(
        project, query, query.isEmpty() ? QStringList{} : activePlugins, limit, scopeFilter);
    QJsonArray arr;
    for (const AgentMemoryEntry& entry : matched)
        arr.append(entry.toJson());
    return QJsonObject{{QStringLiteral("status"), QStringLiteral("ok")},
                       {QStringLiteral("total"), arr.size()},
                       {QStringLiteral("entries"), arr}};
}

QJsonObject AgentActor::rememberRule(const QJsonObject& params) {
    const QString rule = params.value(QStringLiteral("rule")).toString().trimmed();
    if (rule.isEmpty())
        return invalidParameter(QStringLiteral("rule must be a non-empty string"), QStringLiteral("rule"));
    const QString scopeText =
        params.value(QStringLiteral("scope")).toString(QStringLiteral("project")).trimmed().toLower();
    if (scopeText != QLatin1String("project") && scopeText != QLatin1String("domain") &&
        scopeText != QLatin1String("user")) {
        return invalidParameter(QStringLiteral("scope must be project | domain | user"), QStringLiteral("scope"));
    }
    const MemoryScope scope = scopeFromString(scopeText);
    Project* project = ProjectManager::instance().currentProject();
    if (scope == MemoryScope::Project && !project)
        return errorObject(QStringLiteral("No project opened for project-scoped memory"), QStringLiteral("no_project"));

    const QString kindText =
        params.value(QStringLiteral("kind")).toString(QStringLiteral("preference")).trimmed().toLower();
    if (kindText != QLatin1String("correction") && kindText != QLatin1String("preference") &&
        kindText != QLatin1String("failure_lesson") && kindText != QLatin1String("workflow_recipe")) {
        return invalidParameter(QStringLiteral("invalid memory kind"), QStringLiteral("kind"));
    }

    AgentMemoryEntry entry;
    entry.scope = scope;
    entry.kind = kindFromString(kindText);
    entry.status = params.value(QStringLiteral("pinned")).toBool(false) ? MemoryStatus::Pinned : MemoryStatus::Active;
    entry.source = QStringLiteral("explicit");
    entry.rule = rule;
    entry.rationale = params.value(QStringLiteral("rationale")).toString().trimmed();
    entry.conflictKey = params.value(QStringLiteral("conflictKey")).toString().trimmed();
    for (const QJsonValue& v : params.value(QStringLiteral("plugins")).toArray()) {
        if (!v.toString().trimmed().isEmpty())
            entry.plugins.append(v.toString().trimmed());
    }
    for (const QJsonValue& v : params.value(QStringLiteral("keywords")).toArray()) {
        if (!v.toString().trimmed().isEmpty())
            entry.keywords.append(v.toString().trimmed());
    }

    QString outId;
    if (!AgentMemoryStore::upsertEntry(project, entry, &outId))
        return errorObject(QStringLiteral("Failed to persist memory entry"), QStringLiteral("memory_write_failed"));
    return QJsonObject{{QStringLiteral("status"), QStringLiteral("remembered")},
                       {QStringLiteral("id"), outId},
                       {QStringLiteral("scope"), scopeToString(scope)},
                       {QStringLiteral("kind"), kindToString(entry.kind)},
                       {QStringLiteral("memoryStatus"), statusToString(entry.status)}};
}

QJsonObject AgentActor::forgetMemory(const QJsonObject& params) {
    const QString id = params.value(QStringLiteral("id")).toString().trimmed();
    if (id.isEmpty())
        return invalidParameter(QStringLiteral("id must be non-empty"), QStringLiteral("id"));
    const QString scopeText = params.value(QStringLiteral("scope")).toString(QStringLiteral("all")).trimmed().toLower();
    std::optional<MemoryScope> scopeHint;
    if (!scopeText.isEmpty() && scopeText != QLatin1String("all"))
        scopeHint = scopeFromString(scopeText);
    if (!AgentMemoryStore::removeEntry(ProjectManager::instance().currentProject(), id, scopeHint))
        return errorObject(QStringLiteral("Memory entry not found: %1").arg(id), QStringLiteral("not_found"));
    return QJsonObject{{QStringLiteral("status"), QStringLiteral("forgotten")}, {QStringLiteral("id"), id}};
}

QJsonObject AgentActor::promoteMemory(const QJsonObject& params) {
    const QString id = params.value(QStringLiteral("id")).toString().trimmed();
    if (id.isEmpty())
        return invalidParameter(QStringLiteral("id must be non-empty"), QStringLiteral("id"));
    const QString targetStatus = params.value(QStringLiteral("status")).toString().trimmed().toLower();
    if (targetStatus != QLatin1String("active") && targetStatus != QLatin1String("pinned") &&
        targetStatus != QLatin1String("disabled")) {
        return invalidParameter(QStringLiteral("status must be active | pinned | disabled"), QStringLiteral("status"));
    }
    const QString scopeText = params.value(QStringLiteral("scope")).toString(QStringLiteral("all")).trimmed().toLower();
    std::optional<MemoryScope> scopeHint;
    if (!scopeText.isEmpty() && scopeText != QLatin1String("all"))
        scopeHint = scopeFromString(scopeText);
    if (!AgentMemoryStore::setEntryStatus(ProjectManager::instance().currentProject(), id,
                                          statusFromString(targetStatus), scopeHint)) {
        return errorObject(QStringLiteral("Memory entry not found: %1").arg(id), QStringLiteral("not_found"));
    }
    return QJsonObject{{QStringLiteral("status"), QStringLiteral("updated")},
                       {QStringLiteral("id"), id},
                       {QStringLiteral("memoryStatus"), targetStatus}};
}

} // namespace DeepLux
