// SPDX-License-Identifier: GPL-2.0-or-later

#include "schema.h"

#include <QJsonArray>
#include <cmath>

namespace Mcp {

static bool typeMatches( const QJsonValue &v, const QString &type ) {
    if ( type == "string" )
        return v.isString();
    if ( type == "boolean" )
        return v.isBool();
    if ( type == "number" )
        return v.isDouble();
    if ( type == "integer" )
        return v.isDouble() && std::floor( v.toDouble() ) == v.toDouble();
    if ( type == "object" )
        return v.isObject();
    if ( type == "array" )
        return v.isArray();
    if ( type == "null" )
        return v.isNull();
    return true;
}

static QString typeName( const QJsonValue &v ) {
    switch ( v.type() ) {
    case QJsonValue::Null: return "null";
    case QJsonValue::Bool: return "boolean";
    case QJsonValue::Double: return "number";
    case QJsonValue::String: return "string";
    case QJsonValue::Array: return "array";
    case QJsonValue::Object: return "object";
    default: return "undefined";
    }
}

QString validateJson( const QJsonValue &value, const QJsonObject &schema, const QString &path ) {
    if ( schema.contains( "type" ) ) {
        QStringList types;
        if ( schema[ "type" ].isArray() )
            for ( const auto &t : schema[ "type" ].toArray() )
                types << t.toString();
        else
            types << schema[ "type" ].toString();
        bool ok = false;
        for ( const auto &t : types )
            ok |= typeMatches( value, t );
        if ( !ok )
            return QString( "%1: expected %2 but got %3" ).arg( path, types.join( " or " ), typeName( value ) );
    }
    if ( schema.contains( "enum" ) ) {
        bool found = false;
        QStringList names;
        for ( const auto &e : schema[ "enum" ].toArray() ) {
            found |= e == value;
            names << ( e.isString() ? e.toString() : QString::number( e.toDouble() ) );
        }
        if ( !found )
            return QString( "%1: must be one of: %2" ).arg( path, names.join( ", " ) );
    }
    if ( value.isDouble() ) {
        const double d = value.toDouble();
        if ( std::isnan( d ) || std::isinf( d ) )
            return QString( "%1: must be a finite number" ).arg( path );
        if ( schema.contains( "minimum" ) && d < schema[ "minimum" ].toDouble() )
            return QString( "%1: %2 is below the minimum %3" ).arg( path ).arg( d ).arg( schema[ "minimum" ].toDouble() );
        if ( schema.contains( "maximum" ) && d > schema[ "maximum" ].toDouble() )
            return QString( "%1: %2 is above the maximum %3" ).arg( path ).arg( d ).arg( schema[ "maximum" ].toDouble() );
        if ( schema.contains( "exclusiveMinimum" ) && d <= schema[ "exclusiveMinimum" ].toDouble() )
            return QString( "%1: must be greater than %2" ).arg( path ).arg( schema[ "exclusiveMinimum" ].toDouble() );
    }
    if ( value.isString() ) {
        const int len = value.toString().size();
        if ( schema.contains( "maxLength" ) && len > schema[ "maxLength" ].toInt() )
            return QString( "%1: string too long (max %2)" ).arg( path ).arg( schema[ "maxLength" ].toInt() );
        if ( schema.contains( "minLength" ) && len < schema[ "minLength" ].toInt() )
            return QString( "%1: string too short" ).arg( path );
    }
    if ( value.isArray() ) {
        const QJsonArray a = value.toArray();
        if ( schema.contains( "minItems" ) && a.size() < schema[ "minItems" ].toInt() )
            return QString( "%1: needs at least %2 items" ).arg( path ).arg( schema[ "minItems" ].toInt() );
        if ( schema.contains( "maxItems" ) && a.size() > schema[ "maxItems" ].toInt() )
            return QString( "%1: at most %2 items allowed" ).arg( path ).arg( schema[ "maxItems" ].toInt() );
        if ( schema.contains( "items" ) )
            for ( int i = 0; i < a.size(); ++i ) {
                QString e = validateJson( a[ i ], schema[ "items" ].toObject(), QString( "%1[%2]" ).arg( path ).arg( i ) );
                if ( !e.isEmpty() )
                    return e;
            }
    }
    if ( value.isObject() ) {
        const QJsonObject o = value.toObject();
        for ( const auto &r : schema[ "required" ].toArray() )
            if ( !o.contains( r.toString() ) )
                return QString( "%1: missing required property '%2'" ).arg( path, r.toString() );
        const QJsonObject props = schema[ "properties" ].toObject();
        for ( auto it = o.begin(); it != o.end(); ++it ) {
            if ( props.contains( it.key() ) ) {
                QString e = validateJson( it.value(), props[ it.key() ].toObject(), path + "." + it.key() );
                if ( !e.isEmpty() )
                    return e;
            } else if ( schema.contains( "additionalProperties" ) && schema[ "additionalProperties" ].isBool() &&
                        !schema[ "additionalProperties" ].toBool() )
                return QString( "%1: unknown property '%2'" ).arg( path, it.key() );
        }
    }
    return QString();
}

} // namespace Mcp
