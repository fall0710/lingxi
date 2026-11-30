#pragma once

#include <QJsonObject>
#include <QList>
#include <QSet>

#include <optional>

namespace lingxi {

struct AttachmentBinding {
    QString parameterId;
    QString value;
    int line;
};

std::optional<QList<AttachmentBinding>> checkedAttachmentPlan(
    const QJsonObject& reply, const QString& requestId, const QSet<QString>& parameters);

} // namespace lingxi
