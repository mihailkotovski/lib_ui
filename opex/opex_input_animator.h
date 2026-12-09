#pragma once

#include "base/timer.h"
#include "opex/opex_text_animation_config.h"
#include "ui/effects/animations.h"

#include <QtCore/QMargins>
#include <QtCore/QPoint>
#include <QtCore/QPointer>
#include <QtCore/QRect>
#include <QtCore/QRectF>
#include <QtCore/QSize>
#include <QtCore/QString>
#include <QtGui/QColor>
#include <QtGui/QFont>
#include <QtGui/QImage>

#include <vector>

class QLineEdit;
class QPaintEvent;
class QPainter;
class QTextEdit;
class QWidget;

namespace Opex {

class GlyphOverlay;

struct AnimatingGlyph {
	int start = 0;
	int end = 0;
	crl::time startTime = 0;
	bool isEmoji = false;
	QString text;
	QFont font;
	QColor color;
	QRectF rect;
	qreal baseline = 0.;
	qreal fontSize = 14.;
	QImage sharpImage;
	QImage blurredImage;
	qreal imageDpr = 1.;
	int imagePad = 0;
	int cachedBlurKey = -1;
};

class SmoothCaret {
public:
	void reset();
	void wake(crl::time now);
	void shiftBy(const QPointF &delta);

	// Returns: 0 = animate next frame, >0 = wake delay ms, <0 = idle.
	[[nodiscard]] crl::time draw(
		QPainter &p,
		const TextAnimationConfig &config,
		const QRectF &targetRect,
		qreal cellWidth,
		const QColor &themeColor,
		const QColor &accentColor,
		bool isRtl,
		bool active,
		bool windowActive,
		qreal clipMinX,
		qreal clipMaxX,
		crl::time now);

private:
	[[nodiscard]] float64 blinkAlpha(crl::time now);
	[[nodiscard]] crl::time untilNextFade(crl::time now) const;

	qreal _x = std::numeric_limits<qreal>::quiet_NaN();
	qreal _y = 0.;
	qreal _cellWidth = std::numeric_limits<qreal>::quiet_NaN();
	qreal _targetHeight = 0.;
	crl::time _lastFrame = 0;
	crl::time _anchor = 0;
	int _lastTargetKey = -1;
	bool _focused = false;
};

class TextEditAnimator final {
public:
	explicit TextEditAnimator(not_null<QTextEdit*> edit);
	~TextEditAnimator();

	void onDocumentChanged(bool suppressAnimation);
	void onCursorMoved();
	void onFocusChanged(bool focused);
	void onScrollChanged();
	void onPaletteChanged();
	void clearGlyphs();

	[[nodiscard]] bool handlePaint(QPaintEvent *e, bool hasPreedit);

private:
	[[nodiscard]] bool isPreview() const;
	void syncTimers(crl::time nextDelay);
	void repaintViewport();
	void stepAnimation();
	void syncOverlay(bool force = false);
	void hideOverlay();
	void scheduleHideOverlay();
	[[nodiscard]] QRect computeOverlayDirtyRect(
		const TextAnimationConfig &config,
		crl::time now) const;
	void invalidateOverlay(const QRect &currDirty);
	void paintOverlay(QPainter &p, const QRect &clipRect);
	void paintGlyphs(
		QPainter &p,
		const QPointF &shift,
		const QSize &vpSize,
		qreal dpr,
		const TextAnimationConfig &config,
		crl::time now);
	void shiftGlyphs(int pos, int removed, int added);
	void spawnGlyphs(const QString &text, int from, int till, crl::time now);
	void measureGlyphs(const QPointF &shift, const TextAnimationConfig &config, crl::time now);
	void ensureGlyphImage(AnimatingGlyph &glyph, qreal dpr);

	const not_null<QTextEdit*> _edit;
	QString _lastPlainText;
	QPoint _lastScroll;
	std::vector<AnimatingGlyph> _glyphs;
	SmoothCaret _caret;
	QPointer<GlyphOverlay> _overlay;
	QRect _lastOverlayDirtyRect;
	QPoint _lastVpPosInHost;
	QSize _lastVpSize;
	crl::time _lastPaintNow = 0;
	crl::time _lastCaretDelay = -1;
	crl::time _nextCaretPaintTime = 0;
	Ui::Animations::Basic _animation;
	base::Timer _wakeTimer;
	base::Timer _overlayHideTimer;
	rpl::lifetime _lifetime;
};

class LineEditAnimator final : public QObject {
public:
	explicit LineEditAnimator(not_null<QLineEdit*> edit);
	~LineEditAnimator();

	void onTextChanged(const QString &text);
	void onTextEdited(const QString &wasText, const QString &nowText);
	void onCursorMoved();
	void onFocusChanged(bool focused);
	void onPaletteChanged();

	[[nodiscard]] bool wantsCustomPaint(bool hasPreedit) const;
	void paint(QPainter &p, const QRect &clipRect, const QMargins &textMargins);

	static LineEditAnimator *For(const QLineEdit *edit);

private:
	[[nodiscard]] bool isEligible(bool hasPreedit) const;
	void syncTimers(crl::time nextDelay);
	void repaintEdit();
	void stepAnimation();
	void syncOverlay(bool force = false);
	void hideOverlay();
	void scheduleHideOverlay();
	[[nodiscard]] QRect computeOverlayDirtyRect(
		const TextAnimationConfig &config,
		crl::time now) const;
	void invalidateOverlay(const QRect &currDirty);
	void paintOverlay(QPainter &p, const QRect &clipRect);
	void shiftGlyphs(int pos, int removed, int added);
	void spawnGlyphs(const QString &text, int from, int till, crl::time now);

	const not_null<QLineEdit*> _edit;
	int _hscroll = 0;
	QMargins _lastTextMargins;
	std::vector<AnimatingGlyph> _glyphs;
	SmoothCaret _caret;
	QPointer<GlyphOverlay> _overlay;
	QRect _lastOverlayDirtyRect;
	QPoint _lastContentPosInHost;
	QSize _lastContentSize;
	crl::time _lastPaintNow = 0;
	crl::time _lastCaretDelay = -1;
	crl::time _nextCaretPaintTime = 0;
	Ui::Animations::Basic _animation;
	base::Timer _wakeTimer;
	base::Timer _overlayHideTimer;
	rpl::lifetime _lifetime;
};

} // namespace Opex
