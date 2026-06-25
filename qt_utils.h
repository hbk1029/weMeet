#pragma once
#include <QWidget>
#include <QStyle>
#include <QString>

// 设置属性后刷新 widget 样式（Qt 动态属性需手动 unpolish+polish 才生效）
inline void applyWidgetProperty(QWidget* widget, const char* name, const QVariant& value)
{
    widget->setProperty(name, value);
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
}

// QMenu 公共底色样式（各菜单按需拼接 item/separator 部分）
constexpr const char* MENU_STYLE_BASE =
    "QMenu { background: white; border: 1px solid #E5E6EB; border-radius: 8px; padding: 4px;";
