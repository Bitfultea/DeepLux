#include "PlyLoader.h"

#include <QRegularExpression>
#include <QSet>
#include <QtEndian>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace DeepLux {
namespace {

using ScalarType = PlyLoader::Property::ScalarType;

enum class FieldRole : uint8_t { Skip, X, Y, Z, NX, NY, NZ, R, G, B };

struct VertexField {
    FieldRole role = FieldRole::Skip;
    ScalarType type = ScalarType::Float32;
    bool isFloat = true;
    size_t byteOffset = 0;
};

struct VertexLayout {
    std::vector<VertexField> fields;
    size_t stride = 0;
    bool hasNormal = false;
    bool hasColor = false;
};

bool isInteger(ScalarType type) {
    return type == ScalarType::UInt8 || type == ScalarType::Int32;
}

size_t scalarSize(ScalarType type) {
    switch (type) {
    case ScalarType::Float32:
    case ScalarType::Int32:
        return 4;
    case ScalarType::Float64:
        return 8;
    case ScalarType::UInt8:
        return 1;
    }
    return 0;
}

bool parseScalarType(const QString& token, ScalarType& type) {
    if (token == QLatin1String("float") || token == QLatin1String("float32"))
        type = ScalarType::Float32;
    else if (token == QLatin1String("double") || token == QLatin1String("float64"))
        type = ScalarType::Float64;
    else if (token == QLatin1String("uchar") || token == QLatin1String("uint8"))
        type = ScalarType::UInt8;
    else if (token == QLatin1String("int") || token == QLatin1String("int32"))
        type = ScalarType::Int32;
    else
        return false;
    return true;
}

VertexLayout buildVertexLayout(const QList<PlyLoader::Property>& properties) {
    VertexLayout layout;
    layout.fields.reserve(static_cast<size_t>(properties.size()));
    for (const PlyLoader::Property& prop : properties) {
        VertexField field;
        field.type = prop.type;
        field.isFloat = prop.isFloat();
        field.byteOffset = layout.stride;

        const QString name = prop.name.toLower();
        if (name == QLatin1String("x")) {
            field.role = FieldRole::X;
        } else if (name == QLatin1String("y")) {
            field.role = FieldRole::Y;
        } else if (name == QLatin1String("z")) {
            field.role = FieldRole::Z;
        } else if (name == QLatin1String("nx")) {
            field.role = FieldRole::NX;
            layout.hasNormal = true;
        } else if (name == QLatin1String("ny")) {
            field.role = FieldRole::NY;
            layout.hasNormal = true;
        } else if (name == QLatin1String("nz")) {
            field.role = FieldRole::NZ;
            layout.hasNormal = true;
        } else if (name == QLatin1String("red") || name == QLatin1String("r")) {
            field.role = FieldRole::R;
            layout.hasColor = true;
        } else if (name == QLatin1String("green") || name == QLatin1String("g")) {
            field.role = FieldRole::G;
            layout.hasColor = true;
        } else if (name == QLatin1String("blue") || name == QLatin1String("b")) {
            field.role = FieldRole::B;
            layout.hasColor = true;
        }

        layout.stride += scalarSize(prop.type);
        layout.fields.push_back(field);
    }
    return layout;
}

inline void applyFieldValue(const VertexField& field, double value, Eigen::Vector3d& point, Eigen::Vector3d& normal,
                            Eigen::Vector3d& color) {
    switch (field.role) {
    case FieldRole::X:
        point.x() = value;
        break;
    case FieldRole::Y:
        point.y() = value;
        break;
    case FieldRole::Z:
        point.z() = value;
        break;
    case FieldRole::NX:
        normal.x() = value;
        break;
    case FieldRole::NY:
        normal.y() = value;
        break;
    case FieldRole::NZ:
        normal.z() = value;
        break;
    case FieldRole::R:
        color.x() = field.isFloat ? value : value * (1.0 / 255.0);
        break;
    case FieldRole::G:
        color.y() = field.isFloat ? value : value * (1.0 / 255.0);
        break;
    case FieldRole::B:
        color.z() = field.isFloat ? value : value * (1.0 / 255.0);
        break;
    case FieldRole::Skip:
        break;
    }
}

inline bool isAsciiWhitespace(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\v' || ch == '\f';
}

bool parseAsciiScalarFast(const char* begin, const char* end, ScalarType type, double& value) {
    if (begin >= end)
        return false;
    if (*begin == '+') {
        ++begin;
        if (begin >= end || *begin == '+' || *begin == '-')
            return false;
    }

    switch (type) {
    case ScalarType::Float32:
    case ScalarType::Float64: {
        double parsed = 0.0;
        const auto res = std::from_chars(begin, end, parsed);
        if (res.ec != std::errc{} || res.ptr != end || !std::isfinite(parsed))
            return false;
        if (type == ScalarType::Float32) {
            if (std::abs(parsed) > std::numeric_limits<float>::max())
                return false;
            parsed = static_cast<float>(parsed);
        }
        value = parsed;
        return std::isfinite(value);
    }
    case ScalarType::UInt8: {
        if (*begin == '-')
            return false;
        unsigned int parsed = 0;
        const auto res = std::from_chars(begin, end, parsed);
        if (res.ec != std::errc{} || res.ptr != end || parsed > 255u)
            return false;
        value = static_cast<double>(parsed);
        return true;
    }
    case ScalarType::Int32: {
        qint32 parsed = 0;
        const auto res = std::from_chars(begin, end, parsed);
        if (res.ec != std::errc{} || res.ptr != end)
            return false;
        value = static_cast<double>(parsed);
        return true;
    }
    }
    return false;
}

inline bool nextToken(const char*& p, const char* end, const char*& tokBegin, const char*& tokEnd) {
    while (p < end && isAsciiWhitespace(*p))
        ++p;
    if (p >= end)
        return false;
    tokBegin = p;
    while (p < end && !isAsciiWhitespace(*p))
        ++p;
    tokEnd = p;
    return true;
}

class AsciiLineReader {
public:
    explicit AsciiLineReader(QFile& file) : m_file(file) {}

    std::optional<std::string_view> nextNonEmptyLine() {
        while (true) {
            const size_t newlinePos = m_buffer.find('\n', m_cursor);
            if (newlinePos != std::string::npos) {
                const size_t lineStart = m_cursor;
                m_cursor = newlinePos + 1;
                const auto trimmed = trimView(m_buffer.data() + lineStart, newlinePos - lineStart);
                if (!trimmed.empty())
                    return trimmed;
                continue;
            }

            if (m_cursor > 0 && (m_cursor >= m_buffer.size() / 2 || m_eof)) {
                m_buffer.erase(0, m_cursor);
                m_cursor = 0;
            }

            if (!m_eof) {
                const size_t prevSize = m_buffer.size();
                constexpr size_t kChunkBytes = 256 * 1024;
                m_buffer.resize(prevSize + kChunkBytes);
                const qint64 bytesRead = m_file.read(m_buffer.data() + prevSize, static_cast<qint64>(kChunkBytes));
                if (bytesRead > 0) {
                    m_buffer.resize(prevSize + static_cast<size_t>(bytesRead));
                    continue;
                }
                m_buffer.resize(prevSize);
                m_eof = true;
            }

            if (m_cursor < m_buffer.size()) {
                const size_t lineStart = m_cursor;
                const size_t lineLen = m_buffer.size() - m_cursor;
                m_cursor = m_buffer.size();
                const auto trimmed = trimView(m_buffer.data() + lineStart, lineLen);
                if (!trimmed.empty())
                    return trimmed;
            }
            return std::nullopt;
        }
    }

private:
    static std::string_view trimView(const char* data, size_t len) {
        size_t start = 0;
        while (start < len && isAsciiWhitespace(data[start]))
            ++start;
        while (len > start && isAsciiWhitespace(data[len - 1]))
            --len;
        return std::string_view(data + start, len - start);
    }

    QFile& m_file;
    std::string m_buffer;
    size_t m_cursor = 0;
    bool m_eof = false;
};

bool validateAsciiOtherRecordFast(std::string_view line, const QList<PlyLoader::Property>& properties) {
    const char* p = line.data();
    const char* const end = p + line.size();
    const char* tokBegin = nullptr;
    const char* tokEnd = nullptr;

    for (const PlyLoader::Property& property : properties) {
        double value = 0.0;
        if (!nextToken(p, end, tokBegin, tokEnd) || !parseAsciiScalarFast(tokBegin, tokEnd, property.type, value))
            return false;
        if (property.isList) {
            if (!isInteger(property.type) || value < 0.0 ||
                value > static_cast<double>(std::numeric_limits<int>::max()))
                return false;
            const int itemCount = static_cast<int>(value);
            for (int i = 0; i < itemCount; ++i) {
                if (!nextToken(p, end, tokBegin, tokEnd) ||
                    !parseAsciiScalarFast(tokBegin, tokEnd, property.itemType, value))
                    return false;
            }
        }
    }
    return !nextToken(p, end, tokBegin, tokEnd);
}

inline bool decodeBinaryScalar(const char* ptr, ScalarType type, double& value) {
    switch (type) {
    case ScalarType::Float32: {
        quint32 raw = 0;
        std::memcpy(&raw, ptr, sizeof(raw));
        raw = qFromLittleEndian(raw);
        float parsed = 0.0f;
        std::memcpy(&parsed, &raw, sizeof(parsed));
        value = static_cast<double>(parsed);
        break;
    }
    case ScalarType::Float64: {
        quint64 raw = 0;
        std::memcpy(&raw, ptr, sizeof(raw));
        raw = qFromLittleEndian(raw);
        double parsed = 0.0;
        std::memcpy(&parsed, &raw, sizeof(parsed));
        value = parsed;
        break;
    }
    case ScalarType::UInt8: {
        value = static_cast<double>(static_cast<quint8>(*ptr));
        break;
    }
    case ScalarType::Int32: {
        qint32 raw = 0;
        std::memcpy(&raw, ptr, sizeof(raw));
        value = static_cast<double>(qFromLittleEndian(raw));
        break;
    }
    }
    return std::isfinite(value);
}

class BinaryChunkReader {
public:
    BinaryChunkReader(QFile& file, qint64 dataStart)
        : m_file(file), m_unreadFileBytes(std::max<qint64>(0, file.size() - dataStart)), m_buffer(256 * 1024) {}

    qint64 remaining() const {
        return static_cast<qint64>(m_len - m_pos) + m_unreadFileBytes;
    }

    bool readExact(char* dst, size_t bytes) {
        if (static_cast<qint64>(bytes) > remaining())
            return false;

        while (bytes > 0) {
            if (m_pos == m_len) {
                if (bytes >= m_buffer.size()) {
                    const qint64 readNow = m_file.read(dst, static_cast<qint64>(bytes));
                    if (readNow <= 0)
                        return false;
                    m_unreadFileBytes -= readNow;
                    dst += readNow;
                    bytes -= static_cast<size_t>(readNow);
                    continue;
                }
                const qint64 toRead = std::min<qint64>(static_cast<qint64>(m_buffer.size()), m_unreadFileBytes);
                const qint64 readNow = m_file.read(m_buffer.data(), toRead);
                if (readNow <= 0)
                    return false;
                m_unreadFileBytes -= readNow;
                m_pos = 0;
                m_len = static_cast<size_t>(readNow);
            }

            const size_t copyBytes = std::min(bytes, m_len - m_pos);
            std::memcpy(dst, m_buffer.data() + m_pos, copyBytes);
            dst += copyBytes;
            m_pos += copyBytes;
            bytes -= copyBytes;
        }
        return true;
    }

    bool readScalar(ScalarType type, double& value) {
        char raw[8]{};
        const size_t bytes = scalarSize(type);
        if (bytes == 0 || !readExact(raw, bytes))
            return false;
        return decodeBinaryScalar(raw, type, value);
    }

private:
    QFile& m_file;
    qint64 m_unreadFileBytes = 0;
    std::vector<char> m_buffer;
    size_t m_pos = 0;
    size_t m_len = 0;
};

bool readBinaryOtherRecordFast(BinaryChunkReader& reader, const QList<PlyLoader::Property>& properties) {
    for (const PlyLoader::Property& property : properties) {
        double value = 0.0;
        if (!reader.readScalar(property.type, value))
            return false;
        if (property.isList) {
            if (!isInteger(property.type) || value < 0.0 ||
                value > static_cast<double>(std::numeric_limits<int>::max()))
                return false;
            const size_t itemBytes = scalarSize(property.itemType);
            const qint64 remainingBytes = reader.remaining();
            if (itemBytes == 0 || value > static_cast<double>(remainingBytes / static_cast<qint64>(itemBytes)))
                return false;
            const int itemCount = static_cast<int>(value);
            for (int i = 0; i < itemCount; ++i) {
                if (!reader.readScalar(property.itemType, value))
                    return false;
            }
        }
    }
    return true;
}

} // namespace

bool PlyLoader::load(const QString& filePath, PointCloudData& outData, QString& errorMsg) {
    outData.clear();
    errorMsg.clear();

    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        errorMsg = QString("Cannot open PLY file: %1").arg(filePath);
        return false;
    }

    QTextStream stream(&file);
    if (stream.readLine().trimmed() != QLatin1String("ply")) {
        errorMsg = QStringLiteral("Not a valid PLY file (missing 'ply' header)");
        return false;
    }

    QList<Element> elements;
    bool isBinary = false;
    if (!parseHeader(stream, elements, isBinary, errorMsg))
        return false;

    const qint64 dataStart = stream.pos();
    if (dataStart < 0) {
        errorMsg = QStringLiteral("Cannot locate PLY vertex data");
        return false;
    }

    const bool ok = isBinary ? parseBinary(file, dataStart, elements, outData, errorMsg)
                             : parseAscii(file, dataStart, elements, outData, errorMsg);
    if (!ok)
        outData.clear();
    return ok;
}

bool PlyLoader::parseHeader(QTextStream& stream, QList<Element>& elements, bool& isBinary, QString& errorMsg) {
    static const QRegularExpression wsRegex(QStringLiteral("\\s+"));
    bool sawFormat = false;
    bool sawEndHeader = false;
    QSet<QString> elementNames;
    QSet<QString> propertyNames;
    while (!stream.atEnd()) {
        const QString line = stream.readLine().trimmed();
        if (line == QLatin1String("end_header")) {
            sawEndHeader = true;
            break;
        }
        if (line.startsWith(QLatin1String("comment ")) || line.startsWith(QLatin1String("obj_info ")) || line.isEmpty())
            continue;
        if (line.startsWith(QLatin1String("format "))) {
            const QStringList parts = line.split(wsRegex, Qt::SkipEmptyParts);
            if (parts.size() != 3 || parts[2] != QLatin1String("1.0") || sawFormat || !elements.isEmpty()) {
                errorMsg = QStringLiteral("Unsupported or malformed PLY format declaration");
                return false;
            }
            if (parts[1] == QLatin1String("ascii"))
                isBinary = false;
            else if (parts[1] == QLatin1String("binary_little_endian"))
                isBinary = true;
            else {
                errorMsg = QStringLiteral("Only ASCII and little-endian binary PLY are supported");
                return false;
            }
            sawFormat = true;
            continue;
        }
        if (line.startsWith(QLatin1String("element "))) {
            const QStringList parts = line.split(wsRegex, Qt::SkipEmptyParts);
            bool ok = false;
            const int count = parts.size() == 3 ? parts[2].toInt(&ok) : -1;
            const QString name = parts.value(1);
            if (parts.size() != 3 || !ok || count < 0 || elementNames.contains(name)) {
                errorMsg = QStringLiteral("Malformed or duplicate PLY element declaration");
                return false;
            }
            if (elements.isEmpty() && name != QLatin1String("vertex")) {
                errorMsg = QStringLiteral("PLY vertex element must be first");
                return false;
            }
            if (name == QLatin1String("vertex") && (count <= 0 || !elements.isEmpty())) {
                errorMsg = QStringLiteral("PLY vertex element must be first and have a positive count");
                return false;
            }
            elements.append(Element{name, count, {}});
            elementNames.insert(name);
            propertyNames.clear();
            continue;
        }
        if (line.startsWith(QLatin1String("property "))) {
            if (elements.isEmpty()) {
                errorMsg = QStringLiteral("PLY property appears before an element declaration");
                return false;
            }
            const QStringList parts = line.split(wsRegex, Qt::SkipEmptyParts);
            Property property;
            if (elements.last().name == QLatin1String("vertex")) {
                if (parts.size() != 3 || !parseScalarType(parts[1], property.type)) {
                    errorMsg = QStringLiteral("Unsupported or malformed PLY vertex property");
                    return false;
                }
                property.name = parts[2];
            } else if (parts.size() == 3 && parseScalarType(parts[1], property.type)) {
                property.name = parts[2];
            } else if (parts.size() == 5 && parts[1] == QLatin1String("list") &&
                       parseScalarType(parts[2], property.type) && isInteger(property.type) &&
                       parseScalarType(parts[3], property.itemType)) {
                property.isList = true;
                property.name = parts[4];
            } else {
                errorMsg = QStringLiteral("Unsupported or malformed PLY property declaration");
                return false;
            }
            if (propertyNames.contains(property.name.toLower())) {
                errorMsg = QStringLiteral("Duplicate PLY property declaration");
                return false;
            }
            propertyNames.insert(property.name.toLower());
            elements.last().properties.append(property);
            continue;
        }
        errorMsg = QStringLiteral("Unsupported PLY header declaration");
        return false;
    }

    if (!sawFormat || !sawEndHeader || elements.isEmpty() || elements.first().name != QLatin1String("vertex") ||
        elements.first().properties.isEmpty()) {
        errorMsg = QStringLiteral("PLY header is incomplete");
        return false;
    }
    const QSet<QString> vertexProperties = [&]() {
        QSet<QString> names;
        for (const Property& property : elements.first().properties)
            names.insert(property.name.toLower());
        return names;
    }();
    if (!vertexProperties.contains(QStringLiteral("x")) || !vertexProperties.contains(QStringLiteral("y")) ||
        !vertexProperties.contains(QStringLiteral("z"))) {
        errorMsg = QStringLiteral("PLY vertex properties must include x, y and z");
        return false;
    }
    return true;
}

bool PlyLoader::parseAscii(QFile& file, qint64 dataStart, const QList<Element>& elements, PointCloudData& out,
                           QString& errorMsg) {
    if (!file.seek(dataStart)) {
        errorMsg = QStringLiteral("Cannot locate PLY vertex data");
        return false;
    }

    const qint64 remainingBytes = std::max<qint64>(0, file.size() - dataStart);
    AsciiLineReader reader(file);

    for (const Element& element : elements) {
        const bool isVertex = (element.name == QLatin1String("vertex"));
        // 非顶点元素若声明 0 个属性，每条记录占 0 字节，直接跳过避免畸形大 count 造成 CPU 空转。
        if (!isVertex && element.properties.isEmpty()) {
            continue;
        }

        if (!isVertex) {
            for (int i = 0; i < element.count; ++i) {
                const auto lineOpt = reader.nextNonEmptyLine();
                if (!lineOpt) {
                    errorMsg = QStringLiteral("PLY element data is truncated");
                    return false;
                }
                if (!validateAsciiOtherRecordFast(*lineOpt, element.properties)) {
                    errorMsg = QStringLiteral("PLY element record is malformed or truncated");
                    return false;
                }
            }
            continue;
        }

        const VertexLayout layout = buildVertexLayout(element.properties);
        const size_t reserveCount =
            std::min<size_t>(static_cast<size_t>(element.count), static_cast<size_t>(remainingBytes / 5 + 1));
        out.points.reserve(reserveCount);
        if (layout.hasNormal)
            out.normals.reserve(reserveCount);
        if (layout.hasColor)
            out.colors.reserve(reserveCount);

        const size_t fieldCount = layout.fields.size();
        for (int i = 0; i < element.count; ++i) {
            const auto lineOpt = reader.nextNonEmptyLine();
            if (!lineOpt) {
                errorMsg = QStringLiteral("PLY element data is truncated");
                return false;
            }

            const char* p = lineOpt->data();
            const char* const end = p + lineOpt->size();
            const char* tokBegin = nullptr;
            const char* tokEnd = nullptr;

            Eigen::Vector3d point(0.0, 0.0, 0.0);
            Eigen::Vector3d normal(0.0, 0.0, 0.0);
            Eigen::Vector3d color(0.5, 0.5, 0.5);

            for (size_t j = 0; j < fieldCount; ++j) {
                if (!nextToken(p, end, tokBegin, tokEnd)) {
                    errorMsg = QStringLiteral("PLY vertex record has an unexpected number of values");
                    return false;
                }
                double value = 0.0;
                if (!parseAsciiScalarFast(tokBegin, tokEnd, layout.fields[j].type, value)) {
                    errorMsg = QStringLiteral("PLY vertex record contains an invalid scalar");
                    return false;
                }
                applyFieldValue(layout.fields[j], value, point, normal, color);
            }

            if (nextToken(p, end, tokBegin, tokEnd)) {
                errorMsg = QStringLiteral("PLY vertex record has an unexpected number of values");
                return false;
            }

            out.points.push_back(point);
            if (layout.hasNormal)
                out.normals.push_back(normal);
            if (layout.hasColor)
                out.colors.push_back(color);
        }
    }

    if (reader.nextNonEmptyLine()) {
        errorMsg = QStringLiteral("PLY contains undeclared trailing data");
        return false;
    }
    return true;
}

bool PlyLoader::parseBinary(QFile& file, qint64 dataStart, const QList<Element>& elements, PointCloudData& out,
                            QString& errorMsg) {
    if (!file.seek(dataStart)) {
        errorMsg = QStringLiteral("Cannot seek to PLY vertex data");
        return false;
    }

    BinaryChunkReader reader(file, dataStart);

    for (const Element& element : elements) {
        const bool isVertex = (element.name == QLatin1String("vertex"));
        // 非顶点元素若声明 0 个属性，每条记录占 0 字节，直接跳过避免畸形大 count 造成 CPU 空转。
        if (!isVertex && element.properties.isEmpty()) {
            continue;
        }

        if (!isVertex) {
            for (int i = 0; i < element.count; ++i) {
                if (!readBinaryOtherRecordFast(reader, element.properties)) {
                    errorMsg = QStringLiteral("PLY binary element record is malformed or truncated");
                    return false;
                }
            }
            continue;
        }

        const VertexLayout layout = buildVertexLayout(element.properties);
        if (layout.stride == 0 ||
            static_cast<qint64>(element.count) > reader.remaining() / static_cast<qint64>(layout.stride)) {
            errorMsg = QStringLiteral("PLY binary vertex data is truncated or invalid");
            return false;
        }

        const size_t totalVertices = static_cast<size_t>(element.count);
        out.points.reserve(totalVertices);
        if (layout.hasNormal)
            out.normals.reserve(totalVertices);
        if (layout.hasColor)
            out.colors.reserve(totalVertices);

        constexpr size_t kBatchVertices = 65536;
        std::vector<char> batchBuffer(std::min(totalVertices, kBatchVertices) * layout.stride);
        size_t remainingVertices = totalVertices;

        while (remainingVertices > 0) {
            const size_t chunkVertices = std::min(remainingVertices, kBatchVertices);
            if (!reader.readExact(batchBuffer.data(), chunkVertices * layout.stride)) {
                errorMsg = QStringLiteral("PLY binary vertex data is truncated or invalid");
                return false;
            }

            const char* vertexPtr = batchBuffer.data();
            for (size_t v = 0; v < chunkVertices; ++v, vertexPtr += layout.stride) {
                Eigen::Vector3d point(0.0, 0.0, 0.0);
                Eigen::Vector3d normal(0.0, 0.0, 0.0);
                Eigen::Vector3d color(0.5, 0.5, 0.5);

                for (const VertexField& field : layout.fields) {
                    double value = 0.0;
                    if (!decodeBinaryScalar(vertexPtr + field.byteOffset, field.type, value)) {
                        errorMsg = QStringLiteral("PLY binary vertex data is truncated or invalid");
                        return false;
                    }
                    applyFieldValue(field, value, point, normal, color);
                }

                out.points.push_back(point);
                if (layout.hasNormal)
                    out.normals.push_back(normal);
                if (layout.hasColor)
                    out.colors.push_back(color);
            }

            remainingVertices -= chunkVertices;
        }
    }

    if (reader.remaining() != 0) {
        errorMsg = QStringLiteral("PLY contains undeclared trailing binary data");
        return false;
    }
    return true;
}

} // namespace DeepLux
