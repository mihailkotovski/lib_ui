// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#include "ui/widgets/pill_tabs.h"

#include "ui/widgets/buttons.h"
#include "ui/qt_object_factory.h"
#include "ui/painter.h"
#include "ui/rect.h"
#include "styles/style_widgets.h"

// OpexGram includes
#include "opex/opex_expressive_ui.h"

#include <QtCore/QEvent>
#include <QtCore/QtMath>

#include <algorithm>
#include <cmath>

namespace Ui {

PillTabs::PillTabs(
	QWidget *parent,
	const std::vector<QString> &labels,
	int activeIndex,
	const style::PillTabs &st)
: RpWidget(parent)
, _st(st)
, _labels(labels)
, _activeIndex(activeIndex) {
	resize(0, _st.height);

	if (_activeIndex > 0 && _activeIndex < int(_labels.size())) {
		// Compute initial position without animation.
		// Will be corrected on first resize.
		_animatedPosition = 0.;
	}

	setupButtons();

	paintRequest(
	) | rpl::on_next([=] {
		paint();
	}, lifetime());
	Opex::ExpressiveUiConfigChanges(
	) | rpl::on_next([=] {
		update();
	}, lifetime());
}

void PillTabs::setActiveIndex(int index) {
	if (index < 0 || index >= int(_labels.size())) {
		return;
	}
	if (_activeIndex == index) {
		return;
	}
	const auto m = _shadowMargins;
	const auto bw = _st.borderWidth;
	const auto innerWidth = width() - rect::m::sum::h(m) - 2 * bw;
	const auto tabWidth = float64(innerWidth) / int(_labels.size());
	const auto targetPos = index * tabWidth;
	const auto expressive = Opex::GetExpressiveUiConfig().morphButtons;
	const auto duration = expressive
		? std::max(_st.duration, 320)
		: _st.duration;
	_animation.stop();
	_animation.start(
		[=](float64 v) {
			_animatedPosition = v;
			update();
		},
		_animatedPosition,
		targetPos,
		duration,
		expressive ? Opex::ExpressiveSpatialFast() : anim::easeOutQuint);
	if (expressive) {
		_slidePhase.start(
			[=] { update(); },
			0.,
			1.,
			duration,
			anim::linear);
	} else {
		_slidePhase.stop();
	}
	_activeIndex = index;
	_activeIndexChanges.fire_copy(index);
}

void PillTabs::setPressedIndex(int index) {
	if (_pressedIndex == index) {
		return;
	}
	const auto wasPressed = (_pressedIndex >= 0);
	_pressedIndex = index;
	if (index >= 0) {
		_lastPressedIndex = index;
	}
	if (!Opex::GetExpressiveUiConfig().morphButtons) {
		_pressAnimation.stop();
		return;
	}
	const auto nowPressed = (_pressedIndex >= 0);
	const auto current = _pressAnimation.value(wasPressed ? 1. : 0.);
	_pressAnimation.start(
		[=] { update(); },
		current,
		nowPressed ? 1. : 0.,
		nowPressed ? 110 : 260,
		nowPressed
			? Opex::ExpressiveEffectsFast()
			: Opex::ExpressiveSpatialFast());
}

void PillTabs::setShowProgress(float64 progress, float64 opacity) {
	_showProgress = progress;
	_showOpacity = opacity;
	update();
}

void PillTabs::setShadow(const style::BoxShadow &st) {
	_shadow.emplace(st);
	_shadowMargins = _shadow->extend();
	update();
}

QMargins PillTabs::shadowExtend() const {
	return _shadow ? _shadow->extend() : QMargins();
}

int PillTabs::activeIndex() const {
	return _activeIndex;
}

rpl::producer<int> PillTabs::activeIndexChanges() const {
	return _activeIndexChanges.events();
}

void PillTabs::setupButtons() {
	const auto count = int(_labels.size());
	for (auto i = 0; i < count; ++i) {
		const auto btn = CreateChild<AbstractButton>(this);
		btn->setClickedCallback([=] {
			setActiveIndex(i);
		});
		btn->events(
		) | rpl::on_next([=](not_null<QEvent*> e) {
			const auto type = e->type();
			if (type == QEvent::MouseButtonPress) {
				setPressedIndex(i);
			} else if (type == QEvent::MouseButtonRelease
				|| type == QEvent::Leave) {
				if (_pressedIndex == i) {
					setPressedIndex(-1);
				}
			}
		}, btn->lifetime());
		sizeValue(
		) | rpl::on_next([=](QSize size) {
			const auto inner = Rect(size) - _shadowMargins;
			const auto tabWidth = inner.width() / count;
			btn->setGeometry(
				inner.x() + i * tabWidth,
				inner.y(),
				tabWidth,
				inner.height());
			if (i == _activeIndex && !_animation.animating()) {
				const auto bw = _st.borderWidth;
				_animatedPosition = i
					* (float64(inner.width() - 2 * bw) / count);
			}
		}, btn->lifetime());
	}
}

void PillTabs::paint() {
	if (!width() || !height()) {
		return;
	}
	auto p = QPainter(this);
	if (_showOpacity < 1.) {
		p.setOpacity(_showOpacity);
	}
	auto hq = PainterHighQualityEnabler(p);

	const auto r = rect() - _shadowMargins;
	const auto h = _st.height;
	const auto radius = h / 2.;
	const auto count = int(_labels.size());

	if (_showProgress < 1.) {
		const auto visibleWidth = int(r.width() * _showProgress);
		const auto visibleRect = QRect(r.x(), r.y(), visibleWidth, h);

		if (_shadow && visibleWidth > 0) {
			_shadow->paint(p, visibleRect, radius);
		}

		auto contentClip = QPainterPath();
		contentClip.addRoundedRect(
			QRectF(r.x(), r.y(), visibleWidth, h),
			radius,
			radius);
		p.setClipPath(contentClip);
	} else if (_shadow) {
		_shadow->paint(p, r, radius);
	}

	// Background border (outer frame).
	const auto bw = _st.borderWidth;
	p.setPen(Qt::NoPen);
	p.setBrush(_st.bgBorder);
	p.drawRoundedRect(QRectF(r), radius, radius);

	// Inner area (inside border).
	const auto ir = QRectF(
		r.x() + bw,
		r.y() + bw,
		r.width() - 2 * bw,
		r.height() - 2 * bw);
	const auto iradius = radius - bw;
	const auto tabWidth = ir.width() / count;

	// Background fill.
	const auto sameTrackAndPill = (_st.bg->c.alpha() == 0)
		&& (_st.bgBorder->c == _st.bgActive->c);
	if (!sameTrackAndPill) {
		p.setBrush(_st.bg);
		p.drawRoundedRect(ir, iradius, iradius);
	}

	auto activePillBrush = QBrush(_st.bgActive->c);
	if (sameTrackAndPill) {
		// Upstream defaultPillTabs sets bg=transparent and bgBorder==bgActive,
		// making the active pill invisible on the track; tint with fgActive.
		auto tint = _st.fgActive->c;
		tint.setAlphaF(0.20);
		activePillBrush = QBrush(tint);
	}

	// Active pill (with overlap into neighbors).
	const auto overlap = bw;
	const auto expressive = Opex::GetExpressiveUiConfig().morphButtons;
	const auto pressRaw = expressive
		? _pressAnimation.value((_pressedIndex >= 0) ? 1. : 0.)
		: 0.;
	const auto press = std::clamp(pressRaw, 0., 1.15);
	const auto slideWave = (expressive && _slidePhase.animating())
		? std::sin(M_PI * std::clamp(_slidePhase.value(1.), 0., 1.))
		: 0.;

	// Subtle tonal squircle preview when pressing an inactive tab.
	if (expressive
		&& press > 0.01
		&& _lastPressedIndex >= 0
		&& _lastPressedIndex < count
		&& _lastPressedIndex != _activeIndex) {
		const auto pLeft = ir.x() + _lastPressedIndex * tabWidth;
		auto previewRect = QRectF(pLeft, ir.y(), tabWidth, ir.height());
		const auto insetX = previewRect.width() * 0.025 * press;
		const auto insetY = previewRect.height() * 0.05 * press;
		previewRect.adjust(insetX, insetY, -insetX, -insetY);
		const auto previewR = std::max(
			4.,
			iradius * (1. - 0.42 * press));
		p.save();
		p.setOpacity(p.opacity() * 0.48 * std::clamp(press, 0., 1.));
		p.setBrush(activePillBrush);
		p.drawRoundedRect(previewRect, previewR, previewR);
		p.restore();
	}

	const auto stretch = expressive ? (slideWave * std::min(tabWidth * 0.08, 4.5)) : 0.;
	const auto pillLeft = std::max(
		ir.x(),
		ir.x() + _animatedPosition - overlap - stretch * 0.5);
	const auto pillRight = std::min(
		ir.x() + ir.width(),
		ir.x() + _animatedPosition + tabWidth + overlap + stretch * 0.5);
	auto activePillRect = QRectF(
		pillLeft,
		ir.y(),
		std::max(0., pillRight - pillLeft),
		ir.height());
	auto activePillRadius = iradius;
	if (expressive) {
		const auto pressOnActive = (_lastPressedIndex == _activeIndex)
			? press
			: 0.;
		const auto morphFactor = std::clamp(
			std::max(pressOnActive, slideWave * 0.72),
			0.,
			1.1);
		if (pressOnActive > 0.005) {
			const auto insetX = activePillRect.width() * 0.022 * pressOnActive;
			const auto insetY = activePillRect.height() * 0.045 * pressOnActive;
			activePillRect.adjust(insetX, insetY, -insetX, -insetY);
		}
		activePillRadius = std::max(
			4.,
			(activePillRect.height() * 0.5) * (1. - 0.44 * morphFactor));
	}
	p.setBrush(activePillBrush);
	p.drawRoundedRect(
		activePillRect,
		activePillRadius,
		activePillRadius);

	// Text.
	p.setFont(_st.textStyle.font);
	for (auto i = 0; i < count; ++i) {
		const auto active = (_activeIndex == i);
		p.setPen(active ? _st.fgActive : _st.fg);
		const auto left = int(std::round(r.x() + i * (r.width() / count)));
		const auto right = int(std::round(
			r.x() + (i + 1) * (r.width() / count)));
		const auto textRect = QRect(left, r.y(), right - left, h);
		const auto elided = _st.textStyle.font->elided(
			_labels[i],
			textRect.width() - h);
		const auto scaleText = (expressive
			&& press > 0.01
			&& i == _lastPressedIndex);
		if (scaleText) {
			p.save();
			const auto center = QRectF(textRect).center();
			const auto s = 1. - 0.032 * press;
			p.translate(center);
			p.scale(s, s);
			p.translate(-center);
		}
		p.drawText(textRect, elided, style::al_center);
		if (scaleText) {
			p.restore();
		}
	}
}

} // namespace Ui
