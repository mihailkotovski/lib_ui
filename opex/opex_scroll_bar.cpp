#include "opex/opex_scroll_bar.h"

#include "ui/painter.h"
#include "ui/style/style_core_scale.h"
#include "styles/style_widgets.h"

namespace Opex::ScrollBar {

int HideDelay(const style::ScrollArea &st) {
	return Enabled() ? 800 : st.hiding;
}

bool Contains(const QRect &bar, bool vertical, QPoint point) {
	if (Enabled()) {
		if (vertical) {
			point.setX(bar.x());
		} else {
			point.setY(bar.y());
		}
	}
	return bar.contains(point);
}

void Paint(
		QPainter &p,
		const style::ScrollArea &st,
		const QRect &bar,
		bool vertical,
		float64 over,
		float64 opacity) {
	const auto extent = vertical ? p.device()->width() : p.device()->height();
	const auto length = vertical ? bar.height() : bar.width();
	const auto limit = std::min({ style::ConvertScale(5), extent, length });
	if (limit <= 0) {
		return;
	}
	const auto thin = std::min(style::ConvertScale(3), limit);
	const auto width = thin + (limit - thin) * over;
	const auto offset = (limit - width) / 2.;
	const auto start = (vertical && p.layoutDirection() == Qt::RightToLeft)
		? offset
		: (extent - limit + offset);
	const auto rect = vertical
		? QRectF(start, bar.y(), width, length)
		: QRectF(bar.x(), start, length, width);
	auto color = anim::color(st.barBg, st.barBgOver, over);
	color.setAlphaF(color.alphaF() * opacity);
	PainterHighQualityEnabler hq(p);
	p.setPen(Qt::NoPen);
	p.setBrush(color);
	p.drawRoundedRect(rect, width / 2., width / 2.);
}

} // namespace Opex::ScrollBar
