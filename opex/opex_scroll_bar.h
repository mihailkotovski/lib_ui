#pragma once

#include "opex/opex_expressive_ui.h"

namespace style {
struct ScrollArea;
} // namespace style

namespace Opex::ScrollBar {

[[nodiscard]] inline bool Enabled() {
	return GetExpressiveUiConfig().rowHighlight;
}

[[nodiscard]] int HideDelay(const style::ScrollArea &st);
[[nodiscard]] bool Contains(
	const QRect &bar,
	bool vertical,
	QPoint point);
void Paint(
	QPainter &p,
	const style::ScrollArea &st,
	const QRect &bar,
	bool vertical,
	float64 over,
	float64 opacity);

} // namespace Opex::ScrollBar
