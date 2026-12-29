// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#include "ui/widgets/buttons.h"

#include "ui/effects/ripple_animation.h"
#include "ui/effects/cross_animation.h"
#include "ui/effects/numbers_animation.h"
#include "ui/image/image_prepare.h"
#include "ui/text/text_utilities.h"
#include "ui/widgets/checkbox.h"
#include "ui/painter.h"
#include "ui/rect.h"
#include "ui/qt_object_factory.h"
#include "ui/round_rect.h"
#include "styles/palette.h"

#include <QtGui/QtEvents>

// OpexGram includes
#include "opex/opex_button_icon.h"
#include "opex/opex_expressive_ui.h"
#include "opex/opex_scroll_bar.h"

#include <algorithm>
#include <cmath>

namespace Ui {
namespace {

constexpr auto kPressDuration = crl::time(120);
constexpr auto kMinPressDuration = crl::time(70);
constexpr auto kReleaseDuration = crl::time(180);
constexpr auto kWaveDuration = crl::time(270);
constexpr auto kWaveFadeIn = crl::time(55);
constexpr auto kPressedRadiusRatio = 12. / 17.;

[[nodiscard]] float64 SmoothStep(float64 t) {
	return t * t * (3. - 2. * t);
}

class SimpleRippleButton : public RippleButton {
public:
	using RippleButton::RippleButton;

protected:
	QPoint prepareRippleStartPosition() const override final {
		const auto result = mapFromGlobal(QCursor::pos());
		return rect().contains(result)
			? result
			: DisabledRippleStartPosition();
	}

};

class SimpleSettingsButton final : public SimpleRippleButton {
public:
	using SimpleRippleButton::SimpleRippleButton;

protected:
	QImage prepareRippleMask() const override {
		return Opex::RowRippleMask(
			size(),
			Opex::RowScrollSpace(this));
	}

};

class SimpleCircleButton final : public SimpleRippleButton {
public:
	using SimpleRippleButton::SimpleRippleButton;

protected:
	QImage prepareRippleMask() const override final {
		return RippleAnimation::EllipseMask(size());
	}

};

class SimpleRoundButton final : public SimpleRippleButton {
public:
	using SimpleRippleButton::SimpleRippleButton;

protected:
	QImage prepareRippleMask() const override final {
		return RippleAnimation::RoundRectMask(size(), st::buttonRadius);
	}

};

} // namespace

LinkButton::LinkButton(
	QWidget *parent,
	const QString &text,
	const style::LinkButton &st)
: AbstractButton(parent)
, _st(st)
, _text(text)
, _textWidth(st.font->width(_text)) {
	resizeToText();
	setCursor(style::cur_pointer);
}

void LinkButton::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);

	const auto &font = (isOver() ? _st.overFont : _st.font);
	const auto pen = _textFgOverride.has_value()
		? QPen(*_textFgOverride)
		: isOver()
		? _st.overColor
		: _st.color;
	p.setFont(font);
	p.setPen(pen);
	const auto left = _st.padding.left();
	const auto top = _st.padding.top() + font->ascent;
	if (width() < naturalWidth()) {
		const auto available = width() - left - _st.padding.right();
		p.drawText(left, top, font->elided(_text, available));
	} else {
		p.drawText(left, top, _text);
	}
}

void LinkButton::setText(const QString &text) {
	_text = text;
	_textWidth = _st.font->width(_text);
	accessibilityNameChanged();
	resizeToText();
	update();
}

void LinkButton::resizeToText() {
	setNaturalWidth(_st.padding.left() + _textWidth + _st.padding.right());
}

int LinkButton::resizeGetHeight(int newWidth) {
	return _st.padding.top() + _st.font->height + _st.padding.bottom();
}

void LinkButton::setColorOverride(std::optional<QColor> textFg) {
	_textFgOverride = textFg;
	update();
}

void LinkButton::onStateChanged(State was, StateChangeSource source) {
	update();
}

RippleButton::RippleButton(QWidget *parent, const style::RippleAnimation &st)
: AbstractButton(parent)
, _st(st) {
}

void RippleButton::clearState() {
	AbstractButton::clearState();
	finishAnimating();
}

void RippleButton::finishAnimating() {
	if (_ripple) {
		_ripple.reset();
		update();
	}
}

void RippleButton::setForceRippled(
		bool rippled,
		anim::type animated) {
	if (_forceRippled != rippled) {
		_forceRippled = rippled;
		if (_forceRippled) {
			_forceRippledSubscription = style::PaletteChanged(
			) | rpl::filter([=] {
				return _ripple != nullptr;
			}) | rpl::on_next([=] {
				_ripple->forceRepaint();
			});
			ensureRipple();
			if (_ripple->empty()) {
				_ripple->addFading();
			} else {
				_ripple->lastUnstop();
			}
		} else {
			if (_ripple) {
				_ripple->lastStop();
			}
			_forceRippledSubscription.destroy();
		}
	}
	if (animated == anim::type::instant && _ripple) {
		_ripple->lastFinish();
	}
	update();
}

void RippleButton::paintRipple(
		QPainter &p,
		const QPoint &point,
		const QColor *colorOverride) {
	paintRipple(p, point.x(), point.y(), colorOverride);
}

void RippleButton::paintRipple(QPainter &p, int x, int y, const QColor *colorOverride) {
	if (_ripple) {
		_ripple->paint(p, x, y, width(), colorOverride);
		if (_ripple->empty()) {
			_ripple.reset();
		}
	}
}

void RippleButton::onStateChanged(State was, StateChangeSource source) {
	update();

	auto wasDown = static_cast<bool>(was & StateFlag::Down);
	auto down = isDown();
	if (!_st.showDuration || down == wasDown || _forceRippled) {
		return;
	}

	if (down && (source == StateChangeSource::ByPress)) {
		// Start a ripple only from mouse press.
		auto position = prepareRippleStartPosition();
		if (position != DisabledRippleStartPosition()) {
			ensureRipple();
			_ripple->add(position);
		}
	} else if (!down && _ripple) {
		// Finish ripple anyway.
		_ripple->lastStop();
	}
}

void RippleButton::ensureRipple() {
	if (!_ripple) {
		_ripple = std::make_unique<RippleAnimation>(_st, prepareRippleMask(), [this] { update(); });
	}
}

QImage RippleButton::prepareRippleMask() const {
	if (Opex::GetExpressiveUiConfig().rowHighlight
		&& dynamic_cast<const SettingsButton*>(this)
		&& !Opex::LookupGroupedRowState(this)) {
		return Opex::HighlightRippleMask(
			size(),
			Opex::ScrollSpace(this));
	}
	return RippleAnimation::RectMask(size());
}

QPoint RippleButton::prepareRippleStartPosition() const {
	return mapFromGlobal(QCursor::pos());
}

RippleButton::~RippleButton() = default;

FlatButton::FlatButton(
	QWidget *parent,
	const QString &text,
	const style::FlatButton &st)
: RippleButton(parent, st.ripple)
, _text(text)
, _st(st) {
	if (_st.width < 0) {
		_width = textWidth() - _st.width;
	} else if (!_st.width) {
		_width = textWidth() + _st.height - _st.font->height;
	} else {
		_width = _st.width;
	}
	resize(_width, _st.height);
}

void FlatButton::setText(const QString &text) {
	_text = text;
	accessibilityNameChanged();
	update();
}

void FlatButton::setWidth(int w) {
	_width = w;
	if (_width < 0) {
		_width = textWidth() - _st.width;
	} else if (!_width) {
		_width = textWidth() + _st.height - _st.font->height;
	}
	resize(_width, height());
}

void FlatButton::setColorOverride(std::optional<QColor> color) {
	_colorOverride = color;
	update();
}

int32 FlatButton::textWidth() const {
	return _st.font->width(_text);
}

void FlatButton::onStateChanged(State was, StateChangeSource source) {
	RippleButton::onStateChanged(was, source);
	update();
}

void FlatButton::paintEvent(QPaintEvent *e) {
	QPainter p(this);

	const auto inner = QRect(0, height() - _st.height, width(), _st.height);
	p.fillRect(inner, isOver() ? _st.overBgColor : _st.bgColor);

	paintRipple(p, 0, 0);

	p.setFont(isOver() ? _st.overFont : _st.font);
	p.setRenderHint(QPainter::TextAntialiasing);
	if (_colorOverride) {
		p.setPen(*_colorOverride);
	} else {
		p.setPen(isOver() ? _st.overColor : _st.color);
	}

	const auto textRect = inner.marginsRemoved(
		_textMargins
	).marginsRemoved(
		{ 0, _st.textTop, 0, 0 }
	);
	p.drawText(textRect, _text, style::al_top);
}

void FlatButton::setTextMargins(QMargins margins) {
	_textMargins = margins;
	update();
}

struct RoundButton::Press {
	Animations::Simple elapsed;
	QPoint origin;
	float64 from = 0.;
	crl::time releaseAt = 0;

	void release(Fn<void()> update) {
		// A quick tap still shows the press without delaying the click.
		const auto now = crl::time(age());
		releaseAt = std::max(now, kMinPressDuration);
		const auto end = releaseAt + kReleaseDuration;
		elapsed.start(std::move(update), now, end, end - now);
	}

	[[nodiscard]] float64 age() const {
		return elapsed.value(releaseAt
			? releaseAt + kReleaseDuration
			: kWaveDuration);
	}

	[[nodiscard]] float64 releaseProgress() const {
		return releaseAt
			? std::clamp((age() - releaseAt) / kReleaseDuration, 0., 1.)
			: 0.;
	}

	[[nodiscard]] float64 pressure() const {
		const auto held = releaseAt ? std::min(age(), float64(releaseAt)) : age();
		const auto progress = SmoothStep(std::min(held / kPressDuration, 1.));
		const auto value = from + (1. - from) * progress;
		return value * (1. - anim::easeOutCubic(1., releaseProgress()));
	}

	void paintWave(
			QPainter &p,
			const QPainterPath &path,
			const QRect &rect,
			QColor color) const {
		const auto t = std::min(age() / kWaveDuration, 1.);
		const auto fade = std::min(age() / kWaveFadeIn, 1.);
		const auto opacity = anim::easeOutCubic(1., fade)
			* (1. - SmoothStep(releaseProgress()));
		if (!opacity || !color.alpha()) {
			return;
		}
		const auto offset = origin - rect.topLeft();
		const auto x = std::max(offset.x(), rect.width() - offset.x());
		const auto y = std::max(offset.y(), rect.height() - offset.y());
		const auto radius = std::hypot(x, y) * anim::easeOutCubic(1.7, t);
		auto wave = QRadialGradient(origin, radius);
		color.setAlphaF(color.alphaF() * 0.12 * opacity);
		wave.setColorAt(0., color);
		color.setAlphaF(color.alphaF() * 0.9);
		wave.setColorAt(0.52, color);
		color.setAlpha(0);
		wave.setColorAt(1., color);
		const auto hq = PainterHighQualityEnabler(p);
		p.fillPath(path, wave);
	}
};

RoundButton::RoundButton(
	QWidget *parent,
	rpl::producer<QString> text,
	const style::RoundButton &st)
: RippleButton(parent, st.ripple)
, _textFull(std::move(text) | rpl::map(Text::WithEntities))
, _st(st)
, _roundRect(st.radius ? st.radius : st::buttonRadius, _st.textBg)
, _roundRectOver(st.radius ? st.radius : st::buttonRadius, _st.textBgOver)
, _fullRadius(st.fullRadius) {
	_textFull.value(
	) | rpl::on_next([=](const TextWithEntities &text) {
		accessibilityNameChanged();
		resizeToText(text);
	}, lifetime());
	Opex::ExpressiveUiConfigChanges(
	) | rpl::on_next([=] {
		_press.reset();
		update();
	}, lifetime());
}

void RoundButton::onStateChanged(State was, StateChangeSource source) {
	const auto wasDown = static_cast<bool>(was & StateFlag::Down);
	const auto down = isDown();
	if (!Opex::GetExpressiveUiConfig().morphButtons
		|| isDisabled()
		|| source == StateChangeSource::ByUser) {
		_press.reset();
	} else if (down && !wasDown) {
		const auto from = _press ? _press->pressure() : 0.;
		_press = std::make_unique<Press>();
		_press->from = from;
		const auto pos = mapFromGlobal(QCursor::pos());
		_press->origin = rect().contains(pos) ? pos : rect().center();
		if (!anim::Disabled()) {
			_press->elapsed.start(
				[this] { update(); },
				0.,
				kWaveDuration,
				kWaveDuration);
		}
	} else if (!down && wasDown && _press) {
		if (anim::Disabled()) {
			_press.reset();
		} else {
			_press->release([this] { update(); });
		}
	}
	RippleButton::onStateChanged(was, source);
}

void RoundButton::setTextTransform(RoundButtonTextTransform transform) {
	_transform = transform;
	resizeToText(_textFull.current());
}

void RoundButton::setText(rpl::producer<QString> text) {
	_textFull = std::move(text) | rpl::map(Text::WithEntities);
}

void RoundButton::setText(rpl::producer<TextWithEntities> text) {
	_textFull = std::move(text);
}

void RoundButton::setContext(const Text::MarkedContext &context) {
	_context = context;
	resizeToText(_textFull.current());
}

void RoundButton::setNumbersText(const QString &numbersText, int numbers) {
	if (numbersText.isEmpty()) {
		_numbers.reset();
	} else {
		if (!_numbers) {
			const auto &font = _st.style.font;
			_numbers = std::make_unique<NumbersAnimation>(font, [this] {
				numbersAnimationCallback();
			});
		}
		_numbers->setText(numbersText, numbers);
	}
	resizeToText(_textFull.current());
}

void RoundButton::setWidthChangedCallback(Fn<void()> callback) {
	if (!_numbers) {
		const auto &font = _st.style.font;
		_numbers = std::make_unique<NumbersAnimation>(font, [this] {
			numbersAnimationCallback();
		});
	}
	_numbers->setWidthChangedCallback(std::move(callback));
}

void RoundButton::setBrushOverride(std::optional<QBrush> brush) {
	_brushOverride = std::move(brush);
	update();
}

void RoundButton::setRippleOverride(std::optional<QColor> color) {
	_rippleOverride = std::move(color);
	update();
}

void RoundButton::setPenOverride(std::optional<QPen> pen) {
	_penOverride = std::move(pen);
	update();
}

void RoundButton::setTextFgOverride(std::optional<QColor> textFg) {
	_textFgOverride = std::move(textFg);
	update();
}

void RoundButton::setIconOverride(const style::icon *icon) {
	_iconOverride = icon;
	update();
}

void RoundButton::finishNumbersAnimation() {
	if (_numbers) {
		_numbers->finishAnimating();
	}
}

void RoundButton::numbersAnimationCallback() {
	resizeToText(_textFull.current());
}

void RoundButton::setFullWidth(int newFullWidth) {
	_fullWidthOverride = newFullWidth;
	resizeToText(_textFull.current());
}

void RoundButton::setFullRadius(bool enabled) {
	_fullRadius = enabled;
	update();
}

void RoundButton::setCornerRadii(
		int topLeft,
		int topRight,
		int bottomLeft,
		int bottomRight) {
	_cornerRadii = { { topLeft, topRight, bottomLeft, bottomRight } };
	update();
}

void RoundButton::resizeToText(const TextWithEntities &text) {
	if (_transform == RoundButtonTextTransform::ToUpper) {
		_text.setMarkedText(
			_st.style,
			{ Text::Upper(text.text), text.entities },
			kMarkupTextOptions,
			_context);
	} else {
		_text.setMarkedText(_st.style, text, kMarkupTextOptions, _context);
	}
	int innerWidth = _text.maxWidth() + addedWidth();
	if (_fullWidthOverride > 0) {
		const auto padding = _fullRadius
			? (_st.padding.left() + _st.padding.right())
			: 0;
		resize(
			_fullWidthOverride + padding,
			_st.height + _st.padding.top() + _st.padding.bottom());
	} else if (_fullWidthOverride < 0) {
		resize(
			innerWidth - _fullWidthOverride,
			_st.height + _st.padding.top() + _st.padding.bottom());
	} else if (_st.width <= 0) {
		resize(
			innerWidth - _st.width + _st.padding.left() + _st.padding.right(),
			_st.height + _st.padding.top() + _st.padding.bottom());
	} else {
		resize(
			_st.width + _st.padding.left() + _st.padding.right(),
			_st.height + _st.padding.top() + _st.padding.bottom());
	}
	setNaturalWidth(width());

	update();
}

int RoundButton::addedWidth() const {
	auto result = 0;
	if (_numbers) {
		result += (result ? _st.numbersSkip : 0) + _numbers->countWidth();
	}
	if (!_st.icon.empty() && _st.iconPosition.x() < 0) {
		result += _st.icon.width() - _st.iconPosition.x();
	}
	return result;
}

int RoundButton::contentWidth() const {
	auto result = _text.maxWidth() + addedWidth();
	if (_fullWidthOverride < 0) {
		return result;
	} else if (_fullWidthOverride > 0) {
		const auto padding = _fullRadius
			? (_st.padding.left() + _st.padding.right())
			: 0;
		const auto delta = _st.height - _st.style.font->height;
		if (_fullWidthOverride < result + delta) {
			return std::max(_fullWidthOverride - delta - padding, 1);
		}
	}
	return std::min(
		result,
		width() - _st.padding.left() - _st.padding.right());
}

void RoundButton::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);

	auto innerWidth = contentWidth();
	auto rounded = rect().marginsRemoved(_st.padding);
	if (_fullWidthOverride < 0) {
		rounded = QRect(0, rounded.top(), innerWidth - _fullWidthOverride, rounded.height());
	}
	if (_press && _press->releaseAt && !_press->elapsed.animating()) {
		_press.reset();
	}

	const auto fillRect = myrtlrect(rounded);
	auto morphPath = QPainterPath();
	if (_press && !fillRect.isEmpty()) {
		const auto fillF = QRectF(fillRect);
		const auto maxR = std::min(fillF.width(), fillF.height()) * 0.5;
		const auto scale = 1. - (1. - kPressedRadiusRatio) * _press->pressure();
		const auto morphCorner = [&](float64 baseR) {
			return std::min(baseR, maxR) * scale;
		};
		if (_fullRadius) {
			const auto r = morphCorner(rounded.height() / 2);
			morphPath = Opex::ExpressiveRoundedRectPath(fillF, r, r, r, r);
		} else if (_cornerRadii) {
			const auto &c = *_cornerRadii;
			morphPath = Opex::ExpressiveRoundedRectPath(
				fillF,
				morphCorner(c[0]),
				morphCorner(c[1]),
				morphCorner(c[3]),
				morphCorner(c[2]));
		} else {
			const auto baseR = float64(_st.radius ? _st.radius : st::buttonRadius);
			const auto r = morphCorner(baseR);
			morphPath = Opex::ExpressiveRoundedRectPath(fillF, r, r, r, r);
		}
	}

	const auto drawRect = [&](const RoundRect &rect) {
		const auto fill = fillRect;
		if (!morphPath.isEmpty()) {
			PainterHighQualityEnabler hq(p);
			p.setPen(_penOverride ? *_penOverride : Qt::NoPen);
			p.setBrush(_brushOverride ? *_brushOverride : rect.color()->b);
			p.drawPath(morphPath);
		} else if (_fullRadius) {
			const auto radius = rounded.height() / 2;
			PainterHighQualityEnabler hq(p);
			p.setPen(_penOverride ? *_penOverride : Qt::NoPen);
			p.setBrush(_brushOverride ? *_brushOverride : rect.color()->b);
			p.drawRoundedRect(fill, radius, radius);
		} else if (_cornerRadii) {
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(_penOverride ? *_penOverride : Qt::NoPen);
			p.setBrush(_brushOverride ? *_brushOverride : rect.color()->b);
			p.drawPath(
				ComplexRoundedRectPath(
					fill,
					(*_cornerRadii)[0],
					(*_cornerRadii)[1],
					(*_cornerRadii)[2],
					(*_cornerRadii)[3]));
		} else if (_brushOverride) {
			PainterHighQualityEnabler hq(p);
			p.setPen(_penOverride ? *_penOverride : Qt::NoPen);
			p.setBrush(*_brushOverride);
			const auto radius = _st.radius ? _st.radius : st::buttonRadius;
			p.drawRoundedRect(fill, radius, radius);
		} else {
			rect.paint(p, fill);
		}
	};
	const auto paintMorphedRipple = [&](const QPoint &pos, const QColor *color) {
		if (!morphPath.isEmpty()) {
			p.save();
			p.setClipPath(morphPath, Qt::IntersectClip);
			paintRipple(p, pos, color);
			p.restore();
		} else {
			paintRipple(p, pos, color);
		}
	};
	if (_penOverride && !_rippleOverride) {
		paintMorphedRipple(rounded.topLeft(), nullptr);
	}
	drawRect(_roundRect);

	auto over = isOver();
	auto down = isDown();
	if (!_brushOverride && (over || down)) {
		drawRect(_roundRectOver);
	}

	if (!_penOverride || _rippleOverride) {
		paintMorphedRipple(
			rounded.topLeft(),
			_rippleOverride ? &*_rippleOverride : nullptr);
	}
	if (!morphPath.isEmpty()
		&& _st.ripple.showDuration
		&& !forceRippled()
		&& (_rippleOverride || _st.ripple.color->c.alpha())) {
		_press->paintWave(
			p,
			morphPath,
			fillRect,
			_rippleOverride.value_or(_textFgOverride.value_or(_st.textFgOver->c)));
	}

	const auto textTop = _st.padding.top() + _st.textTop;
	auto textLeft = _st.padding.left()
		+ ((width()
			- innerWidth
			- _st.padding.left()
			- _st.padding.right()) / 2);
	if (_fullWidthOverride < 0) {
		textLeft = -_fullWidthOverride / 2;
	}
	if (!_st.icon.empty() && _st.iconPosition.x() < 0) {
		textLeft += _st.icon.width() - _st.iconPosition.x();
	}
	const auto iconLeft = (_st.iconPosition.x() >= 0)
		? _st.iconPosition.x()
		: (textLeft + _st.iconPosition.x() - _st.icon.width());
	const auto iconTop = (_st.iconPosition.y() >= 0)
		? _st.iconPosition.y()
		: (textTop + _st.iconPosition.y());
	const auto widthForText = std::max(innerWidth - addedWidth(), 0);
	if (!_text.isEmpty()) {
		if (_textFgOverride) {
			p.setPen(*_textFgOverride);
		} else {
			p.setPen((over || down) ? _st.textFgOver : _st.textFg);
		}
		auto local = st::defaultTextPalette;
		local.linkFg = (over || down)
			? _st.numbersTextFgOver
			: _st.numbersTextFg;
		_text.draw(p, {
			.position = { textLeft, textTop },
			.availableWidth = widthForText,
			.palette = &local,
			.elisionLines = 1,
		});
	}
	if (_numbers) {
		textLeft += widthForText + (widthForText ? _st.numbersSkip : 0);
		p.setPen((over || down) ? _st.numbersTextFgOver : _st.numbersTextFg);
		_numbers->paint(p, textLeft, textTop, width());
	}
	if (!_st.icon.empty()) {
		const auto &current = _iconOverride
			? *_iconOverride
			: ((over || down) && !_st.iconOver.empty())
			? _st.iconOver
			: _st.icon;
		current.paint(p, QPoint(iconLeft, iconTop), width());
	}
}

QImage RoundButton::prepareRippleMask() const {
	auto innerWidth = contentWidth();
	auto rounded = style::rtlrect(rect().marginsRemoved(_st.padding), width());
	if (_fullWidthOverride < 0) {
		rounded = QRect(0, rounded.top(), innerWidth - _fullWidthOverride, rounded.height());
	}
	if (_fullRadius) {
		return RippleAnimation::RoundRectMask(
			rounded.size(),
			rounded.height() / 2);
	} else if (_cornerRadii) {
		const auto &r = *_cornerRadii;
		return RippleAnimation::MaskByDrawer(rounded.size(), false, [&](
				QPainter &p) {
			p.drawPath(
				ComplexRoundedRectPath(
					Rect(rounded.size()),
					r[0],
					r[1],
					r[2],
					r[3]));
		});
	}
	return RippleAnimation::RoundRectMask(
		rounded.size(),
		_st.radius ? _st.radius : st::buttonRadius);
}

QPoint RoundButton::prepareRippleStartPosition() const {
	if (_press || (isDisabled() && Opex::GetExpressiveUiConfig().morphButtons)) {
		return DisabledRippleStartPosition();
	}
	return mapFromGlobal(QCursor::pos()) - QPoint(_st.padding.left(), _st.padding.top());
}

RoundButton::~RoundButton() = default;

IconButton::IconButton(QWidget *parent, const style::IconButton &st) : RippleButton(parent, st.ripple)
, _st(st) {
	resize(_st.width, _st.height);
}

const style::IconButton &IconButton::st() const {
	return _st;
}

void IconButton::setIconOverride(const style::icon *iconOverride, const style::icon *iconOverOverride) {
	_iconOverride = iconOverride;
	_iconOverrideOver = iconOverOverride;
	update();
}

void IconButton::setIconColorOverride(std::optional<QColor> colorOverride) {
	_iconColorOverride = colorOverride;
	update();
}

void IconButton::setRippleColorOverride(const style::color *colorOverride) {
	_rippleColorOverride = colorOverride;
}

float64 IconButton::iconOverOpacity() const {
	return (isDown() || forceRippled())
		? 1.
		: _a_over.value(isOver() ? 1. : 0.);
}

void IconButton::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);

	paintRipple(p, _st.rippleAreaPosition, _rippleColorOverride ? &(*_rippleColorOverride)->c : nullptr);

	const auto overIconOpacity = iconOverOpacity();
	const auto overIcon = [&] {
		if (_iconOverrideOver) {
			return _iconOverrideOver;
		} else if (!_st.iconOver.empty()) {
			return &_st.iconOver;
		} else if (_iconOverride) {
			return _iconOverride;
		}
		return &_st.icon;
	};
	const auto justIcon = [&] {
		if (_iconOverride) {
			return _iconOverride;
		}
		return &_st.icon;
	};
	const auto icon = (overIconOpacity == 1.) ? overIcon() : justIcon();
	auto position = _st.iconPosition;
	if (position.x() < 0) {
		position.setX((width() - icon->width()) / 2);
	}
	if (position.y() < 0) {
		position.setY((height() - icon->height()) / 2);
	}
	if (Opex::TryPaintButtonIcon(this, p, *icon, position,
			isOver(), _iconColorOverride.value_or(QColor()))) {
		return;
	}
	if (_iconColorOverride) {
		icon->paint(p, position, width(), *_iconColorOverride);
	} else {
		icon->paint(p, position, width());
	}
	if (overIconOpacity > 0. && overIconOpacity < 1.) {
		const auto iconOver = overIcon();
		if (iconOver != icon) {
			p.setOpacity(overIconOpacity);
			if (_iconColorOverride) {
				iconOver->paint(p, position, width(), *_iconColorOverride);
			} else {
				iconOver->paint(p, position, width());
			}
		}
	}
}

void IconButton::onStateChanged(State was, StateChangeSource source) {
	RippleButton::onStateChanged(was, source);

	auto over = isOver();
	auto wasOver = static_cast<bool>(was & StateFlag::Over);
	if (over != wasOver) {
		if (_st.duration) {
			auto from = over ? 0. : 1.;
			auto to = over ? 1. : 0.;
			_a_over.start([this] { update(); }, from, to, _st.duration);
		} else {
			update();
		}
	}
}

QPoint IconButton::prepareRippleStartPosition() const {
	auto result = mapFromGlobal(QCursor::pos())
		- _st.rippleAreaPosition;
	auto rect = QRect(0, 0, _st.rippleAreaSize, _st.rippleAreaSize);
	return rect.contains(result)
		? result
		: DisabledRippleStartPosition();
}

QImage IconButton::prepareRippleMask() const {
	return RippleAnimation::EllipseMask(QSize(_st.rippleAreaSize, _st.rippleAreaSize));
}

CrossButton::CrossButton(QWidget *parent, const style::CrossButton &st) : RippleButton(parent, st.ripple)
, _st(st)
, _loadingAnimation([=](crl::time now) { return loadingCallback(now); }) {
	resize(_st.width, _st.height);
	setCursor(style::cur_pointer);
	setVisible(false);
}

bool CrossButton::loadingCallback(crl::time now) {
	const auto result = !stopLoadingAnimation(now);
	if (!result || !anim::Disabled()) {
		update();
	}
	return result;
}

void CrossButton::toggle(bool visible, anim::type animated) {
	if (_shown != visible) {
		_shown = visible;
		if (animated == anim::type::normal) {
			if (isHidden()) {
				setVisible(true);
			}
			_showAnimation.start(
				[=] { animationCallback(); },
				_shown ? 0. : 1.,
				_shown ? 1. : 0.,
				_st.duration);
		}
	}
	if (animated == anim::type::instant) {
		finishAnimating();
	}
}

void CrossButton::animationCallback() {
	update();
	if (!_showAnimation.animating()) {
		setVisible(_shown);
	}
}

void CrossButton::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);

	auto over = isOver();
	auto shown = _showAnimation.value(_shown ? 1. : 0.);
	p.setOpacity(shown);

	paintRipple(p, _st.crossPosition);

	auto loading = 0.;
	if (_loadingAnimation.animating()) {
		const auto now = crl::now();
		if (stopLoadingAnimation(now)) {
			_loadingAnimation.stop();
		} else if (anim::Disabled()) {
			CrossAnimation::paintStaticLoading(
				p,
				_st.cross,
				over ? _st.crossFgOver : _st.crossFg,
				_st.crossPosition.x(),
				_st.crossPosition.y(),
				width(),
				shown);
			return;
		} else {
			loading = ((now - _loadingAnimation.started())
				% _st.loadingPeriod) / float64(_st.loadingPeriod);
		}
	}
	CrossAnimation::paint(
		p,
		_st.cross,
		over ? _st.crossFgOver : _st.crossFg,
		_st.crossPosition.x(),
		_st.crossPosition.y(),
		width(),
		shown,
		loading);
}

bool CrossButton::stopLoadingAnimation(crl::time now) {
	if (!_loadingStopMs) {
		return false;
	}
	const auto stopPeriod = (_loadingStopMs - _loadingAnimation.started())
		/ _st.loadingPeriod;
	const auto currentPeriod = (now - _loadingAnimation.started())
		/ _st.loadingPeriod;
	if (currentPeriod != stopPeriod) {
		Assert(currentPeriod > stopPeriod);
		return true;
	}
	return false;
}

void CrossButton::setLoadingAnimation(bool enabled) {
	if (enabled) {
		_loadingStopMs = 0;
		if (!_loadingAnimation.animating()) {
			_loadingAnimation.start();
		}
	} else if (_loadingAnimation.animating()) {
		_loadingStopMs = crl::now();
		if (!((_loadingStopMs - _loadingAnimation.started())
			% _st.loadingPeriod)) {
			_loadingAnimation.stop();
		}
	}
	if (anim::Disabled()) {
		update();
	}
}

void CrossButton::onStateChanged(State was, StateChangeSource source) {
	RippleButton::onStateChanged(was, source);

	auto over = isOver();
	auto wasOver = static_cast<bool>(was & StateFlag::Over);
	if (over != wasOver) {
		update();
	}
}

QPoint CrossButton::prepareRippleStartPosition() const {
	return mapFromGlobal(QCursor::pos()) - _st.crossPosition;
}

QImage CrossButton::prepareRippleMask() const {
	return RippleAnimation::EllipseMask(QSize(_st.cross.size, _st.cross.size));
}

SettingsButton::SettingsButton(
	QWidget *parent,
	rpl::producer<QString> &&text,
	const style::SettingsButton &st)
: SettingsButton(parent, std::move(text) | rpl::map([=](QString &&text) {
	return TextWithEntities{ std::move(text) };
}), st) {
}

SettingsButton::SettingsButton(
	QWidget *parent,
	rpl::producer<TextWithEntities> &&text,
	const style::SettingsButton &st,
	const Text::MarkedContext &context)
: RippleButton(parent, st.ripple)
, _st(st)
, _padding(_st.padding)
, _context(context) {
	std::move(
		text
	) | rpl::on_next([this](TextWithEntities &&value) {
		setText(std::move(value));
	}, lifetime());
}

SettingsButton::SettingsButton(
	QWidget *parent,
	std::nullptr_t,
	const style::SettingsButton &st)
: RippleButton(parent, st.ripple)
, _st(st)
, _padding(_st.padding) {
}

SettingsButton::~SettingsButton() = default;

void SettingsButton::finishAnimating() {
	if (_toggle) {
		_toggle->finishAnimating();
	}
	Ui::RippleButton::finishAnimating();
}

SettingsButton *SettingsButton::toggleOn(
		rpl::producer<bool> &&toggled,
		bool ignoreClick) {
	Expects(_toggle == nullptr);

	_toggle = std::make_unique<Ui::ToggleView>(
		isOver() ? _st.toggleOver : _st.toggle,
		false,
		[this] { rtlupdate(toggleRect()); });
	if (!ignoreClick) {
		addClickHandler([this] {
			_toggle->setChecked(!_toggle->checked(), anim::type::normal);
		});
	}
	std::move(
		toggled
	) | rpl::on_next([this](bool toggled) {
		_toggle->setChecked(toggled, anim::type::normal);
	}, lifetime());
	_toggle->checkedChanges() | rpl::on_next([this] {
		accessibilityStateChanged({ .checked = true });
	}, lifetime());
	_toggle->finishAnimating();
	if (_allowTextLines != 1) {
		resizeToWidth(widthNoMargins());
	}
	return this;
}

bool SettingsButton::toggled() const {
	return _toggle ? _toggle->checked() : false;
}

AccessibilityState SettingsButton::accessibilityState() const {
	if (!_toggle) {
		return {};
	}
	return { .checkable = true, .checked = _toggle->checked() };
}

void SettingsButton::setToggleLocked(bool locked) {
	if (_toggle) {
		_toggle->setLocked(locked);
	}
}

rpl::producer<bool> SettingsButton::toggledChanges() const {
	if (_toggle) {
		return _toggle->checkedChanges();
	}
	return nullptr;
}

rpl::producer<bool> SettingsButton::toggledValue() const {
	if (_toggle) {
		return _toggle->checkedValue();
	}
	return nullptr;
}

void SettingsButton::setColorOverride(
		std::optional<QColor> textColorOverride) {
	_textColorOverride = textColorOverride;
	update();
}

void SettingsButton::setPaddingOverride(style::margins padding) {
	_padding = padding;
	resizeToWidth(widthNoMargins());
}

void SettingsButton::setAllowTextLines(int lines) {
	const auto wrapChanged = ((_allowTextLines == 1) != (lines == 1));
	_allowTextLines = lines;
	if (wrapChanged) {
		// An export of _text would lose colorized parts and custom objects.
		auto source = _textSource;
		setText(std::move(source));
	}
	resizeToWidth(widthNoMargins());
	update();
}

const style::SettingsButton &SettingsButton::st() const {
	return _st;
}

int SettingsButton::fullTextWidth() const {
	return _text.maxWidth();
}

void SettingsButton::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);

	const auto paintOver = (isOver() || isDown()) && !isDisabled();
	if (const auto group = Opex::LookupGroupedRowState(this)) {
		p.fillRect(e->rect(), _st.textBg);
		const auto path = Opex::GroupedRowCardPath(
			rect(),
			*group,
			Opex::ScrollSpace(this));
		if (!path.isEmpty()) {
			const auto attention = (_st.textFg->c == st::attentionButtonFg->c);
			const auto colors = Opex::ComputeGroupedRowColors(
				_st.textBg->c,
				_st.textBgOver->c,
				_st.textFg->c,
				attention);
			{
				auto hq = PainterHighQualityEnabler(p);
				p.setPen(Qt::NoPen);
				p.setBrush(paintOver ? colors.backgroundOver : colors.background);
				p.drawPath(path);
			}
			p.save();
			p.setClipPath(path, Qt::IntersectClip);
			paintRipple(p, 0, 0);
			p.restore();
		}
	} else {
		paintBg(p, e->rect(), paintOver);
		const auto accent = Opex::HighlightAccent(_st.textFg->c, _st.textFgOver->c);
		const auto tinted = Opex::GetExpressiveUiConfig().rowHighlight
			&& accent.isValid();
		const auto ripple = anim::with_alpha(accent, 0.14);
		paintRipple(p, 0, 0, tinted ? &ripple : nullptr);
	}

	const auto outerw = width();
	paintText(p, paintOver, outerw);

	if (_toggle) {
		paintToggle(p, outerw);
	}
}

void SettingsButton::paintBg(
		QPainter &p,
		const QRect &rect,
		bool over) const {
	if (!Opex::GetExpressiveUiConfig().rowHighlight) {
		p.fillRect(rect, over ? _st.textBgOver : _st.textBg);
		return;
	}
	Opex::PaintRowBackground(
		p, this->rect(), this, over, _st.textBg, _st.textBgOver->c,
		Opex::HighlightAccent(_st.textFg->c, _st.textFgOver->c),
		Opex::RowScrollSpace(this));
}

void SettingsButton::paintText(QPainter &p, bool over, int outerw) const {
	const auto available = textAvailableWidth(outerw);
	if (available <= 0) {
		return;
	}
	p.setPen(_textColorOverride
		? QPen(*_textColorOverride)
		: over
		? _st.textFgOver
		: _st.textFg);
	_text.drawLeftElided(
		p,
		_padding.left(),
		_padding.top(),
		available,
		outerw,
		_allowTextLines);
}

int SettingsButton::textAvailableWidth(int outerw) const {
	return outerw
		- _padding.left()
		- _padding.right()
		- (_toggle ? (_st.toggleSkip + _toggle->getSize().width()) : 0);
}

void SettingsButton::paintToggle(QPainter &p, int outerw) const {
	if (_toggle) {
		auto rect = toggleRect();
		_toggle->paint(p, rect.left(), rect.top(), outerw);
	}
}

QRect SettingsButton::toggleRect() const {
	Expects(_toggle != nullptr);

	auto size = _toggle->getSize();
	auto left = width() - _st.toggleSkip - size.width();
	auto top = (height() - size.height()) / 2;
	return { QPoint(left, top), size };
}

QRect SettingsButton::maybeToggleRect() const {
	return _toggle ? toggleRect() : QRect(0, 0, 0, 0);
}

int SettingsButton::resizeGetHeight(int newWidth) {
	const auto single = _padding.top() + _st.height + _padding.bottom();
	const auto available = textAvailableWidth(newWidth);
	if (_allowTextLines == 1 || available <= 0 || _text.isEmpty()) {
		return single;
	}
	const auto height = _text.countDimensions(Text::SimpleGeometry(
		available,
		_allowTextLines,
		0,
		false)).height;
	return std::max(single, single - _text.lineHeight() + height);
}

void SettingsButton::onStateChanged(
		State was,
		StateChangeSource source) {
	const auto wasDisabled = !!(was & StateFlag::Disabled);
	const auto nowDisabled = isDisabled();
	if (!nowDisabled || !isDown()) {
		RippleButton::onStateChanged(was, source);
	}
	if (_toggle) {
		_toggle->setStyle(isOver() ? _st.toggleOver : _st.toggle);
	}
	if (nowDisabled != wasDisabled) {
		setPointerCursor(!isDisabled());
	}
}

void SettingsButton::setText(TextWithEntities &&text) {
	const auto minResizeWidth = (_allowTextLines == 1) ? kQFixedMax : 1;
	if (_text.minResizeWidth() != minResizeWidth) {
		_text = Text::String(minResizeWidth);
	}
	_textSource = std::move(text);
	_text.setMarkedText(_st.style, _textSource, kMarkupTextOptions, _context);
	accessibilityNameChanged();
	if (_allowTextLines != 1) {
		resizeToWidth(widthNoMargins());
	}
	update();
}

not_null<RippleButton*> CreateSimpleRectButton(
		QWidget *parent,
		const style::RippleAnimation &st) {
	const auto result = CreateChild<SimpleRippleButton>(parent, st);
	result->paintRequest() | rpl::on_next([result] {
		auto p = QPainter(result);
		result->paintRipple(p, 0, 0);
	}, result->lifetime());
	return result;
}

not_null<RippleButton*> CreateSimpleSettingsButton(
		QWidget *parent,
		const style::RippleAnimation &st,
		const style::color &bg) {
	const auto result = CreateChild<SimpleSettingsButton>(parent, st);
	result->paintRequest() | rpl::on_next([result, bg] {
		auto p = QPainter(result);
		const auto paintOver = (result->isOver() || result->isDown())
			&& !result->isDisabled();
		Opex::PaintRowBackground(
			p, result->rect(), result, paintOver, Qt::NoBrush, bg->c, {},
			Opex::RowScrollSpace(result));
		result->paintRipple(p, 0, 0);
	}, result->lifetime());
	return result;
}

not_null<RippleButton*> CreateSimpleCircleButton(
		QWidget *parent,
		const style::RippleAnimation &st) {
	const auto result = CreateChild<SimpleCircleButton>(parent, st);
	result->paintRequest() | rpl::on_next([result] {
		auto p = QPainter(result);
		result->paintRipple(p, 0, 0);
	}, result->lifetime());
	return result;
}

not_null<RippleButton*> CreateSimpleRoundButton(
		QWidget *parent,
		const style::RippleAnimation &st) {
	const auto result = CreateChild<SimpleRoundButton>(parent, st);
	result->paintRequest() | rpl::on_next([result] {
		auto p = QPainter(result);
		result->paintRipple(p, 0, 0);
	}, result->lifetime());
	return result;
}

} // namespace Ui
