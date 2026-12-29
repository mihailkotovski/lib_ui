#include "opex/opex_scroll_bar.h"

#include "opex/opex_expressive_ui.h"
#include "ui/effects/animations.h"
#include "ui/painter.h"
#include "ui/style/style_core_direction.h"
#include "ui/style/style_core_scale.h"
#include "styles/palette.h"
#include "styles/style_widgets.h"

#include <QtCore/QVariant>
#include <QtWidgets/QApplication>
#include <QtWidgets/QWidget>

#include <algorithm>
#include <memory>

namespace Opex {
namespace {

constexpr auto kSpace = 7;
constexpr auto kSpaceDuration = crl::time(220);
constexpr auto kDragDuration = crl::time(150);
constexpr auto kColorBoost = 1.3;

constexpr auto kSpaceProperty = "opex_scroll_space";
constexpr auto kDragProperty = "opex_scroll_drag";

struct SpaceState {
	Ui::Animations::Simple animation;
	int target = 0;
	int minimalWidth = 0;
	bool reserved = false;
	bool scrollable = false;
	bool active = false;
};

struct DragState {
	Ui::Animations::Simple animation;
	bool dragged = false;
};

struct Metrics {
	double rest = 0.;
	double over = 0.;
	double restCenter = 0.;
	double overCenter = 0.;
};

[[nodiscard]] ScrollBarConfig &MutableConfig() {
	static auto instance = ScrollBarConfig();
	return instance;
}

template <typename State>
[[nodiscard]] std::shared_ptr<State> Lookup(
		const QWidget *widget,
		const char *name) {
	return widget->property(name).value<std::shared_ptr<State>>();
}

template <typename State>
[[nodiscard]] std::shared_ptr<State> Ensure(
		QWidget *widget,
		const char *name) {
	auto result = Lookup<State>(widget, name);
	if (!result) {
		result = std::make_shared<State>();
		widget->setProperty(name, QVariant::fromValue(result));
	}
	return result;
}

[[nodiscard]] bool Narrow(const QWidget *scroll, const SpaceState &state) {
	return state.reserved && (scroll->width() < state.minimalWidth);
}

[[nodiscard]] int TargetSpace(const SpaceState &state) {
	const auto &config = GetScrollBarConfig();
	if (config.style == ScrollBarStyle::Classic || style::RightToLeft()) {
		return 0;
	}
	const auto shown = (config.space == ScrollBarSpace::Always)
		? (state.scrollable || state.reserved)
		: (state.scrollable && state.active);
	return shown ? style::ConvertScale(kSpace) : 0;
}

void RepaintContent(QWidget *scroll) {
	scroll->update();
	for (const auto child : scroll->findChildren<QWidget*>()) {
		if (child->testAttribute(Qt::WA_OpaquePaintEvent)
			&& child->isVisible()) {
			child->update();
		}
	}
}

void RefreshSpace(QWidget *scroll, SpaceState &state, bool animated) {
	const auto was = state.target;
	const auto now = TargetSpace(state);
	if (was == now) {
		return;
	}
	const auto from = state.animation.value(was);
	state.target = now;
	state.animation.stop();
	if (animated
		&& scroll->isVisible()
		&& (GetScrollBarConfig().space == ScrollBarSpace::Expand)) {
		state.animation.start(
			[=] { RepaintContent(scroll); },
			from,
			now,
			kSpaceDuration,
			anim::easeOutCubic);
	}
	RepaintContent(scroll);
}

[[nodiscard]] Metrics ComputeMetrics(double thickness, bool narrow) {
	if (narrow) {
		return { .rest = 2., .over = 2., .restCenter = 2., .overCenter = 2. };
	} else if (thickness >= 10.) {
		return { .rest = 4., .over = 6., .restCenter = 6., .overCenter = 6. };
	}
	const auto rest = std::clamp(thickness - 4., 2., 4.);
	const auto center = thickness / 2.;
	return {
		.rest = rest,
		.over = std::clamp(thickness - 2., rest, 6.),
		.restCenter = center,
		.overCenter = center,
	};
}

[[nodiscard]] QColor Boosted(QColor color) {
	color.setAlphaF(std::min(color.alphaF() * kColorBoost, 1.));
	return color;
}

[[nodiscard]] QColor DragColor(const style::ScrollArea &st) {
	const auto common = (st.barBg->c == st::scrollBarBg->c)
		|| (st.barBg->c == st::historyScrollBarBg->c);
	return common ? st::windowBgActive->c : Boosted(st.barBgOver->c);
}

[[nodiscard]] double Mix(double from, double to, double progress) {
	return from + (to - from) * progress;
}

void PaintTrackPart(
		QPainter &p,
		bool vertical,
		double cross,
		double thickness,
		double from,
		double till,
		bool first) {
	const auto inner = style::ConvertScaleExact(1.);
	const auto length = till - from;
	if (length < 2. * inner) {
		return;
	}
	const auto outer = std::min(thickness, length) / 2.;
	const auto rect = vertical
		? QRectF(cross, from, thickness, length)
		: QRectF(from, cross, length, thickness);
	const auto start = first ? outer : inner;
	const auto finish = first ? inner : outer;
	p.drawPath(ExpressiveRoundedRectPath(
		rect,
		start,
		vertical ? start : finish,
		finish,
		vertical ? finish : start));
}

} // namespace

const ScrollBarConfig &GetScrollBarConfig() {
	return MutableConfig();
}

void SetScrollBarConfig(const ScrollBarConfig &config) {
	auto &current = MutableConfig();
	if (current == config) {
		return;
	}
	current = config;
	for (const auto widget : QApplication::allWidgets()) {
		if (const auto state = Lookup<SpaceState>(widget, kSpaceProperty)) {
			RefreshSpace(widget, *state, false);
			for (const auto child : widget->findChildren<QWidget*>(
					QString(),
					Qt::FindDirectChildrenOnly)) {
				child->update();
			}
		} else if (Lookup<DragState>(widget, kDragProperty)) {
			widget->update();
		}
	}
}

void UpdateScrollBarState(QWidget *bar, ScrollBarState state) {
	const auto drag = Ensure<DragState>(bar, kDragProperty);
	if (drag->dragged != state.dragged) {
		drag->dragged = state.dragged;
		drag->animation.start(
			[=] { bar->update(); },
			state.dragged ? 0. : 1.,
			state.dragged ? 1. : 0.,
			kDragDuration);
	}
	const auto scroll = bar->parentWidget();
	if (!state.vertical || !scroll) {
		return;
	}
	const auto space = Ensure<SpaceState>(scroll, kSpaceProperty);
	space->scrollable = state.scrollable;
	space->active = state.active;
	RefreshSpace(scroll, *space, true);
}

bool PaintScrollBar(
		QWidget *bar,
		const style::ScrollArea &st,
		bool vertical,
		const QRect &area,
		const QRect &thumb,
		ScrollBarOpacity opacity) {
	const auto type = GetScrollBarConfig().style;
	if (type == ScrollBarStyle::Classic) {
		return false;
	}
	const auto scroll = bar->parentWidget();
	const auto space = scroll
		? Lookup<SpaceState>(scroll, kSpaceProperty)
		: nullptr;
	const auto dragState = Lookup<DragState>(bar, kDragProperty);
	const auto drag = dragState
		? dragState->animation.value(dragState->dragged ? 1. : 0.)
		: 0.;
	const auto over = anim::easeOutCubic(
		1.,
		std::max({ opacity.over, opacity.highlight, drag }));
	const auto shown = std::max(opacity.shown, over);

	const auto unit = style::ConvertScaleExact(1.);
	const auto size = vertical ? bar->width() : bar->height();
	const auto rtl = vertical && style::RightToLeft();
	const auto metrics = ComputeMetrics(
		size / unit,
		rtl || (vertical && space && Narrow(scroll, *space)));
	const auto thickness = unit * Mix(metrics.rest, metrics.over, over);
	const auto center = unit
		* Mix(metrics.restCenter, metrics.overCenter, over);
	const auto cross = (rtl ? center : (size - center)) - thickness / 2.;

	const auto from = double(vertical ? thumb.y() : thumb.x());
	const auto till = from + (vertical ? thumb.height() : thumb.width());

	auto p = QPainter(bar);
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);
	p.setOpacity(shown);

	if (type == ScrollBarStyle::Slider) {
		const auto gap = unit * Mix(Mix(3., 4., over), 5., drag);
		const auto areaFrom = double(vertical ? area.y() : area.x());
		const auto areaTill = areaFrom
			+ (vertical ? area.height() : area.width());
		p.setBrush(anim::color(st.bg, st.bgOver, over));
		PaintTrackPart(
			p, vertical, cross, thickness, areaFrom, from - gap, true);
		PaintTrackPart(
			p, vertical, cross, thickness, till + gap, areaTill, false);
	}

	const auto radius = thickness / 2.;
	p.setBrush(anim::color(
		anim::color(
			Boosted(st.barBg->c),
			Boosted(st.barBgOver->c),
			over),
		DragColor(st),
		drag));
	p.drawRoundedRect(
		(vertical
			? QRectF(cross, from, thickness, till - from)
			: QRectF(from, cross, till - from, thickness)),
		radius,
		radius);
	return true;
}

bool ScrollThumbContains(
		const QRect &thumb,
		QPoint position,
		bool vertical) {
	if (GetScrollBarConfig().style == ScrollBarStyle::Classic) {
		return thumb.contains(position);
	}
	return vertical
		? (position.y() >= thumb.top() && position.y() <= thumb.bottom())
		: (position.x() >= thumb.left() && position.x() <= thumb.right());
}

void ReserveScrollSpace(QWidget *scroll, int minimalWidth) {
	const auto state = Ensure<SpaceState>(scroll, kSpaceProperty);
	state->reserved = true;
	state->minimalWidth = minimalWidth;
	RefreshSpace(scroll, *state, false);
}

int ScrollSpace(const QWidget *inside) {
	for (auto widget = inside; widget; widget = widget->parentWidget()) {
		if (const auto state = Lookup<SpaceState>(widget, kSpaceProperty)) {
			return Narrow(widget, *state)
				? 0
				: qRound(state->animation.value(state->target));
		} else if (widget->isWindow()) {
			break;
		}
	}
	return 0;
}

int RowScrollSpace(const QWidget *inside) {
	return GetExpressiveUiConfig().rowHighlight ? ScrollSpace(inside) : 0;
}

} // namespace Opex
