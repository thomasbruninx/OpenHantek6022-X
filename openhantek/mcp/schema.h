// SPDX-License-Identifier: GPL-2.0-or-later
//
// Minimal JSON Schema validator (the subset used by the tool input schemas):
// type, enum, minimum, maximum, minLength, maxLength, properties, required,
// additionalProperties, items, minItems, maxItems.

#pragma once

#include <QJsonObject>
#include <QJsonValue>
#include <QString>

namespace Mcp {

/// Returns an empty string if `value` conforms to `schema`, otherwise a message naming the offending path.
QString validateJson( const QJsonValue &value, const QJsonObject &schema, const QString &path = "arguments" );

} // namespace Mcp
