#include "app/attachment_plan.hpp"

#include <QJsonArray>

namespace lingxi {

std::optional<QList<AttachmentBinding>> checkedAttachmentPlan(
    const QJsonObject& reply, const QString& requestId, const QSet<QString>& parameters) {
    if (reply.size() != 7 || reply.value(QStringLiteral("schemaVersion")).toInt(-1) != 1 ||
        reply.value(QStringLiteral("requestId")).toString() != requestId ||
        reply.value(QStringLiteral("event")).toString() != QStringLiteral("attachmentPlanned") ||
        !reply.value(QStringLiteral("requiresConfirmation")).toBool() ||
        reply.value(QStringLiteral("model")).toString() != QStringLiteral("deepseek-flash") ||
        !reply.value(QStringLiteral("bindings")).isArray() || !reply.value(QStringLiteral("unmapped")).isArray()) {
        return std::nullopt;
    }
    QSet<QString> outstanding = parameters;
    QList<AttachmentBinding> verified;
    for (const auto& row : reply.value(QStringLiteral("bindings")).toArray()) {
        const auto binding = row.toObject();
        const auto parameterId = binding.value(QStringLiteral("parameterId")).toString();
        const auto value = binding.value(QStringLiteral("value")).toString();
        const int line = binding.value(QStringLiteral("line")).toInt(-1);
        if (binding.size() != 3 || !outstanding.remove(parameterId) || line < 1 || line > 100000 ||
            value.size() > 1000 || value.trimmed().isEmpty()) {
            return std::nullopt;
        }
        for (const auto character : value) {
            if (character.category() == QChar::Other_Control) return std::nullopt;
        }
        verified.append({parameterId, value, line});
    }
    for (const auto& parameter : reply.value(QStringLiteral("unmapped")).toArray()) {
        if (!outstanding.remove(parameter.toString())) return std::nullopt;
    }
    return outstanding.isEmpty() ? std::optional{std::move(verified)} : std::nullopt;
}

} // namespace lingxi
