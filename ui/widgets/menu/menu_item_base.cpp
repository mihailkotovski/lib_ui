// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#include "ui/widgets/menu/menu_item_base.h"

#include "ui/effects/ripple_animation.h"
#include "ui/painter.h"
#include "ui/widgets/menu/menu.h"
#include "styles/palette.h"

#include <QtCore/QPointer>
#include <QtGui/QtEvents>

#include <algorithm>
#include <cmath>

// OpexGram includes
#include "opex/opex_expressive_ui.h"
#include "opex/opex_popup_frost.h"


namespace Ui::Menu {
namespace {

constexpr auto kExpressiveHighlightInsetX = 5;
constexpr auto kExpressiveHighlightInsetY = 1;
constexpr auto kExpressiveHighlightRadius = 9;
constexpr auto kExpressiveSelectionDuration = crl::time(100);
constexpr auto kExpressiveSelectionFromOpacity = 0.35;

[[nodiscard]] QRectF ExpressiveHighlightRect(const QRect &bounds) {
	const auto insetX = float64(style::ConvertScale(kExpressiveHighlightInsetX));
	const auto insetY = float64(style::ConvertScale(kExpressiveHighlightInsetY));
	if (bounds.width() <= 2. * insetX || bounds.height() <= 2. * insetY) {
		return QRectF(bounds);
	}
	return QRectF(bounds).marginsRemoved(
		QMarginsF(insetX, insetY, insetX, insetY));
}

[[nodiscard]] float64 ExpressiveHighlightRadius(const QRectF &highlightRect) {
	const auto desired = float64(style::ConvertScale(kExpressiveHighlightRadius));
	return std::clamp(
		desired,
		0.,
		std::min(highlightRect.width(), highlightRect.height()) * 0.5);
}

[[nodiscard]] float64 ColorLuminance(const QColor &c) {
	return (0.299 * c.redF()) + (0.587 * c.greenF()) + (0.114 * c.blueF());
}

[[nodiscard]] int ColorDistance(const QColor &a, const QColor &b) {
	return std::abs(a.red() - b.red())
		+ std::abs(a.green() - b.green())
		+ std::abs(a.blue() - b.blue());
}

[[nodiscard]] QColor BlendOver(
		const QColor &base,
		const QColor &top,
		float64 alpha) {
	const auto t = std::clamp(alpha, 0., 1.);
	const auto inv = 1. - t;
	return QColor(
		std::clamp(int(std::lround(base.red() * inv + top.red() * t)), 0, 255),
		std::clamp(int(std::lround(base.green() * inv + top.green() * t)), 0, 255),
		std::clamp(int(std::lround(base.blue() * inv + top.blue() * t)), 0, 255));
}

[[nodiscard]] bool IsAttentionMenuStyle(const style::Menu &st) {
	const auto fg = st.itemFg->c;
	const auto fgOver = st.itemFgOver->c;
	const auto matchesAttention = (fg == st::attentionButtonFg->c)
		|| (fgOver == st::attentionButtonFgOver->c);
	const auto differsFromDefault = (fg != st::windowFg->c)
		|| (fgOver != st::windowFgOver->c);
	return matchesAttention && differsFromDefault;
}

[[nodiscard]] QColor ExpressiveHighlightColor(const style::Menu &st) {
	if (!IsAttentionMenuStyle(st)) {
		return st.itemBgOver->c;
	}
	const auto base = st.itemBg->c;
	const auto attentionBg = st::attentionButtonBgOver->c;
	if (attentionBg.alpha() > 0) {
		const auto composited = (attentionBg.alpha() < 255)
			? BlendOver(base, attentionBg, attentionBg.alphaF())
			: attentionBg;
		const auto samePolarity = (ColorLuminance(base) > 0.5)
			== (ColorLuminance(st::windowBg->c) > 0.5);
		if (samePolarity && ColorDistance(composited, base) >= 12) {
			return composited;
		}
	}
	const auto accent = (st.itemFgOver->c.alpha() > 0)
		? st.itemFgOver->c
		: st.itemFg->c;
	return BlendOver(base, accent, 0.11);
}

} // namespace

ItemBase::ItemBase(
	not_null<Menu*> parent,
	const style::Menu &st)
: RippleButton(parent, st.ripple)
, _menu(parent) {
}

void ItemBase::setSelected(
		bool selected,
		TriggeredSource source) {
	if (selected && !isEnabled()) {
		return;
	}
	if (_selected.current() != selected) {
		const auto weak = QPointer<ItemBase>(this);
		const auto wasSelected = _selected.current();
		const auto isOutermost = (_selectionChangeDepth == 0);
		++_selectionChangeDepth;

		setMouseTracking(!selected);
		_lastTriggeredSource = source;
		_selected = selected;
		if (!weak) {
			return;
		}
		--_selectionChangeDepth;

		if (isOutermost) {
			const auto nowSelected = _selected.current();
			if (!nowSelected) {
				_selectionAnimation.stop();
			} else if (!wasSelected) {
				_selectionAnimation.stop();
				if (isExpressivePopup() && !anim::Disabled()) {
					_selectionAnimation.start(
						[=] { update(); },
						kExpressiveSelectionFromOpacity,
						1.,
						kExpressiveSelectionDuration,
						Opex::ExpressiveEffectsFast());
				}
			}
		}

		update();
		if (selected && _selected.current() && focusPolicy() != Qt::NoFocus) {
			setFocus();
			QAccessibleEvent event(this, QAccessible::Focus);
			QAccessible::updateAccessibility(&event);
		}
	}
}

bool ItemBase::isSelected() const {
	return _selected.current();
}

rpl::producer<CallbackData> ItemBase::selects() {
	return _selected.changes(
	) | rpl::map([=](bool selected) -> CallbackData {
		return {
			this,
			y(),
			_lastTriggeredSource,
			_index,
			selected,
			_preventClose,
		};
	});
}

TriggeredSource ItemBase::lastTriggeredSource() const {
	return _lastTriggeredSource;
}

int ItemBase::index() const {
	return _index;
}

void ItemBase::setIndex(int index) {
	_index = index;
}

void ItemBase::setClicked(TriggeredSource source) {
	if (isEnabled()) {
		_lastTriggeredSource = source;
		_clicks.fire({});
	}
}

rpl::producer<CallbackData> ItemBase::clicks() {
	return rpl::merge(
		AbstractButton::clicks() | rpl::to_empty,
		_clicks.events()
	) | rpl::filter([=] {
		return isEnabled() && !AbstractButton::isDisabled();
	}) | rpl::map([=]() -> CallbackData {
		return {
			this,
			y(),
			_lastTriggeredSource,
			_index,
			true,
			_preventClose,
		};
	});
}

rpl::producer<int> ItemBase::minWidthValue() const {
	return _minWidth.value();
}

int ItemBase::minWidth() const {
	return _minWidth.current();
}

void ItemBase::fitToMenuWidth() {
	_menu->widthValue() | rpl::on_next([=](int w) {
		if (w > 0) {
			resize(w, contentHeight());
		}
	}, lifetime());
}

void ItemBase::setMinWidth(int w) {
	_minWidth = w;
}

void ItemBase::setPreventClose(bool prevent) {
	_preventClose = prevent;
}

bool ItemBase::preventClose() const {
	return _preventClose;
}

void ItemBase::finishAnimating() {
	if (_selectionAnimation.animating()) {
		_selectionAnimation.stop();
		update();
	}
	RippleButton::finishAnimating();
}

bool ItemBase::isExpressivePopup() const {
	return _menu
		&& _menu->isPopupMenu()
		&& Opex::GetExpressiveUiConfig().menuHighlight;
}

float64 ItemBase::selectionHighlightOpacity() const {
	if (!isSelected() || !isEnabled()) {
		return 0.;
	}
	if (!isExpressivePopup() || anim::Disabled()) {
		return 1.;
	}
	return std::clamp(_selectionAnimation.value(1.), 0., 1.);
}

void ItemBase::paintPopupBackground(
		QPainter &p,
		const style::Menu &st,
		const QRect &bounds,
		bool selected) const {
	const auto frost = Opex::HasPopupFrost(this);
	if (!isExpressivePopup()) {
		if (frost) {
			if (selected) {
				p.fillRect(bounds, st.itemBgOver);
			}
			return;
		}
		if (selected && st.itemBgOver->c.alpha() < 255) {
			p.fillRect(bounds, st.itemBg);
		}
		p.fillRect(bounds, selected ? st.itemBgOver : st.itemBg);
		return;
	}
	if (!frost) {
		p.fillRect(bounds, st.itemBg);
	}
	const auto opacity = (selected && isEnabled())
		? (isSelected() ? selectionHighlightOpacity() : 1.)
		: 0.;
	if (opacity <= 0. || bounds.isEmpty()) {
		return;
	}
	const auto highlightRect = ExpressiveHighlightRect(bounds);
	const auto radius = ExpressiveHighlightRadius(highlightRect);
	const auto color = ExpressiveHighlightColor(st);
	if (color.alpha() <= 0) {
		return;
	}
	p.save();
	{
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(anim::with_alpha(color, opacity));
		p.drawRoundedRect(highlightRect, radius, radius);
	}
	p.restore();
}

std::optional<QColor> ItemBase::popupRippleColorOverride(
		const style::Menu &st) const {
	if (!isExpressivePopup() || !IsAttentionMenuStyle(st)) {
		return std::nullopt;
	}
	const auto accent = (st.itemFgOver->c.alpha() > 0)
		? st.itemFgOver->c
		: st.itemFg->c;
	return anim::with_alpha(accent, 0.14);
}

QImage ItemBase::prepareRippleMask() const {
	if (!isExpressivePopup() || size().isEmpty()) {
		return Ui::RippleAnimation::RectMask(size());
	}
	const auto highlightRect = ExpressiveHighlightRect(rect());
	const auto radius = ExpressiveHighlightRadius(highlightRect);
	return Ui::RippleAnimation::MaskByDrawer(size(), false, [&](QPainter &p) {
		p.drawRoundedRect(highlightRect, radius, radius);
	});
}

void ItemBase::enableMouseSelecting() {
	enableMouseSelecting(this);
}

void ItemBase::enableMouseSelecting(not_null<RpWidget*> widget) {
	widget->events(
	) | rpl::on_next([=](not_null<QEvent*> e) {
		const auto type = e->type();
		if (((type == QEvent::Leave)
			|| (type == QEvent::Enter)
			|| (type == QEvent::MouseMove))
			&& isEnabled()) {
			const auto leave = (type == QEvent::Leave);
			if (!leave) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
				_menu->setLastMouseGlobal(static_cast<QSinglePointEvent*>(
					e.get())->globalPosition().toPoint());
#else // Qt >= 6.0.0
				_menu->setLastMouseGlobal((type == QEvent::Enter)
					? static_cast<QEnterEvent*>(e.get())->globalPos()
					: static_cast<QMouseEvent*>(e.get())->globalPos());
#endif // Qt < 6.0.0
			}
			if (!_menu->mouseSelectionFrozen()) {
				setSelected(!leave);
			}
		} else if ((type == QEvent::MouseButtonRelease)
			&& isEnabled()
			&& isSelected()) {
			const auto point = mapFromGlobal(QCursor::pos());
			if (!rect().contains(point)) {
				setSelected(false);
			}
		}
	}, lifetime());
}

bool ItemBase::isEnabled() const {
	return QWidget::isEnabled();
}

bool ItemBase::isSeparator() const {
	return false;
}

const QString &ItemBase::text() const {
	return _label;
}

void ItemBase::setText(const QString &text) {
	_label = text;
	accessibilityNameChanged();
}

bool ItemBase::hasSubmenu() const {
	return _hasSubmenu;
}

void ItemBase::setHasSubmenu(bool value) {
	if (_hasSubmenu != value) {
		_hasSubmenu = value;
		auto event = QAccessibleEvent(this, QAccessible::ObjectReorder);
		QAccessible::updateAccessibility(&event);
	}
}

bool ItemBase::isCheckable() const {
	return _checkable;
}

bool ItemBase::isChecked() const {
	return _checkable && _checked;
}

void ItemBase::setCheckable(bool checkable) {
	if (_checkable != checkable) {
		_checkable = checkable;
		accessibilityStateChanged({ .checkable = true, .checked = _checked });
		checkStateChanged();
	}
}

void ItemBase::setChecked(bool checked) {
	if (_checked != checked) {
		_checked = checked;
		if (_checkable) {
			accessibilityStateChanged({ .checked = true });
			checkStateChanged();
		}
	}
}

AccessibilityState ItemBase::accessibilityState() const {
	auto result = RippleButton::accessibilityState();
	result.checkable = isCheckable();
	result.checked = isChecked();
	return result;
}

QStringList ItemBase::accessibilityActionNames() {
	return (isEnabled() && !AbstractButton::isDisabled())
		? QStringList{ QAccessibleActionInterface::pressAction() }
		: QStringList();
}

void ItemBase::accessibilityDoAction(const QString &name) {
	if (name == QAccessibleActionInterface::pressAction()) {
		setClicked(TriggeredSource::Keyboard);
	} else {
		RippleButton::accessibilityDoAction(name);
	}
}

void ItemBase::trigger() {
	if (!isEnabled()) {
		return;
	}
	if (isCheckable()) {
		const auto guard = QPointer(this);
		setChecked(!isChecked());
		if (!guard) {
			return;
		}
	}
	invokeHandler();
}

void ItemBase::setActionTriggered(Fn<void()> callback) {
	_triggered = callback
		? std::make_shared<Fn<void()>>(std::move(callback))
		: nullptr;
}

void ItemBase::invokeHandler() {
	if (const auto callback = _triggered) {
		(*callback)();
	}
}

void ItemBase::keyPressEvent(QKeyEvent *e) {
	e->ignore();
}

void ItemBase::keyReleaseEvent(QKeyEvent *e) {
	e->ignore();
}

void ItemBase::mousePressEvent(QMouseEvent *e) {
	if (!_menu->hasMouseMoved(e->globalPos())) {
		return;
	}
	if (e->button() == Qt::LeftButton) {
		_mousePressed = true;
	}
	RippleButton::mousePressEvent(e);
}

void ItemBase::mouseMoveEvent(QMouseEvent *e) {
	_menu->mouseMoved();
	if (!_menu->hasMouseMoved(e->globalPos())) {
		return;
	}
	if (_mousePressed && _menu && !rect().contains(e->pos())) {
		_menu->handlePressedOutside(e->globalPos());
	}
	RippleButton::mouseMoveEvent(e);
}

void ItemBase::mouseReleaseEvent(QMouseEvent *e) {
	if (!_menu->hasMouseMoved(e->globalPos())) {
		return;
	}
	const auto wasPressed = base::take(_mousePressed);
#ifdef Q_OS_UNIX
	if (isEnabled() && e->button() == Qt::RightButton) {
		setClicked(TriggeredSource::Mouse);
		return;
	}
#endif // Q_OS_UNIX
	const auto isInRect = rect().contains(e->pos());
	if (isInRect
		&& isEnabled()
		&& e->button() == Qt::LeftButton
		&& !wasPressed) {
		//
		setClicked(TriggeredSource::Mouse);
		return;
	}
	if (wasPressed && _menu && !isInRect) {
		_menu->handleMouseRelease(e->globalPos());
	}
	RippleButton::mouseReleaseEvent(e);
}

} // namespace Ui::Menu
