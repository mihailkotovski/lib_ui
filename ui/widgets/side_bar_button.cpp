// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#include "ui/widgets/side_bar_button.h"

#include "ui/effects/ripple_animation.h"
#include "ui/painter.h"
#include "ui/style/style_core_scale.h"
#include "styles/style_widgets.h"

#include <QtGui/QtEvents>
#include <QAccessible>

#include <algorithm>
#include <cmath>

// OpexGram includes
#include "opex/opex_button_icon.h"
#include "opex/opex_expressive_ui.h"

namespace Ui {
namespace {

constexpr auto kMaxLabelLines = 3;
constexpr auto kPremiumLockedOpacity = 0.6;
constexpr auto kActiveIndicatorWidth = 49;
constexpr auto kActiveIndicatorHeight = 32;
constexpr auto kActiveIndicatorMinMarginX = 5;
constexpr auto kPressDuration = crl::time(95);
constexpr auto kReleaseDuration = crl::time(160);

[[nodiscard]] float64 PerceptualLuminance(const QColor &c) {
	return (0.299 * c.redF()) + (0.587 * c.greenF()) + (0.114 * c.blueF());
}

[[nodiscard]] float64 SrgbLinear(float64 channel) {
	return (channel <= 0.03928)
		? (channel / 12.92)
		: std::pow((channel + 0.055) / 1.055, 2.4);
}

[[nodiscard]] float64 RelativeLuminance(const QColor &c) {
	return 0.2126 * SrgbLinear(c.redF())
		+ 0.7152 * SrgbLinear(c.greenF())
		+ 0.0722 * SrgbLinear(c.blueF());
}

[[nodiscard]] float64 ContrastRatio(const QColor &a, const QColor &b) {
	auto l1 = RelativeLuminance(a);
	auto l2 = RelativeLuminance(b);
	if (l1 < l2) {
		std::swap(l1, l2);
	}
	return (l1 + 0.05) / (l2 + 0.05);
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

[[nodiscard]] QColor FlattenOver(const QColor &base, const QColor &overlay) {
	return (overlay.alpha() < 255)
		? BlendOpaque(base, overlay, overlay.alphaF())
		: overlay;
}

[[nodiscard]] int ColorChannelDistance(const QColor &a, const QColor &b) {
	return std::abs(a.red() - b.red())
		+ std::abs(a.green() - b.green())
		+ std::abs(a.blue() - b.blue());
}

[[nodiscard]] QColor ActiveIndicatorColor(const style::SideBarButton &st) {
	auto bg = st.textBg->c;
	bg.setAlpha(255);
	const auto bgActive = FlattenOver(bg, st.textBgActive->c);
	const auto fgActive = FlattenOver(bg, st.textFgActive->c);
	const auto isLight = (PerceptualLuminance(bg) > 0.5);
	auto pill = BlendOpaque(bg, fgActive, isLight ? 0.15 : 0.21);

	if (ContrastRatio(fgActive, pill) < 3.0
		&& ContrastRatio(fgActive, bg) > ContrastRatio(fgActive, pill)) {
		const auto softer = BlendOpaque(bg, fgActive, 0.12);
		if (ColorChannelDistance(softer, bg) >= 28
			&& ContrastRatio(fgActive, softer) > ContrastRatio(fgActive, pill)) {
			pill = softer;
		}
		if (ContrastRatio(fgActive, pill) < 3.0
			&& ColorChannelDistance(bgActive, bg) >= 24
			&& ContrastRatio(fgActive, bgActive) > ContrastRatio(fgActive, pill)) {
			pill = BlendOpaque(bgActive, fgActive, 0.08);
			if (ColorChannelDistance(pill, bg) < 24) {
				pill = bgActive;
			}
		}
	}

	if (ColorChannelDistance(pill, bg) < 30) {
		if (ColorChannelDistance(bgActive, bg) >= 30) {
			pill = bgActive;
		} else {
			const auto contrast = isLight
				? QColor(0x14, 0x1a, 0x22)
				: QColor(0xf2, 0xf6, 0xfc);
			pill = BlendOpaque(bg, contrast, isLight ? 0.12 : 0.16);
		}
	}
	return pill;
}

[[nodiscard]] QColor HoverIndicatorColor(const style::SideBarButton &st) {
	auto bg = st.textBg->c;
	bg.setAlpha(255);
	const auto isLight = (PerceptualLuminance(bg) > 0.5);
	return isLight ? QColor(0, 0, 0, 12) : QColor(255, 255, 255, 14);
}

} // namespace

SideBarButton::SideBarButton(
	not_null<QWidget*> parent,
	const TextWithEntities &title,
	const style::SideBarButton &st,
	Text::MarkedContext context,
	Fn<bool()> paused)
: RippleButton(parent, st.ripple)
, _st(st)
, _text(_st.minTextWidth)
, _paused(paused)
, _context(std::move(context)) {
	_context.repaint = [this] { update(); };
	_text.setMarkedText(
		_st.style,
		title,
		kMarkupTextOptions,
		_context);
	setAttribute(Qt::WA_OpaquePaintEvent);

	style::PaletteChanged(
	) | rpl::on_next([this] {
		_iconCache = _iconCacheActive = QImage();
		_lock.iconCache = _lock.iconCacheActive = QImage();
		update();
	}, lifetime());
}

void SideBarButton::setActive(bool active) {
	if (_active == active) {
		return;
	}
	_active = active;
	if (isPageTab()) {
		// Announce selection via a dedicated selection event (the Windows
		// bridge maps these to UIA_SelectionItem_ElementSelected); a generic
		// state-change event is ignored for the selected state.
		auto event = QAccessibleEvent(
			this,
			active ? QAccessible::SelectionAdd : QAccessible::SelectionRemove);
		QAccessible::updateAccessibility(&event);
	}
	update();
}

AccessibilityState SideBarButton::accessibilityState() const {
	// Merge the base state so plain buttons keep reporting `pressed`. A tab
	// exposes the active one as selected - persistently, independent of
	// keyboard focus. A locked (premium) folder stays a focusable, invokable
	// tab but can never become current, so it isn't selectable.
	auto state = RippleButton::accessibilityState();
	if (isPageTab()) {
		state.selectable = !_lock.locked;
		state.selected = _active;
	}
	return state;
}

void SideBarButton::setBadge(const QString &badge, bool muted) {
	if (_badge.toString() == badge && _badgeMuted == muted) {
		return;
	}
	_badge.setText(_st.badgeStyle, badge);
	_badgeMuted = muted;
	const auto width = badge.isEmpty()
		? 0
		: std::max(_st.badgeHeight, _badge.maxWidth() + 2 * _st.badgeSkip);
	if (_iconCacheBadgeWidth != width) {
		_iconCacheBadgeWidth = width;
		_iconCache = _iconCacheActive = QImage();
	}
	accessibilityNameChanged();
	update();
}

void SideBarButton::setIconOverride(
		const style::icon *iconOverride,
		const style::icon *iconOverrideActive) {
	_iconOverride = iconOverride;
	_iconOverrideActive = iconOverrideActive;
	_iconCache = _iconCacheActive = QImage();
	update();
}

void SideBarButton::setIconPainter(
		Fn<bool(QPainter &, QRect, QColor)> painter) {
	_iconPainter = std::move(painter);
	_iconCache = _iconCacheActive = QImage();
	update();
}

void SideBarButton::setLocked(bool locked) {
	if (_lock.locked == locked) {
		return;
	}
	_lock.locked = locked;
	_iconCache = _iconCacheActive = QImage();
	const auto charFiller = QChar('l');
	const auto count = std::ceil(st::sideBarButtonLockSize.width()
		/ float(_st.style.font->width(charFiller)));
	const auto filler = QString().fill(charFiller, count);
	auto result = TextWithEntities();
	if (_lock.locked) {
		result.append(filler);
	}
	const auto len = _text.length();
	result.append(_text.toTextWithEntities({
		ushort(_lock.locked ? 0 : count),
		ushort(len),
	}));
	_text.setMarkedText(_st.style, result, kMarkupTextOptions, _context);
	update();
}

bool SideBarButton::locked() const {
	return _lock.locked;
}

void SideBarButton::setShowIcon(bool shown) {
	if (_showIcon == shown) {
		return;
	}
	_showIcon = shown;
	finishAnimating();
	update();
}

void SideBarButton::setShowText(bool shown) {
	if (_showText == shown) {
		return;
	}
	_showText = shown;
	finishAnimating();
	_iconCache = _iconCacheActive = QImage();
	if (const auto current = width()) {
		resizeToWidth(current);
	}
	update();
}

void SideBarButton::setExternalActiveIndicator(bool enabled) {
	if (_externalActiveIndicator == enabled) {
		return;
	}
	_externalActiveIndicator = enabled;
	_pressAnimation.stop();
	finishAnimating();
	if (!enabled) {
		_externalIndicatorRect.reset();
	}
	update();
}

void SideBarButton::setExternalIndicatorRect(std::optional<QRectF> rect) {
	if (rect && rect->isEmpty()) {
		rect.reset();
	}
	if (_externalIndicatorRect == rect) {
		return;
	}
	const auto dirtyFor = [&](const std::optional<QRectF> &area) {
		if (!area) {
			return QRect();
		}
		return area->toAlignedRect().adjusted(-2, -2, 2, 2).intersected(
			this->rect());
	};
	const auto oldDirty = dirtyFor(_externalIndicatorRect);
	_externalIndicatorRect = rect;
	const auto newDirty = dirtyFor(_externalIndicatorRect);
	const auto dirty = oldDirty.united(newDirty);
	if (_externalActiveIndicator && !dirty.isEmpty()) {
		update(dirty);
	}
}

QRectF SideBarButton::activeIndicatorRect() const {
	if (!_showIcon || width() <= 0 || height() <= 0) {
		return QRectF();
	}
	const auto minMarginX = style::ConvertScale(kActiveIndicatorMinMarginX);
	const auto maxWidth = std::max(0, width() - 2 * minMarginX);
	const auto pillWidth = float64(std::min(
		style::ConvertScale(kActiveIndicatorWidth),
		maxWidth));
	if (pillWidth <= 0.) {
		return QRectF();
	}
	auto pillHeight = float64(style::ConvertScale(kActiveIndicatorHeight));
	const auto &icon = computeIcon();
	const auto centerY = icon.empty()
		? (height() / 2.)
		: (iconTop() + icon.height() / 2.);
	auto top = centerY - pillHeight / 2.;
	if (_showText) {
		const auto maxBottom = float64(_st.textTop);
		if (maxBottom <= 0.) {
			return QRectF();
		}
		if (pillHeight > maxBottom) {
			pillHeight = maxBottom;
		}
		if (top + pillHeight > maxBottom) {
			top = maxBottom - pillHeight;
		}
	}
	pillHeight = std::min(pillHeight, float64(height()));
	if (pillHeight <= 0.) {
		return QRectF();
	}
	top = std::clamp(top, 0., std::max(0., height() - pillHeight));
	const auto left = (width() - pillWidth) / 2.;
	return QRectF(left, top, pillWidth, pillHeight);
}

int SideBarButton::resizeGetHeight(int newWidth) {
	auto result = _st.minHeight;
	if (!_showText) {
		return result;
	}
	const auto text = std::min(
		_text.countHeight(newWidth - _st.textSkip * 2),
		_st.style.font->height * kMaxLabelLines);
	const auto add = text - _st.style.font->height;
	return result + std::max(add, 0);
}

void SideBarButton::onStateChanged(State was, StateChangeSource source) {
	RippleButton::onStateChanged(was, source);
	const auto pressed = isDown();
	if (Opex::PaintButtonIcon && !pressed && !isOver()) {
		// Let the icon painter see the end of the hover even on a cache hit.
		_iconCache = _iconCacheActive = QImage();
	}
	const auto wasPressed = !!(was & StateFlag::Down);
	if (!_externalActiveIndicator || !_showIcon || wasPressed == pressed) {
		return;
	}
	_pressAnimation.start(
		[this] { update(); },
		_pressAnimation.value(wasPressed ? 1. : 0.),
		pressed ? 1. : 0.,
		pressed ? kPressDuration : kReleaseDuration,
		Opex::ExpressiveEffectsFast());
}

QImage SideBarButton::prepareRippleMask() const {
	if (!_externalActiveIndicator || !_showIcon) {
		return RippleButton::prepareRippleMask();
	}
	const auto pill = activeIndicatorRect();
	const auto radius = pill.height() / 2.;
	return RippleAnimation::MaskByDrawer(size(), false, [&](QPainter &p) {
		p.drawRoundedRect(pill, radius, radius);
	});
}

QPoint SideBarButton::prepareRippleStartPosition() const {
	const auto point = RippleButton::prepareRippleStartPosition();
	if (!_externalActiveIndicator || !_showIcon) {
		return point;
	}
	const auto pill = activeIndicatorRect();
	return pill.contains(point) ? point : pill.center().toPoint();
}

void SideBarButton::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto clip = e->rect();

	const auto useExternalIndicator = _externalActiveIndicator && _showIcon;
	const auto &bg = (_active && !useExternalIndicator)
		? _st.textBgActive
		: _st.textBg;
	p.fillRect(clip, bg);

	if (useExternalIndicator) {
		p.save();
		const auto pill = activeIndicatorRect();
		const auto progress = _pressAnimation.value(isDown() ? 1. : 0.);
		const auto scale = 1. - 0.055 * progress;
		p.translate(pill.center());
		p.scale(scale, scale);
		p.translate(-pill.center());
		const auto clipF = QRectF(clip).adjusted(-1., -1., 1., 1.);
		const auto paintPill = [&](const QRectF &rect, const QColor &color) {
			if (rect.isEmpty() || !rect.intersects(clipF)) {
				return;
			}
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(color);
			const auto radius = rect.height() / 2.;
			p.drawRoundedRect(rect, radius, radius);
			p.setBrush(Qt::NoBrush);
		};
		if (!_active && isOver() && !forceRippled()) {
			paintPill(pill, HoverIndicatorColor(_st));
		}
		if (_externalIndicatorRect) {
			paintPill(*_externalIndicatorRect, ActiveIndicatorColor(_st));
		}
		const auto ripple = anim::with_alpha(_st.textFgActive->c, 0.18);
		paintRipple(p, 0, 0, &ripple);
		p.restore();
	} else {
		paintRipple(p, 0, 0);
	}

	if (_lock.locked) {
		p.setOpacity(kPremiumLockedOpacity);
	}

	if (_showIcon) {
		const auto x = iconLeft();
		const auto y = iconTop();
		if (_iconCacheBadgeWidth || (_lock.locked && !_showText)) {
			validateIconCache();
			auto &image = _active ? _iconCacheActive : _iconCache;
			p.drawImage(x, y, image);
			if (_iconAnimated) {
				image = QImage();
			}
		} else {
			paintIcon(p, QPoint(x, y), width());
		}
	}
	if (_showText) {
		p.setPen(_active ? _st.textFgActive : _st.textFg);
		_text.draw(p, {
			.position = { _st.textSkip, _st.textTop },
			.availableWidth = (width() - 2 * _st.textSkip),
			.align = style::al_top,
			.pausedEmoji = _paused && _paused(),
			.elisionLines = kMaxLabelLines,
		});
	}

	if (_iconCacheBadgeWidth) {
		const auto desiredLeft = width() / 2 + _st.badgePosition.x();
		const auto x = std::min(
			desiredLeft,
			width() - _iconCacheBadgeWidth - st::defaultScrollArea.width);
		const auto y = _st.badgePosition.y();

		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(_active
			? (_badgeMuted ? _st.badgeBgMutedActive : _st.badgeBgActive)
			: (_badgeMuted ? _st.badgeBgMuted : _st.badgeBg));
		const auto r = _st.badgeHeight / 2;
		p.drawRoundedRect(x, y, _iconCacheBadgeWidth, _st.badgeHeight, r, r);

		p.setPen(_st.badgeFg);
		_badge.draw(
			p,
			x + (_iconCacheBadgeWidth - _badge.maxWidth()) / 2,
			y + (_st.badgeHeight - _st.badgeStyle.font->height) / 2,
			width());
	}

	if (_lock.locked) {
		validateLockIconCache();

		const auto &icon = _active ? _lock.iconCacheActive : _lock.iconCache;
		const auto size = icon.size() / style::DevicePixelRatio();
		if (_showText) {
			const auto lineWidths = _text.countLineWidths(
				width() - 2 * _st.textSkip,
				{ .reserve = kMaxLabelLines });
			if (lineWidths.empty()) {
				return;
			}
			p.translate(
				(width() - lineWidths.front()) / 2.,
				_st.textTop + (_st.style.font->height - size.height()) / 2.);
			p.setOpacity(1.);
			p.fillRect(QRect(QPoint(), size), bg);
			p.setOpacity(kPremiumLockedOpacity);
			p.translate(-_st.style.font->spacew / 2., 0);
		} else {
			const auto &folder = computeIcon();
			const auto shift = st::sideBarButtonLockCornerShift;
			p.translate(
				iconLeft() + folder.width() - shift - size.width() / 2,
				iconTop() + folder.height() - shift - size.height() / 2);
		}
		p.drawImage(0, 0, icon);
	}
}

const style::icon &SideBarButton::computeIcon() const {
	return _active
		? (_iconOverrideActive
			? *_iconOverrideActive
			: !_st.iconActive.empty()
			? _st.iconActive
			: _iconOverride
			? *_iconOverride
			: _st.icon)
		: _iconOverride
		? *_iconOverride
		: _st.icon;
}

int SideBarButton::iconLeft() const {
	return (_st.iconPosition.x() < 0)
		? (width() - computeIcon().width()) / 2
		: _st.iconPosition.x();
}

int SideBarButton::iconTop() const {
	return (_st.iconPosition.y() < 0)
		? (height() - computeIcon().height()) / 2
		: _st.iconPosition.y();
}

void SideBarButton::paintIcon(
		QPainter &p,
		QPoint position,
		int outerWidth) {
	const auto &icon = computeIcon();
	const auto color = _active ? _st.textFgActive : _st.textFg;
	const auto rect = style::rtlrect(
		QRect(position, icon.size()),
		outerWidth);
	_iconAnimated = false;
	if (!_iconPainter || !_iconPainter(p, rect, color->c)) {
		_iconAnimated = Opex::TryPaintButtonIcon(
			this,
			p,
			icon,
			position,
			isOver());
		if (!_iconAnimated) {
			icon.paint(p, position, outerWidth);
		}
	}
}

void SideBarButton::validateIconCache() {
	Expects(_st.iconPosition.x() < 0);

	auto &image = _active ? _iconCacheActive : _iconCache;
	if (!image.isNull()
		&& !_iconPainter
		&& (!Opex::PaintButtonIcon || (!isOver() && !isDown()))) {
		return;
	}
	const auto &icon = computeIcon();
	if (image.isNull()) {
		const auto ratio = style::DevicePixelRatio();
		image = QImage(
			icon.size() * ratio,
			QImage::Format_ARGB32_Premultiplied);
		image.setDevicePixelRatio(ratio);
	}
	image.fill(Qt::transparent);
	{
		auto p = QPainter(&image);
		paintIcon(p, QPoint(), icon.width());
		p.setCompositionMode(QPainter::CompositionMode_Source);
		auto hq = PainterHighQualityEnabler(p);
		if (_iconCacheBadgeWidth) {
			p.setBrush(Qt::transparent);
			auto pen = QPen(Qt::transparent);
			pen.setWidth(2 * _st.badgeStroke);
			p.setPen(pen);
			const auto desiredLeft = (width() / 2) + _st.badgePosition.x();
			const auto pillLeft = std::min(
				desiredLeft,
				width() - _iconCacheBadgeWidth - st::defaultScrollArea.width);
			const auto x = pillLeft - iconLeft();
			const auto y = _st.badgePosition.y() - iconTop();
			const auto r = _st.badgeHeight / 2.;
			p.drawRoundedRect(
				x,
				y,
				_iconCacheBadgeWidth,
				_st.badgeHeight,
				r,
				r);
		}
		if (_lock.locked && !_showText) {
			p.setPen(Qt::NoPen);
			p.setBrush(Qt::transparent);
			const auto shift = st::sideBarButtonLockCornerShift;
			const auto radius = (st::sideBarButtonLockSize.height() / 2)
				+ _st.badgeStroke;
			p.drawEllipse(
				QPoint(icon.width() - shift, icon.height() - shift),
				radius,
				radius);
		}
	}
}

void SideBarButton::validateLockIconCache() {
	if (!(_active ? _lock.iconCacheActive : _lock.iconCache).isNull()) {
		return;
	}
	(_active ? _lock.iconCacheActive : _lock.iconCache)
		= SideBarLockIcon(_st.textFg);
}

QImage SideBarLockIcon(const style::color &fg) {
	const auto &size = st::sideBarButtonLockSize;
	const auto arcPen = QPen(
		fg,
		// Use a divider to get 1.5.
		st::sideBarButtonLockPenWidth
			/ float64(st::sideBarButtonLockPenWidthDivider),
		Qt::SolidLine,
		Qt::SquareCap,
		Qt::RoundJoin);
	auto image = QImage(
		size * style::DevicePixelRatio(),
		QImage::Format_ARGB32_Premultiplied);
	image.setDevicePixelRatio(style::DevicePixelRatio());
	image.fill(Qt::transparent);
	{
		auto p = QPainter(&image);
		auto hq = PainterHighQualityEnabler(p);

		const auto &arcOffset = st::sideBarButtonLockArcOffset;
		const auto arcWidth = size.width() - arcOffset * 2;
		const auto &arcHeight = st::sideBarButtonLockArcHeight;

		const auto blockRectWidth = size.width();
		const auto blockRectHeight = st::sideBarButtonLockBlockHeight;
		const auto blockRectTop = size.height() - blockRectHeight;

		const auto blockRect = QRectF(
			(size.width() - blockRectWidth) / 2,
			blockRectTop,
			blockRectWidth,
			blockRectHeight);
		const auto lineHeight = -(blockRect.y() - arcHeight)
			+ arcPen.width() / 2.;

		p.setPen(Qt::NoPen);
		p.setBrush(fg);
		{
			p.drawRoundedRect(blockRect, 2, 2);
		}

		p.translate(size.width() - arcOffset, blockRect.y());

		p.setPen(arcPen);
		const auto rLine = QLineF(0, 0, 0, lineHeight);
		const auto lLine = rLine.translated(-arcWidth, 0);
		p.drawLine(rLine);
		p.drawLine(lLine);

		p.drawArc(
			-arcWidth,
			-arcHeight - arcPen.width() / 2.,
			arcWidth,
			arcHeight * 2,
			0,
			180 * 16);
	}
	return image;
}

} // namespace Ui
