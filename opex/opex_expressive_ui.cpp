#include "opex/opex_expressive_ui.h"

#include <rpl/event_stream.h>

#include <algorithm>
#include <cmath>

namespace Opex {
namespace {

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
	const auto luminance = (0.299 * background.redF())
		+ (0.587 * background.greenF())
		+ (0.114 * background.blueF());
	return (luminance > 0.62)
		? QColor(0x18, 0x18, 0x18)
		: QColor(0xff, 0xff, 0xff);
}

} // namespace Opex
