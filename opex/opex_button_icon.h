#pragma once

#include "ui/style/style_core_types.h"

namespace Ui {
class AbstractButton;
} // namespace Ui

namespace Opex {

using ButtonIconPainter = bool(*)(
	not_null<Ui::AbstractButton*>,
	QPainter &,
	const style::icon &,
	QPoint,
	bool,
	QColor);

inline ButtonIconPainter PaintButtonIcon = nullptr;

[[nodiscard]] inline bool TryPaintButtonIcon(
		not_null<Ui::AbstractButton*> button,
		QPainter &p,
		const style::icon &icon,
		QPoint position,
		bool active,
		QColor color = {}) {
	return PaintButtonIcon
		&& PaintButtonIcon(button, p, icon, position, active, color);
}

} // namespace Opex
