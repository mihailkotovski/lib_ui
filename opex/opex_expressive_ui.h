#pragma once

#include "ui/effects/animation_value.h"

#include <QtCore/QRect>
#include <QtCore/QRectF>
#include <QtGui/QColor>
#include <QtGui/QPainterPath>
#include <rpl/producer.h>

#include <optional>
#include <utility>

class QObject;

namespace Ui {
class FlatButton;
namespace Animations {
class Simple;
} // namespace Animations
} // namespace Ui

namespace style {
struct FlatButton;
} // namespace style

namespace Opex {

struct ExpressiveUiConfig {
	bool sliders = true;
	bool morphButtons = true;
	bool checksAndRadios = true;
	bool folderIndicator = true;
	bool menuHighlight = true;
	bool rowHighlight = true;
	bool settingsGroups = true;

	friend inline bool operator==(
		const ExpressiveUiConfig &,
		const ExpressiveUiConfig &) = default;
};

struct GroupedRowState {
	bool roundTop = true;
	bool roundBottom = true;

	friend inline bool operator==(
		const GroupedRowState &,
		const GroupedRowState &) = default;
};

struct GroupedRowColors {
	QColor background;
	QColor backgroundOver;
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
[[nodiscard]] const anim::transition &ExpressiveFolderGlide();
[[nodiscard]] const anim::transition &ExpressiveSwitchEase();

// Evaluates a normalized damped spring at t in [0, 1].
[[nodiscard]] float64 EvaluateExpressiveSpring(
	float64 t,
	float64 dampingRatio,
	float64 angularFreq);

[[nodiscard]] float64 EvaluateExpressiveCubicBezier(
	float64 t,
	float64 x1,
	float64 y1,
	float64 x2,
	float64 y2);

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

void StartHighlightAnimation(Ui::Animations::Simple &animation, Fn<void()> update);
[[nodiscard]] QColor HighlightAccent(const QColor &fg, const QColor &fgOver);
void PaintHighlight(
	QPainter &p,
	const QRect &bounds,
	const QColor &base,
	const QColor &over,
	const QColor &accent,
	float64 opacity);
[[nodiscard]] QImage HighlightRippleMask(QSize size);
[[nodiscard]] QImage RowRippleMask(QSize size);
void PaintRowBackground(
	QPainter &p,
	const QRect &bounds,
	const void *row,
	bool selected,
	const QBrush &base,
	const QColor &over,
	const QColor &accent = {});
void PaintFlatButtonBackground(
	QPainter &p,
	Ui::FlatButton *button,
	const QRect &inner,
	const style::FlatButton &st);

void SetGroupedRowState(QObject *row, GroupedRowState state);
void ClearGroupedRowState(QObject *row);
[[nodiscard]] std::optional<GroupedRowState> LookupGroupedRowState(
	const QObject *row);

[[nodiscard]] GroupedRowColors ComputeGroupedRowColors(
	const QColor &sectionBg,
	const QColor &overBg,
	const QColor &fg,
	bool attention = false);
[[nodiscard]] QRectF GroupedRowCardRect(const QRect &widgetRect);
[[nodiscard]] QPainterPath GroupedRowCardPath(
	const QRect &widgetRect,
	const GroupedRowState &state);

} // namespace Opex
