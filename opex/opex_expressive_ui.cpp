#include "opex/opex_expressive_ui.h"

#include "ui/effects/animations.h"
#include "ui/effects/ripple_animation.h"
#include "ui/painter.h"
#include "ui/style/style_core_scale.h"
#include "styles/palette.h"

#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QVariant>
#include <QtWidgets/QWidget>
#include <rpl/event_stream.h>

#include <algorithm>
#include <cmath>

Q_DECLARE_METATYPE(Opex::GroupedRowState)

namespace Opex {
namespace {

constexpr auto kExpressiveHighlightInsetX = 5;
constexpr auto kExpressiveHighlightInsetY = 1;
constexpr auto kExpressiveHighlightRadius = 9;
constexpr auto kExpressiveSelectionDuration = crl::time(100);
constexpr auto kExpressiveSelectionFromOpacity = 0.35;

constexpr auto kGroupedRowInsetX = 10;
constexpr auto kGroupedRowInsetY = 1;
constexpr auto kGroupedRowOuterRadius = 16;
constexpr auto kGroupedRowInnerRadius = 4;

constexpr auto kGroupedRowProperty = "opex_grouped_row";

[[nodiscard]] float64 PerceptualLuminance(const QColor &c) {
	return (0.299 * c.redF()) + (0.587 * c.greenF()) + (0.114 * c.blueF());
}

[[nodiscard]] QColor BlendOpaque(
		const QColor &base,
		const QColor &target,
		float64 amount) {
	const auto t = std::clamp(amount, 0., 1.);
	const auto inv = 1. - t;
	return QColor(
		std::clamp(int(std::lround(base.red() * inv + target.red() * t)), 0, 255),
		std::clamp(int(std::lround(base.green() * inv + target.green() * t)), 0, 255),
		std::clamp(int(std::lround(base.blue() * inv + target.blue() * t)), 0, 255));
}

[[nodiscard]] int ColorChannelDistance(const QColor &a, const QColor &b) {
	return std::abs(a.red() - b.red())
		+ std::abs(a.green() - b.green())
		+ std::abs(a.blue() - b.blue());
}

[[nodiscard]] QPainterPath HighlightPath(const QRect &bounds) {
	const auto x = style::ConvertScale(kExpressiveHighlightInsetX);
	const auto y = style::ConvertScale(kExpressiveHighlightInsetY);
	const auto inner = bounds.adjusted(x, y, -x, -y);
	const auto rect = inner.isEmpty() ? bounds : inner;
	const auto radius = std::min(
		float64(style::ConvertScale(kExpressiveHighlightRadius)),
		std::min(rect.width(), rect.height()) * 0.5);
	auto path = QPainterPath();
	path.addRoundedRect(QRectF(rect), radius, radius);
	return path;
}

[[nodiscard]] QColor AttentionHighlight(const QColor &base, const QColor &accent) {
	const auto bg = st::attentionButtonBgOver->c;
	if (bg.alpha() > 0) {
		const auto color = BlendOpaque(base, bg, bg.alphaF());
		const auto samePolarity = (PerceptualLuminance(base) > 0.5)
			== (PerceptualLuminance(st::windowBg->c) > 0.5);
		if (samePolarity && ColorChannelDistance(color, base) >= 12) {
			return color;
		}
	}
	return BlendOpaque(base, accent, 0.11);
}

struct RowHover {
	const void *row = nullptr;
	crl::time lastSwitchAt = 0;
	QRect dirty;
	Ui::Animations::Simple animation;
};

[[nodiscard]] float64 RowOpacity(
		QPainter &p,
		const QRect &bounds,
		const void *row,
		bool selected) {
	if (anim::Disabled() || p.device()->devType() != QInternal::Widget) {
		return selected ? 1. : 0.;
	}
	constexpr auto kProperty = "opex_row_hover";
	const auto widget = static_cast<QWidget*>(p.device());
	auto hover = widget->property(kProperty).value<std::shared_ptr<RowHover>>();
	if (!selected) {
		if (hover && hover->row == row) {
			hover->animation.stop();
			hover->row = nullptr;
		}
		return 0.;
	}
	if (!hover) {
		hover = std::make_shared<RowHover>();
		widget->setProperty(kProperty, QVariant::fromValue(hover));
	}
	const auto mapped = p.worldTransform().mapRect(bounds);
	if (hover->row != row) {
		const auto now = crl::now();
		if (hover->row && now == hover->lastSwitchAt) {
			return 1.;
		}
		hover->row = row;
		hover->lastSwitchAt = now;
		hover->dirty = mapped;
		const auto guard = QPointer<QWidget>(widget);
		StartHighlightAnimation(hover->animation, [guard, state = hover.get()] {
			if (const auto target = guard.data()) {
				target->update(state->dirty);
			}
		});
	} else {
		hover->dirty = mapped;
	}
	return hover->animation.value(1.);
}

ExpressiveUiConfig &MutableConfig() {
	static auto instance = ExpressiveUiConfig();
	return instance;
}

rpl::event_stream<> &ChangesStream() {
	static auto stream = rpl::event_stream<>();
	return stream;
}

[[nodiscard]] float64 RawUnderdampedSpring(
		float64 t,
		float64 dampingRatio,
		float64 angularFreq) {
	const auto wd = angularFreq * std::sqrt(1. - dampingRatio * dampingRatio);
	const auto decay = std::exp(-dampingRatio * angularFreq * t);
	const auto k = dampingRatio / std::sqrt(1. - dampingRatio * dampingRatio);
	return 1. - decay * (std::cos(wd * t) + k * std::sin(wd * t));
}

} // namespace

const ExpressiveUiConfig &GetExpressiveUiConfig() {
	return MutableConfig();
}

void SetExpressiveUiConfig(const ExpressiveUiConfig &config) {
	auto &current = MutableConfig();
	if (current == config) {
		return;
	}
	current = config;
	ChangesStream().fire({});
}

rpl::producer<> ExpressiveUiConfigChanges() {
	return ChangesStream().events();
}

float64 EvaluateExpressiveSpring(
		float64 t,
		float64 dampingRatio,
		float64 angularFreq) {
	if (t <= 0.) {
		return 0.;
	}
	if (t >= 1.) {
		return 1.;
	}
	const auto raw = RawUnderdampedSpring(t, dampingRatio, angularFreq);
	const auto end = RawUnderdampedSpring(1., dampingRatio, angularFreq);
	return raw + (t * t) * (1. - end);
}

const anim::transition &ExpressiveSpatialFast() {
	static const anim::transition kTransition = [](float64 delta, float64 dt) {
		return delta * EvaluateExpressiveSpring(dt, 0.64, 9.2);
	};
	return kTransition;
}

const anim::transition &ExpressiveSpatialBouncy() {
	static const anim::transition kTransition = [](float64 delta, float64 dt) {
		return delta * EvaluateExpressiveSpring(dt, 0.52, 10.2);
	};
	return kTransition;
}

const anim::transition &ExpressiveEffectsFast() {
	static const anim::transition kTransition = [](float64 delta, float64 dt) {
		const auto t = std::clamp(dt, 0., 1.);
		const auto inv = 1. - t;
		return delta * (1. - inv * inv * inv * inv);
	};
	return kTransition;
}

float64 EvaluateExpressiveCubicBezier(
		float64 t,
		float64 x1,
		float64 y1,
		float64 x2,
		float64 y2) {
	if (t <= 0.) {
		return 0.;
	}
	if (t >= 1.) {
		return 1.;
	}
	const auto cx = 3. * x1;
	const auto bx = 3. * (x2 - x1) - cx;
	const auto ax = 1. - cx - bx;
	const auto cy = 3. * y1;
	const auto by = 3. * (y2 - y1) - cy;
	const auto ay = 1. - cy - by;
	const auto sampleX = [&](float64 u) {
		return ((ax * u + bx) * u + cx) * u;
	};
	const auto sampleDX = [&](float64 u) {
		return (3. * ax * u + 2. * bx) * u + cx;
	};
	auto u = t;
	for (auto i = 0; i < 6; ++i) {
		const auto err = sampleX(u) - t;
		if (std::abs(err) < 1e-6) {
			break;
		}
		const auto dx = sampleDX(u);
		if (std::abs(dx) < 1e-6) {
			break;
		}
		u = std::clamp(u - err / dx, 0., 1.);
	}
	return ((ay * u + by) * u + cy) * u;
}

const anim::transition &ExpressiveFolderGlide() {
	static const anim::transition kTransition = [](float64 delta, float64 dt) {
		return delta * EvaluateExpressiveCubicBezier(dt, 0.22, 0.78, 0.20, 1.0);
	};
	return kTransition;
}

const anim::transition &ExpressiveSwitchEase() {
	static const anim::transition kTransition = [](float64 delta, float64 dt) {
		return delta * EvaluateExpressiveCubicBezier(dt, 0.25, 0.55, 0.30, 1.0);
	};
	return kTransition;
}

float64 ExpressiveWormLead(float64 t) {
	const auto x = std::clamp(t * 1.32, 0., 1.);
	const auto inv = 1. - x;
	return 1. - inv * inv * inv * inv;
}

float64 ExpressiveWormTrail(float64 t) {
	const auto x = std::clamp((t - 0.13) / 0.87, 0., 1.);
	if (x < 0.5) {
		return 4. * x * x * x;
	}
	const auto k = -2. * x + 2.;
	return 1. - (k * k * k) * 0.5;
}

std::pair<float64, float64> EvaluateExpressiveWormRange(
		float64 fromLeft,
		float64 fromRight,
		float64 toLeft,
		float64 toRight,
		float64 progress) {
	const auto t = std::clamp(progress, 0., 1.);
	const auto movingRight = (toLeft + toRight) >= (fromLeft + fromRight);
	const auto pLead = ExpressiveWormLead(t);
	const auto pTrail = ExpressiveWormTrail(t);
	const auto left = movingRight
		? (fromLeft + (toLeft - fromLeft) * pTrail)
		: (fromLeft + (toLeft - fromLeft) * pLead);
	const auto right = movingRight
		? (fromRight + (toRight - fromRight) * pLead)
		: (fromRight + (toRight - fromRight) * pTrail);
	return { left, std::max(left, right) };
}

QPainterPath ExpressiveRoundedRectPath(
		const QRectF &rect,
		float64 topLeft,
		float64 topRight,
		float64 bottomRight,
		float64 bottomLeft) {
	QPainterPath path;
	if (rect.width() <= 0. || rect.height() <= 0.) {
		return path;
	}
	const auto maxR = std::min(rect.width(), rect.height()) * 0.5;
	auto tl = std::clamp(topLeft, 0., maxR);
	auto tr = std::clamp(topRight, 0., maxR);
	auto br = std::clamp(bottomRight, 0., maxR);
	auto bl = std::clamp(bottomLeft, 0., maxR);

	// Prevent adjacent corner arcs from overlapping on thin rects.
	const auto topSum = tl + tr;
	if (topSum > rect.width() && topSum > 0.) {
		const auto scale = rect.width() / topSum;
		tl *= scale;
		tr *= scale;
	}
	const auto bottomSum = bl + br;
	if (bottomSum > rect.width() && bottomSum > 0.) {
		const auto scale = rect.width() / bottomSum;
		bl *= scale;
		br *= scale;
	}
	const auto leftSum = tl + bl;
	if (leftSum > rect.height() && leftSum > 0.) {
		const auto scale = rect.height() / leftSum;
		tl *= scale;
		bl *= scale;
	}
	const auto rightSum = tr + br;
	if (rightSum > rect.height() && rightSum > 0.) {
		const auto scale = rect.height() / rightSum;
		tr *= scale;
		br *= scale;
	}

	const auto x = rect.x();
	const auto y = rect.y();
	const auto r = rect.right();
	const auto b = rect.bottom();

	path.moveTo(x + tl, y);
	path.lineTo(r - tr, y);
	if (tr > 0.) {
		path.arcTo(QRectF(r - 2. * tr, y, 2. * tr, 2. * tr), 90., -90.);
	}
	path.lineTo(r, b - br);
	if (br > 0.) {
		path.arcTo(QRectF(r - 2. * br, b - 2. * br, 2. * br, 2. * br), 0., -90.);
	}
	path.lineTo(x + bl, b);
	if (bl > 0.) {
		path.arcTo(QRectF(x, b - 2. * bl, 2. * bl, 2. * bl), 270., -90.);
	}
	path.lineTo(x, y + tl);
	if (tl > 0.) {
		path.arcTo(QRectF(x, y, 2. * tl, 2. * tl), 180., -90.);
	}
	path.closeSubpath();
	return path;
}

QColor ExpressiveContrastFg(const QColor &background) {
	const auto luminance = PerceptualLuminance(background);
	return (luminance > 0.62)
		? QColor(0x18, 0x18, 0x18)
		: QColor(0xff, 0xff, 0xff);
}

void StartHighlightAnimation(
		Ui::Animations::Simple &animation,
		Fn<void()> update) {
	animation.stop();
	animation.start(
		std::move(update),
		kExpressiveSelectionFromOpacity,
		1.,
		kExpressiveSelectionDuration,
		ExpressiveEffectsFast());
}

QColor HighlightAccent(const QColor &fg, const QColor &fgOver) {
	const auto attention = (fg == st::attentionButtonFg->c)
		|| (fgOver == st::attentionButtonFgOver->c);
	const auto distinct = (fg != st::windowFg->c)
		|| (fgOver != st::windowFgOver->c);
	return (attention && distinct)
		? (fgOver.alpha() ? fgOver : fg)
		: QColor();
}

void PaintHighlight(
		QPainter &p,
		const QRect &bounds,
		const QColor &base,
		const QColor &over,
		const QColor &accent,
		float64 opacity) {
	if (opacity <= 0. || bounds.isEmpty()) {
		return;
	}
	const auto color = accent.isValid() ? AttentionHighlight(base, accent) : over;
	auto hq = PainterHighQualityEnabler(p);
	p.fillPath(HighlightPath(bounds), anim::with_alpha(color, opacity));
}

QImage HighlightRippleMask(QSize size, int skipRight) {
	return Ui::RippleAnimation::MaskByDrawer(size, false, [&](QPainter &p) {
		p.drawPath(HighlightPath(
			QRect(QPoint(), size).adjusted(0, 0, -skipRight, 0)));
	});
}

QImage RowRippleMask(QSize size, int skipRight) {
	return (GetExpressiveUiConfig().rowHighlight && !size.isEmpty())
		? HighlightRippleMask(size, skipRight)
		: Ui::RippleAnimation::RectMask(size);
}

void PaintRowBackground(
		QPainter &p,
		const QRect &bounds,
		const void *row,
		bool selected,
		const QBrush &base,
		const QColor &over,
		const QColor &accent,
		int skipRight) {
	if (!GetExpressiveUiConfig().rowHighlight) {
		p.fillRect(bounds, selected ? QBrush(over) : base);
		return;
	}
	p.fillRect(bounds, base);
	const auto opacity = RowOpacity(p, bounds, row, selected);
	PaintHighlight(
		p,
		bounds.adjusted(0, 0, -skipRight, 0),
		base.color(),
		over,
		accent,
		opacity);
}

void SetGroupedRowState(QObject *row, GroupedRowState state) {
	if (row) {
		row->setProperty(kGroupedRowProperty, QVariant::fromValue(state));
	}
}

void ClearGroupedRowState(QObject *row) {
	if (row) {
		row->setProperty(kGroupedRowProperty, QVariant());
	}
}

std::optional<GroupedRowState> LookupGroupedRowState(const QObject *row) {
	if (!row || !GetExpressiveUiConfig().settingsGroups) {
		return std::nullopt;
	}
	const auto value = row->property(kGroupedRowProperty);
	return value.isValid()
		? std::make_optional(value.value<GroupedRowState>())
		: std::nullopt;
}

GroupedRowColors ComputeGroupedRowColors(
		const QColor &sectionBg,
		const QColor &overBg,
		const QColor &fg,
		bool attention) {
	const auto overOpaque = (overBg.alpha() < 255)
		? BlendOpaque(sectionBg, overBg, overBg.alphaF())
		: overBg;
	const auto isLight = (PerceptualLuminance(sectionBg) > 0.5);
	const auto contrastTarget = isLight
		? QColor(0x14, 0x1a, 0x22)
		: QColor(0xf2, 0xf6, 0xfc);

	auto rowBg = BlendOpaque(sectionBg, overOpaque, isLight ? 0.72 : 0.62);
	if (ColorChannelDistance(rowBg, sectionBg) < 18) {
		rowBg = BlendOpaque(sectionBg, contrastTarget, isLight ? 0.045 : 0.065);
	}

	auto rowBgOver = isLight
		? BlendOpaque(overOpaque, contrastTarget, 0.04)
		: BlendOpaque(overOpaque, contrastTarget, 0.035);
	if (ColorChannelDistance(rowBgOver, rowBg) < 16) {
		rowBgOver = BlendOpaque(rowBg, contrastTarget, isLight ? 0.065 : 0.075);
	}
	if (attention && fg.isValid()) {
		rowBgOver = BlendOpaque(rowBgOver, fg, isLight ? 0.10 : 0.14);
	}
	return { .background = rowBg, .backgroundOver = rowBgOver };
}

QRectF GroupedRowCardRect(const QRect &widgetRect) {
	const auto insetX = float64(style::ConvertScale(kGroupedRowInsetX));
	const auto insetY = float64(style::ConvertScale(kGroupedRowInsetY));
	return QRectF(widgetRect).marginsRemoved(
		QMarginsF(insetX, insetY, insetX, insetY));
}

QPainterPath GroupedRowCardPath(
		const QRect &widgetRect,
		const GroupedRowState &state,
		int skipRight) {
	const auto outer = float64(style::ConvertScale(kGroupedRowOuterRadius));
	const auto inner = float64(style::ConvertScale(kGroupedRowInnerRadius));
	const auto topR = state.roundTop ? outer : inner;
	const auto bottomR = state.roundBottom ? outer : inner;
	const auto skip = std::max(
		skipRight - style::ConvertScale(
			kGroupedRowInsetX - kExpressiveHighlightInsetX),
		0);
	return ExpressiveRoundedRectPath(
		GroupedRowCardRect(widgetRect.adjusted(0, 0, -skip, 0)),
		topR,
		topR,
		bottomR,
		bottomR);
}

} // namespace Opex
