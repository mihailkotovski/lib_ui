#pragma once

#include <rpl/producer.h>

class QPainter;
class QPoint;
class QRect;
class QWidget;

namespace style {
struct ScrollArea;
} // namespace style

namespace Opex {

enum class ScrollBarStyle {
	Edge,
	Slider,
	Classic,
};

enum class ScrollBarSpace {
	Always,
	Expand,
};

struct ScrollBarConfig {
	ScrollBarStyle style = ScrollBarStyle::Edge;
	ScrollBarSpace space = ScrollBarSpace::Always;

	friend inline bool operator==(
		const ScrollBarConfig &,
		const ScrollBarConfig &) = default;
};

struct ScrollBarState {
	bool vertical = true;
	bool scrollable = false;
	bool active = false;
	bool dragged = false;
};

struct ScrollBarOpacity {
	double shown = 0.;
	double over = 0.;
	double highlight = 0.;
};

[[nodiscard]] const ScrollBarConfig &GetScrollBarConfig();
void SetScrollBarConfig(const ScrollBarConfig &config);

// The scroll area must be the parent of the bar.
void UpdateScrollBarState(QWidget *bar, ScrollBarState state);

// Returns false if the default scroll bar should be painted.
[[nodiscard]] bool PaintScrollBar(
	QWidget *bar,
	const style::ScrollArea &st,
	bool vertical,
	const QRect &area,
	const QRect &thumb,
	ScrollBarOpacity opacity);
[[nodiscard]] bool ScrollThumbContains(
	const QRect &thumb,
	QPoint position,
	bool vertical);

// Keeps the space even while the content is short, so that it doesn't jump,
// but gives it away when the scroll area is narrower than minimalWidth.
void ReserveScrollSpace(QWidget *scroll, int minimalWidth);

// Space the cards inside a scroll area should leave for its scroll bar.
[[nodiscard]] int ScrollSpace(const QWidget *inside);
[[nodiscard]] int RowScrollSpace(const QWidget *inside);

} // namespace Opex
