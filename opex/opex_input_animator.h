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
#include <QtGui/QPixmap>

#include <array>
#include <limits>
#include <random>
#include <vector>

class QLineEdit;
class QPaintEvent;
class QPainter;
class QTextEdit;
class QTextLine;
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

struct CapturedCluster {
	int start = 0;
	int end = 0;
	QString text;
	QFont font;
	QColor color;
	QRectF rect;
	qreal baseline = 0.;
	qreal fontSize = 14.;
	bool isEmoji = false;
	QPixmap emojiPixmap;
};

struct GhostGlyph {
	QString text;
	QFont font;
	QColor color;
	QRectF rect;
	qreal baseline = 0.;
	qreal fontSize = 14.;
	crl::time startTime = 0;
	crl::time wipeDuration = 0;
	bool wipeBack = false;
	bool still = false;
	bool isEmoji = false;
	QPixmap emojiPixmap;
	QImage sharpImage;
	QImage blurredImage;
	qreal imageDpr = 1.;
	int imagePad = 0;
	int cachedBlurKey = -1;
};

struct DeletionParticle {
	qreal x = 0.;
	qreal y = 0.;
	qreal vx = 0.;
	qreal vy = 0.;
	qreal life = 1.;
	qreal size = 2.;
	qreal rotation = 0.;
	qreal flicker = 0.;
	qreal flickerPhase = 0.;
	qreal time = 0.;
	qreal wait = 0.;
	qreal decay = 0.02;
	qreal gravity = 0.;
	qreal drag = 0.;
	qreal wind = 0.;
	qreal spin = 0.;
	qreal spinDamping = 1.;
	qreal wobble = 0.;
	qreal wobblePhase = 0.;
	qreal wobbleSpeed = 0.08;
	qreal turbulence = 0.;
	qreal turbulenceFx = 0.1;
	qreal turbulenceFy = 0.1;
	qreal turbulencePx = 0.;
	qreal turbulencePy = 0.;
	qreal terminal = 0.;
	qreal flip = 0.;
	qreal flipSpeed = 0.;
	qreal shade = 0.;
	qreal minX = 0.;
	qreal maxX = 0.;
	qreal maxY = 0.;
	qreal restitution = 0.4;
	QColor color;
	QString text;
	QFont font;
	int style = int(ParticleStyle::Dust);
	int shape = 0;
	bool bounded = false;
};

class ParticleSystem {
public:
	ParticleSystem();

	[[nodiscard]] bool empty() const {
		return _items.empty();
	}
	void clear();
	void burst(
		const TextAnimationConfig &config,
		const std::vector<GhostGlyph> &cells,
		const QRectF &bounds,
		crl::time now);
	bool step(crl::time now);
	void paint(QPainter &p) const;
	[[nodiscard]] QRect computeDirtyRect(const QPoint &originInOverlay) const;

private:
	void stepAirborne(DeletionParticle &pt, float64 scale, crl::time now);
	[[nodiscard]] qreal rand01();
	[[nodiscard]] qreal randRange(qreal minVal, qreal maxVal);

	std::vector<DeletionParticle> _items;
	std::mt19937 _rng;
	crl::time _lastStepTime = 0;
};

class SmoothCaret {
public:
	void reset();
	void wake(crl::time now);
	void shiftBy(const QPointF &delta);
	void onTyped(const QString &text, int from, int till, crl::time now);
	void onErased(crl::time now);

	// Returns: 0 = animate next frame, >0 = wake delay ms, <0 = idle.
	[[nodiscard]] crl::time advance(
		const TextAnimationConfig &config,
		const QRectF &targetRect,
		qreal cellWidth,
		const QColor &themeColor,
		const QColor &accentColor,
		int cursorOffset,
		bool isRtl,
		bool active,
		bool windowActive,
		qreal clipMinX,
		qreal clipMaxX,
		crl::time now);
	void paintUnder(QPainter &p, crl::time now) const;
	void paintOver(QPainter &p) const;

private:
	struct Shape {
		QRectF rect;
		qreal radius = 0.;
		QColor color;
		bool visible = false;
		bool wide = false;
	};
	struct TrailMark {
		QRectF rect;
		qreal radius = 0.;
		crl::time time = 0;
		QColor color;
	};
	static constexpr auto kTrailCapacity = 14;

	[[nodiscard]] float64 blinkAlpha(crl::time now);
	[[nodiscard]] crl::time untilNextFade(crl::time now) const;
	void rememberTrail(const QRectF &rect, qreal radius, const QColor &color, crl::time now);
	[[nodiscard]] bool pruneTrail(crl::time now);
	void drawTrail(QPainter &p, crl::time now) const;
	void drawShape(QPainter &p) const;
	void expireWaves(crl::time now, crl::time jumpDuration);

	qreal _x = std::numeric_limits<qreal>::quiet_NaN();
	qreal _y = 0.;
	qreal _cellWidth = std::numeric_limits<qreal>::quiet_NaN();
	qreal _targetHeight = 0.;
	qreal _motion = 0.;
	qreal _boost = 0.;
	QPointF _jumpFromPos;
	bool _hasJumpFrom = false;
	crl::time _lastFrame = 0;
	crl::time _anchor = 0;
	crl::time _jumpTime = 0;
	crl::time _diveTime = 0;
	crl::time _pulseTime = 0;
	crl::time _stretchTime = 0;
	int _lastTargetKey = -1;
	int _lastOffset = -1;
	bool _focused = false;
	Shape _shape;
	std::array<TrailMark, kTrailCapacity> _trail{};
	int _trailHead = 0;
	int _trailSize = 0;
};

class LiquidSelection {
public:
	void reset();
	[[nodiscard]] bool isShown() const;

	[[nodiscard]] crl::time drawTextEdit(
		QPainter &p,
		const TextAnimationConfig &config,
		not_null<const QTextEdit*> edit,
		const QPointF &shift,
		const QColor &accentColor,
		bool focused,
		crl::time now);

	[[nodiscard]] crl::time drawLineEdit(
		QPainter &p,
		const TextAnimationConfig &config,
		const QTextLine &line,
		const QString &text,
		const QPointF &topLeft,
		qreal lineHeight,
		int selStart,
		int selEnd,
		int cursorPos,
		const QColor &accentColor,
		bool focused,
		crl::time now);

private:
	[[nodiscard]] bool advance(
		int targetA,
		int targetB,
		int maxLen,
		bool focused,
		crl::time now);

	qreal _from = std::numeric_limits<qreal>::quiet_NaN();
	qreal _to = 0.;
	int _rest = -1;
	crl::time _lastFrame = 0;
};

[[nodiscard]] float64 TextAnimationEase(int easing, float64 progress);
[[nodiscard]] QColor TextCaretRainbowColor(const QColor &base, float64 hue);
void PaintParticleSample(
	QPainter &p,
	int style,
	const QRectF &rect,
	const QFont &font,
	const QColor &color);

// Keeps the text around an edit moving to its new place instead of jumping.
class TextFlow {
public:
	struct Run {
		int start = 0;
		int end = 0;
		qreal shift = 0.;
		crl::time fadeStart = 0;
	};

	[[nodiscard]] bool empty() const {
		return _runs.empty();
	}
	[[nodiscard]] const std::vector<Run> &runs() const {
		return _runs;
	}
	void clear();
	void rebuild(
		const std::vector<CapturedCluster> &was,
		const std::vector<CapturedCluster> &now,
		int pos,
		int removed,
		int added,
		crl::time time);
	void addReveal(int start, int end, crl::time time);
	void advance(const TextAnimationConfig &config, crl::time now);
	[[nodiscard]] qreal shiftAt(int position) const;

private:
	[[nodiscard]] const Run *find(int position) const;

	std::vector<Run> _runs;
	crl::time _lastFrame = 0;
};

class TextEditAnimator final {
public:
	explicit TextEditAnimator(not_null<QTextEdit*> edit);
	~TextEditAnimator();

	void onDocumentChanged(bool suppressAnimation, int insertionPosition);
	void onCursorMoved();
	void onFocusChanged(bool focused);
	void onScrollChanged();
	void onPaletteChanged();
	void clearGlyphs();

	[[nodiscard]] bool handlePaint(QPaintEvent *e, bool hasPreedit);

private:
	[[nodiscard]] bool isPreview() const;
	[[nodiscard]] bool isInScope(const TextAnimationConfig &config) const;
	[[nodiscard]] bool hasOverlayContent() const;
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
	void captureSnapshot();
	void startReveal(crl::time now);
	void pruneGhosts(const TextAnimationConfig &config, crl::time now);

	const not_null<QTextEdit*> _edit;
	QString _lastPlainText;
	QPoint _lastScroll;
	std::vector<AnimatingGlyph> _glyphs;
	std::vector<GhostGlyph> _ghosts;
	std::vector<CapturedCluster> _snapshot;
	TextFlow _flow;
	int _revealFrom = -1;
	int _revealTill = -1;
	ParticleSystem _particles;
	SmoothCaret _caret;
	LiquidSelection _selection;
	QPointer<GlyphOverlay> _overlay;
	QRect _lastOverlayDirtyRect;
	QPoint _lastVpPosInHost;
	QSize _lastVpSize;
	bool _overlayHasParticles = false;
	int _snapshotRevision = -1;
	int _snapshotViewportWidth = -1;
	bool _snapshotDirty = true;
	crl::time _lastPaintNow = 0;
	crl::time _lastCaretDelay = -1;
	crl::time _nextCaretPaintTime = 0;
	crl::time _lastSelectionDelay = -1;
	crl::time _nextSelectionPaintTime = 0;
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

	[[nodiscard]] bool wantsCustomPaint(bool hasPreedit);
	void paint(QPainter &p, const QRect &clipRect, const QMargins &textMargins);

	static LineEditAnimator *For(const QLineEdit *edit);

private:
	[[nodiscard]] bool isEligible(bool hasPreedit) const;
	[[nodiscard]] bool isInScope(const TextAnimationConfig &config) const;
	[[nodiscard]] bool hasOverlayContent() const;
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
	void pruneGhosts(const TextAnimationConfig &config, crl::time now);
	void moveTail(
		const QString &wasText,
		const QString &nowText,
		int wasPosition,
		int nowPosition);
	void clearTail();
	void advanceTail(const TextAnimationConfig &config, crl::time now);

	const not_null<QLineEdit*> _edit;
	int _hscroll = 0;
	int _tailStart = -1;
	qreal _tailShift = 0.;
	qreal _tailLeft = 0.;
	crl::time _tailFrame = 0;
	QMargins _lastTextMargins;
	std::vector<AnimatingGlyph> _glyphs;
	std::vector<GhostGlyph> _ghosts;
	ParticleSystem _particles;
	SmoothCaret _caret;
	LiquidSelection _selection;
	QPointer<GlyphOverlay> _overlay;
	QRect _lastOverlayDirtyRect;
	QPoint _lastContentPosInHost;
	QSize _lastContentSize;
	bool _overlayHasParticles = false;
	crl::time _lastPaintNow = 0;
	crl::time _lastCaretDelay = -1;
	crl::time _nextCaretPaintTime = 0;
	crl::time _lastSelectionDelay = -1;
	crl::time _nextSelectionPaintTime = 0;
	Ui::Animations::Basic _animation;
	base::Timer _wakeTimer;
	base::Timer _overlayHideTimer;
	rpl::lifetime _lifetime;
};

} // namespace Opex
