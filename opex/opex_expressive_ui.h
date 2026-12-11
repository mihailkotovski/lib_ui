#pragma once

#include "ui/effects/animation_value.h"

#include <QtCore/QRectF>
#include <QtGui/QColor>
#include <QtGui/QPainterPath>
#include <rpl/producer.h>

#include <utility>

namespace Opex {

struct ExpressiveUiConfig {
	bool sliders = true;
	bool morphButtons = true;
	bool checksAndRadios = true;

	friend inline bool operator==(
		const ExpressiveUiConfig &,
		const ExpressiveUiConfig &) = default;
};

[[nodiscard]] const ExpressiveUiConfig &GetExpressiveUiConfig();
void SetExpressiveUiConfig(const ExpressiveUiConfig &config);
[[nodiscard]] rpl::producer<> ExpressiveUiConfigChanges();

// M3 Expressive damped spring transitions (normalized so f(0)=0, f(1)=1).
// SpatialFast: crisp ~7% overshoot for buttons, tabs, slider handle release.
// SpatialBouncy: lively ~14% overshoot for radio dots and selection pops.
// EffectsFast: smooth snappy ease-out without overshoot for color/opacity/press-in.
[[nodiscard]] const anim::transition &ExpressiveSpatialFast();
[[nodiscard]] const anim::transition &ExpressiveSpatialBouncy();
[[nodiscard]] const anim::transition &ExpressiveEffectsFast();

// Evaluates a normalized damped spring at t in [0, 1].
[[nodiscard]] float64 EvaluateExpressiveSpring(
	float64 t,
	float64 dampingRatio,
	float64 angularFreq);

// Zero-overshoot worm (leading/trailing edge) interpolation for tab indicators.
[[nodiscard]] float64 ExpressiveWormLead(float64 t);
[[nodiscard]] float64 ExpressiveWormTrail(float64 t);
[[nodiscard]] std::pair<float64, float64> EvaluateExpressiveWormRange(
	float64 fromLeft,
	float64 fromRight,
	float64 toLeft,
	float64 toRight,
	float64 progress);

// Builds a vector rounded rectangle with independent corner radii.
[[nodiscard]] QPainterPath ExpressiveRoundedRectPath(
	const QRectF &rect,
	float64 topLeft,
	float64 topRight,
	float64 bottomRight,
	float64 bottomLeft);

// Picks a high-contrast foreground color (white or dark ink) for a given fill.
[[nodiscard]] QColor ExpressiveContrastFg(const QColor &background);

} // namespace Opex
